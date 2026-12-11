/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36532 firmware image parsing and SRAM download. */

#define TAG "novatek-nt36532"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/board-serial.h>
#include<kernel/firmware/firmware.h>
#include<kernel/fs/filesystem.h>
#include "novatek-nt36532.h"
#include<stdio.h>

#define NVT_G_ILM_CHECKSUM_ADDR     0x1fb500U
#define NVT_G_DLM_CHECKSUM_ADDR     0x1fb504U
#define NVT_BOOT_RDY_ADDR           0x1fb50dU
#define NVT_ILM_LENGTH_ADDR         0x1fb518U
#define NVT_R_ILM_CHECKSUM_ADDR     0x1fb520U
#define NVT_R_DLM_CHECKSUM_ADDR     0x1fb524U
#define NVT_ILM_DES_ADDR            0x1fb528U
#define NVT_DLM_DES_ADDR            0x1fb52cU
#define NVT_DLM_LENGTH_ADDR         0x1fb530U
#define NVT_BLD_CRC_FLAG_ADDR       0x1fb533U
#define NVT_BLD_CRC_ILM_OK          BIT(0)
#define NVT_BLD_CRC_DLM_OK          BIT(1)
#define NVT_BLD_CRC_DONE            BIT(2)
#define NVT_TX_AUTO_COPY_ADDR       0x1fc925U
#define NVT_TX_AUTO_COPY_START      0x56U
#define NVT_HOST_CMD_CRC_ENABLE     0xaeU
#define NVT_FW_SECTOR_SIZE          4096U
#define NVT_FW_END_TAG_LEN          3U
#define NVT_FW_VER_OFFSET           NVT_FW_SECTOR_SIZE
#define NVT_FW_HDR_ILM_DLM_STRIDE   12U
#define NVT_FW_HDR_ILM_DLM_COUNT    2U
#define NVT_FW_HDR_CRC_OFFSET       0x18U
#define NVT_FW_HDR_FLAGS_OFFSET     0x20U
#define NVT_FW_HDR_FLAGS_CASCADE    BIT(1)
#define NVT_FW_HDR_OVERLAY_OFFSET   0x28U
#define NVT_FW_HDR_OVERLAY_VALID    BIT(4)
#define NVT_FW_HDR_OVERLAY_COUNT    0x0fU
#define NVT_FW_HDR_SECTIONS_OFFSET  0x30U
#define NVT_FW_HDR_SECTION_STRIDE   0x10U
#define NVT_FW_MAX_PARTITIONS       64U

typedef struct nvt_fw_partition{
	uint32_t sram_addr;
	uint32_t bin_addr;
	uint32_t size;
	uint32_t crc;
}nvt_fw_partition;

typedef struct nvt_fw_image{
	nvt_fw_partition part[NVT_FW_MAX_PARTITIONS];
	unsigned count;
	bool cascade;
}nvt_fw_image;

static void nvt_put_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16);
	data[3]=(uint8_t)(value>>24);
}

static int nvt_fw_check_tail(nvt_ts*ts,const firmware*fw){
	for(size_t i=fw->size/NVT_FW_SECTOR_SIZE;i;i--){
		const uint8_t*tag=fw->data+i*NVT_FW_SECTOR_SIZE-NVT_FW_END_TAG_LEN;
		size_t length=i*NVT_FW_SECTOR_SIZE;
		if(memcmp(tag,"NVT",3)&&memcmp(tag,"MOD",3))continue;
		if(length<NVT_FW_VER_OFFSET+2U||fw->data[length-NVT_FW_VER_OFFSET]+fw->data[length-NVT_FW_VER_OFFSET+1U]!=0xffU)break;
		dev_dbg(&ts->dev,"firmware version %u",fw->data[length-NVT_FW_VER_OFFSET]);
		return 0;
	}
	dev_err(&ts->dev,"invalid NT36532 firmware image");
	return EINVAL;
}

static int nvt_fw_add_partition(nvt_ts*ts,nvt_fw_image*image,const firmware*fw,uint32_t sram,uint32_t size,uint32_t binary,uint32_t crc){
	nvt_fw_partition*part;
	uint64_t bytes=size?(uint64_t)size+1U:0;
	if(image->count>=NVT_FW_MAX_PARTITIONS)return E2BIG;
	if(bytes&&(uint64_t)binary+bytes>fw->size){
		dev_err(&ts->dev,"firmware partition %u is out of bounds",image->count);
		return EINVAL;
	}
	part=&image->part[image->count++];
	*part=(nvt_fw_partition){
		.sram_addr=sram,
		.bin_addr=binary,
		.size=size,
		.crc=crc,
	};
	return 0;
}

static int nvt_fw_parse(nvt_ts*ts,const firmware*fw,nvt_fw_image*image){
	uint32_t end;
	uint32_t position;
	unsigned sections;
	unsigned overlays;
	int r;
	memzero(image,sizeof(*image));
	if(fw->size<NVT_FW_HDR_SECTIONS_OFFSET+NVT_FW_HDR_SECTION_STRIDE)return EINVAL;
	CHKRET(nvt_fw_check_tail(ts,fw));
	end=nvt_get_le32(fw->data);
	if(end>fw->size||end<NVT_FW_HDR_SECTIONS_OFFSET)return EINVAL;
	for(
		position=NVT_FW_HDR_SECTIONS_OFFSET;
		position+NVT_FW_HDR_SECTION_STRIDE<=end;
		position+=NVT_FW_HDR_SECTION_STRIDE
	){
		if(nvt_get_le32(fw->data+position+4U)&&!nvt_get_le32(fw->data+position+8U)){
			end=position+NVT_FW_HDR_SECTION_STRIDE;
			break;
		}
	}
	sections=(end-NVT_FW_HDR_SECTIONS_OFFSET)/NVT_FW_HDR_SECTION_STRIDE;
	image->cascade=!!(fw->data[NVT_FW_HDR_FLAGS_OFFSET]&NVT_FW_HDR_FLAGS_CASCADE);
	if(image->cascade){
		if(end>UINT32_MAX/2U)return EOVERFLOW;
		sections++;
		end*=2U;
		if(end>fw->size)return EINVAL;
	}
	overlays=(fw->data[NVT_FW_HDR_OVERLAY_OFFSET]&NVT_FW_HDR_OVERLAY_VALID)?
		fw->data[NVT_FW_HDR_OVERLAY_OFFSET]&NVT_FW_HDR_OVERLAY_COUNT:0;
	for(unsigned i=0;i<NVT_FW_HDR_ILM_DLM_COUNT;i++){
		const uint8_t*entry=fw->data+i*NVT_FW_HDR_ILM_DLM_STRIDE;
		r=nvt_fw_add_partition(
			ts,
			image,
			fw,
			nvt_get_le32(entry+4U),
			nvt_get_le32(entry+8U),
			nvt_get_le32(entry),
			nvt_get_le32(fw->data+NVT_FW_HDR_CRC_OFFSET+i*4U)
		);
		if(r)return r;
	}
	for(unsigned i=0;i<sections;i++){
		const uint8_t*entry;
		position=NVT_FW_HDR_SECTIONS_OFFSET+i*NVT_FW_HDR_SECTION_STRIDE;
		if(image->cascade&&i==sections-1U)position=end-NVT_FW_HDR_SECTION_STRIDE;
		if((uint64_t)position+NVT_FW_HDR_SECTION_STRIDE>fw->size)return EINVAL;
		entry=fw->data+position;
		r=nvt_fw_add_partition(
			ts,
			image,
			fw,
			nvt_get_le32(entry),
			nvt_get_le32(entry+4U),
			nvt_get_le32(entry+8U),
			nvt_get_le32(entry+12U)
		);
		if(r)return r;
	}
	if(overlays)dev_warn(&ts->dev,"ignoring %u unexpected overlay sections",overlays);
	return 0;
}

static int nvt_fw_setup_crc_bank(nvt_ts*ts,const nvt_fw_partition*part,uint32_t destination,uint32_t length,uint32_t checksum){
	uint8_t buffer[4];
	int r;
	if((r=nvt_set_page(ts,destination))!=0)return r;
	nvt_put_le32(buffer,part->sram_addr);
	if((r=nvt_spi_write(ts,(uint8_t)(destination&0x7fU),buffer,3))!=0)return r;
	nvt_put_le32(buffer,part->size);
	if((r=nvt_spi_write(ts,(uint8_t)(length&0x7fU),buffer,3))!=0)return r;
	nvt_put_le32(buffer,part->crc);
	return nvt_spi_write(ts,(uint8_t)(checksum&0x7fU),buffer,4);
}

static int nvt_fw_write_sram(nvt_ts*ts,uint8_t*buffer,const uint8_t*data,uint32_t address,uint32_t size){
	int r;
	while(size){
		uint32_t chunk=MIN(size,NVT_FW_XFER_LEN);
		if((r=nvt_set_page(ts,address))!=0)return r;
		buffer[0]=(uint8_t)(address&0x7fU);
		memcpy(buffer+1U,data,chunk);
		if((r=nvt_spi_write_raw(ts,buffer,chunk+1U))!=0)return r;
		address+=chunk;
		data+=chunk;
		size-=chunk;
	}
	return 0;
}

static int nvt_fw_wait_auto_copy(nvt_ts*ts){
	uint8_t value=0;
	int r;
	for(unsigned i=0;i<200U;i++){
		if((r=nvt_read_addr(ts,NVT_TX_AUTO_COPY_ADDR,&value,1))!=0)return r;
		if(!value)return 0;
		usleep(1000);
	}
	dev_err(&ts->dev,"cascaded die copy did not drain (%#x)",value);
	return ETIMEDOUT;
}

static int nvt_fw_crc_enable(nvt_ts*ts){
	static const uint8_t clear[6]={0};
	static const uint8_t command[]={NVT_HOST_CMD_CRC_ENABLE,0};
	int r;
	if((r=nvt_set_page(ts,ts->event_buf))!=0)return r;
	if((r=nvt_spi_write(ts,NVT_EVENT_MAP_RESET_COMPLETE,clear,sizeof(clear)))!=0)return r;
	return nvt_spi_write(ts,NVT_EVENT_MAP_HOST_CMD,command,sizeof(command));
}

static void nvt_fw_report_crc(nvt_ts*ts){
	uint8_t flags;
	uint8_t golden[4];
	uint8_t result[4];
	if(nvt_read_addr(ts,NVT_BLD_CRC_FLAG_ADDR,&flags,1))return;
	dev_err(&ts->dev,"bootloader CRC %#x: done %u ILM %u DLM %u",flags,!!(flags&NVT_BLD_CRC_DONE),!!(flags&NVT_BLD_CRC_ILM_OK),!!(flags&NVT_BLD_CRC_DLM_OK));
	if(!nvt_read_addr(ts,NVT_G_ILM_CHECKSUM_ADDR,golden,4)&&!nvt_read_addr(ts,NVT_R_ILM_CHECKSUM_ADDR,result,4))
		dev_err(&ts->dev,"ILM checksum %08x result %08x",nvt_get_le32(golden),nvt_get_le32(result));
	if(!nvt_read_addr(ts,NVT_G_DLM_CHECKSUM_ADDR,golden,4)&&!nvt_read_addr(ts,NVT_R_DLM_CHECKSUM_ADDR,result,4))
		dev_err(&ts->dev,"DLM checksum %08x result %08x",nvt_get_le32(golden),nvt_get_le32(result));
}

static int nvt_wait_fw_state(nvt_ts*ts,uint8_t minimum,unsigned tries){
	uint8_t state[5]={0};
	int r;
	for(unsigned i=0;i<tries;i++){
		if((r=nvt_read_addr(ts,ts->event_buf|NVT_EVENT_MAP_RESET_COMPLETE,state,sizeof(state)))!=0)return r;
		if(state[0]>=minimum&&state[0]<=NVT_RESET_STATE_MAX)return 0;
		msleep(10);
	}
	dev_dbg(&ts->dev,"firmware state %#x did not reach %#x",state[0],minimum);
	return ETIMEDOUT;
}

static int nvt_fw_download(nvt_ts*ts,const firmware*fw,const nvt_fw_image*image,uint8_t*buffer){
	int r;
	if((r=nvt_bootloader_reset(ts))!=0)return r;
	if((r=nvt_fw_setup_crc_bank(ts,&image->part[0],NVT_ILM_DES_ADDR,NVT_ILM_LENGTH_ADDR,NVT_G_ILM_CHECKSUM_ADDR))!=0)return r;
	if((r=nvt_fw_setup_crc_bank(ts,&image->part[1],NVT_DLM_DES_ADDR,NVT_DLM_LENGTH_ADDR,NVT_G_DLM_CHECKSUM_ADDR))!=0)return r;
	if(image->cascade&&(r=nvt_write_addr(ts,NVT_TX_AUTO_COPY_ADDR,NVT_TX_AUTO_COPY_START))!=0)return r;
	for(unsigned i=0;i<image->count;i++){
		const nvt_fw_partition*part=&image->part[i];
		if(!part->size)continue;
		if((r=nvt_fw_write_sram(ts,buffer,fw->data+part->bin_addr,part->sram_addr,part->size+1U))!=0)return r;
	}
	if(image->cascade&&(r=nvt_fw_wait_auto_copy(ts))!=0)return r;
	if((r=nvt_fw_crc_enable(ts))!=0)return r;
	if((r=nvt_write_addr(ts,NVT_BOOT_RDY_ADDR,1))!=0)return r;
	usleep(5000);
	return nvt_wait_fw_state(ts,NVT_RESET_STATE_INIT,11);
}

static int nvt_fw_strap_index(nvt_ts*ts,unsigned*index){
	gpio_desc*strap;
	int r;
	int value;
	if(unlikely(!index))return EINVAL;
	errno=0;
	strap=gpiod_get(&ts->dev,ts->downstream?"novatek,lcd_id":"lcd-id",0);
	if(!strap)return errno?:EPROBE_DEFER;
	if((r=gpiod_direction_input(strap))==0){
		value=gpiod_get_value(strap);
		if(value==0||value==1){
			*index=(unsigned)value;
			r=0;
		}else r=value?:EIO;
	}
	gpiod_put(strap);
	return r;
}

/* The partition's own filesystem, whatever it is: vendor and odm are ext4 on some devices, erofs on others. */
static int nvt_fw_partition_request(nvt_ts*ts,const char*partition,const char*name){
	char label[FILE_NAME_MAX];
	const char*suffix=board_slot_suffix();
	int r=ENAMETOOLONG;
	if(snprintf(label,sizeof(label),"%s%s",partition,suffix)<(int)sizeof(label))
		r=request_firmware_partition(&ts->fw,label,"firmware",name,&ts->dev);
	if(firmware_missing(r)&&suffix[0])
		r=request_firmware_partition(&ts->fw,partition,"firmware",name,&ts->dev);
	return r;
}

/*
 * Novatek's Android driver names an image novatek_<chip>_<project>_fw_<panel>.bin
 * where firmware-name says <chip>-<project>-<panel>.bin; anything else keeps its name.
 */
static void nvt_fw_android_name(const char*name,char*out,size_t capacity){
	const char*base=strrchr(name,'/'),*first,*last,*extension;
	int written=-1;
	base=base?base+1:name;
	first=strchr(base,'-');
	last=strrchr(base,'-');
	extension=strrchr(base,'.');
	if(first&&last!=first&&extension&&extension>last)
		written=snprintf(
			out,capacity,"novatek_%.*s_%.*s_fw_%.*s%s",
			(int)(first-base),base,(int)(last-first-1),first+1,(int)(extension-last-1),last+1,extension
		);
	if(written<0||(size_t)written>=capacity)strlcpy(out,base,capacity);
}

/*
 * The vendor binding names no image: as Novatek's Android driver, take the
 * odm partition's novatek_nt36532_*_fw_<panel>.bin, the LCD strap reading 0
 * for the CSOT panel and 1 for BOE.
 */
int nvt_fw_downstream_names(nvt_ts*ts){
	static const char*const panels[]={"_fw_csot.bin","_fw_boe.bin"};
	static const char prefix[]="novatek_nt36532_";
	char name[FILE_NAME_MAX];
	char path[FILE_PATH_MAX];
	const char*suffix=board_slot_suffix();
	file*folder=NULL;
	size_t length;
	int r;
	snprintf(name,sizeof(name),"odm%s",suffix);
	r=firmware_partition_url(name,"firmware",path,sizeof(path));
	if(!r)r=file_open(NULL,&folder,path,FILE_READ|FILE_URL);
	if(firmware_missing(r)&&suffix[0]){
		r=firmware_partition_url("odm","firmware",path,sizeof(path));
		if(!r)r=file_open(NULL,&folder,path,FILE_READ|FILE_URL);
	}
	if(firmware_missing(r))return EPROBE_DEFER;
	if(r)return r;
	for(size_t index=0;!(r=file_readdir(folder,index,name,sizeof(name)));index++){
		length=strlen(name);
		if(strncmp(name,prefix,sizeof(prefix)-1U))continue;
		for(unsigned i=0;i<ARRAY_SIZE(panels);i++){
			size_t suffix=strlen(panels[i]);
			if(length<sizeof(prefix)-1U+suffix||strcmp(name+length-suffix,panels[i])||ts->fw_names[i])continue;
			if(!(ts->fw_names[i]=strdup(name))){
				file_unref(folder);
				return ENOMEM;
			}
		}
	}
	file_unref(folder);
	if(r!=ENOENT)return r;
	if(!ts->fw_names[0]&&!ts->fw_names[1])return EPROBE_DEFER;
	ts->fw_count=ARRAY_SIZE(panels);
	return 0;
}

/* A missing image defers the probe: the partition holding it may not be scanned yet. */
int nvt_fw_request(nvt_ts*ts){
	char android[FILE_NAME_MAX];
	const char*name;
	unsigned index;
	int r;
	if(!ts->fw_count)return 0;
	if(ts->fw_count==1)name=ts->fw_names[0];
	else{
		if((r=nvt_fw_strap_index(ts,&index))!=0)return r;
		name=ts->fw_names[index];
		if(!name){
			dev_err(&ts->dev,"no firmware image for LCD strap %u",index);
			return ENOENT;
		}
	}
	r=request_firmware(&ts->fw,name,&ts->dev);
	if(firmware_missing(r)){
		nvt_fw_android_name(name,android,sizeof(android));
		r=nvt_fw_partition_request(ts,"odm",android);
		/* some devices keep it in vendor (/vendor/firmware), whatever the chip */
		if(firmware_missing(r))
			r=nvt_fw_partition_request(ts,"vendor",android);
	}
	if(firmware_missing(r)){
		dev_dbg(&ts->dev,"firmware %s not available yet: %s",name,strerror(r));
		return EPROBE_DEFER;
	}
	if(r){
		dev_err(&ts->dev,"failed to request %s: %s",name,strerror(r));
		return r;
	}
	ts->fw_name=name;
	dev_info(&ts->dev,"loaded firmware %s (%zu bytes)",ts->fw->name?:name,ts->fw->size);
	return 0;
}

int nvt_fw_load(nvt_ts*ts){
	const firmware*fw=ts->fw;
	nvt_fw_image*image=NULL;
	uint8_t*buffer=NULL;
	const char*name=ts->fw_name;
	int r;
	if(!fw)return 0;
	image=malloc(sizeof(*image));
	buffer=malloc(NVT_FW_XFER_LEN+1U);
	if(!image||!buffer){
		r=ENOMEM;
		goto out;
	}
	if((r=nvt_fw_parse(ts,fw,image))!=0)goto out;
	if(image->cascade!=ts->cascade){
		r=ENODEV;
		goto out;
	}
	for(unsigned i=0;i<3U;i++){
		r=nvt_fw_download(ts,fw,image,buffer);
		if(!r){
			dev_dbg(&ts->dev,"loaded %s",name);
			goto out;
		}
		dev_dbg(&ts->dev,"%s download attempt %u failed: %s",name,i+1U,strerror(r));
	}
	dev_err(&ts->dev,"failed to download %s",name);
	nvt_fw_report_crc(ts);
out:
	free(buffer);
	free(image);
	return r;
}
