/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36536 identification, firmware download, and event input. */

#define TAG "novatek-nt36532"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include "novatek-nt36532.h"

#define NVT36_ENG_RST_ADDR           0x7fff80U
#define NVT36_BOOT_RDY_ADDR          0x1fb50dU
#define NVT36_TX_AUTO_COPY_EN        0x1fc825U
#define NVT36_ILM_LENGTH_ADDR        0x1fcc34U
#define NVT36_DLM_LENGTH_ADDR        0x1fcc44U
#define NVT36_ILM_DES_ADDR           0x1fcc30U
#define NVT36_DLM_DES_ADDR           0x1fcc40U
#define NVT36_G_ILM_CHECKSUM_ADDR    0x1fcc38U
#define NVT36_G_DLM_CHECKSUM_ADDR    0x1fcc48U
#define NVT36_FW_SECTOR_SIZE         4096U
#define NVT36_FW_END_FLAG_LEN        3U

bool nvt36_trim_matches(const uint8_t id[6]){
	return id[0]==0x15U&&id[3]==0x23U&&id[4]==0x65U&&id[5]==0x03U;
}

static int nvt36_log_trim_id(nvt_ts*ts,uint32_t address){
	uint8_t id[6]={0};
	CHKRET(nvt_set_page(ts,address));
	CHKRET(nvt_spi_write(ts,(uint8_t)(address&0x7fU),id,sizeof(id)));
	CHKRET(nvt_spi_read(ts,(uint8_t)(address&0x7fU),id,sizeof(id)));
	dev_debug(&ts->dev,"NT36536 trim ID %02x %02x %02x %02x %02x %02x",
		id[0],id[1],id[2],id[3],id[4],id[5]);
	if(!nvt36_trim_matches(id)){
		dev_err(&ts->dev,"SPI device is not the expected NT36536");
		return ENODEV;
	}
	return 0;
}

int nvt36_identify(nvt_ts*ts){
	uint8_t strap=0;
	int r;
	if(!ts)return EINVAL;
	dev_debug(&ts->dev,"NT36536 identification: engineering reset");
	if((r=nvt_write_addr(ts,NVT36_ENG_RST_ADDR,0x5a))!=0)return r;
	usleep(1000);
	usleep(10000);
	if((r=nvt_bootloader_reset(ts))!=0)return r;
	if((r=nvt36_log_trim_id(ts,NVT_CHIP_VER_TRIM_ADDR))!=0)return r;
	if((r=nvt_read_addr(ts,NVT_ENB_CASC_ADDR,&strap,1))!=0)return r;
	ts->cascade=!(strap&NVT_ENB_CASC_SINGLE);
	ts->event_buf=NVT36_EVENT_BUF_ADDR;
	ts->chip_identified=true;
	dev_debug(&ts->dev,"NT36536 cascade=%u strap=%02x event buffer %#x",
		ts->cascade,strap,ts->event_buf);
	return 0;
}

static int nvt36_add_partition(
	const firmware*fw,nvt36_partition*parts,unsigned*count,
	uint32_t bin_addr,uint32_t sram_addr,uint32_t size,uint32_t crc
){
	nvt36_partition*part;
	if(!size)return 0;
	if(*count>=NVT36_FW_MAX_PARTITIONS)return E2BIG;
	if(bin_addr>=fw->size||(uint64_t)size+1U>fw->size-bin_addr)return EINVAL;
	if(sram_addr>0x7fffffU||size>0x7fffffU-sram_addr)return EINVAL;
	part=&parts[(*count)++];
	*part=(nvt36_partition){
		.bin_addr=bin_addr,
		.sram_addr=sram_addr,
		.size=size,
		.crc=crc,
	};
	return 0;
}

int nvt36_parse_firmware(
	const firmware*fw,nvt36_partition*parts,unsigned*count,bool*cascade
){
	uint32_t header_end,limit,position;
	int r;
	if(!fw||!fw->data||!parts||!count||!cascade)return EINVAL;
	*count=0;
	if(fw->size<NVT36_FW_SECTOR_SIZE)return EINVAL;
	if(memcmp(fw->data+fw->size-NVT36_FW_END_FLAG_LEN,"NVT",NVT36_FW_END_FLAG_LEN))return EINVAL;
	if(fw->data[fw->size-NVT36_FW_SECTOR_SIZE]+fw->data[fw->size-NVT36_FW_SECTOR_SIZE+1U]!=0xffU)return EINVAL;
	header_end=nvt_get_le32(fw->data);
	if(header_end<0x30U||header_end>fw->size||header_end%16U)return EINVAL;
	if(fw->data[0x28]&BIT(4))return EOPNOTSUPP;
	*cascade=!!(fw->data[0x20]&BIT(1));
	if(*cascade&&(fw->data[0x29]&BIT(0)))return EOPNOTSUPP;
	limit=header_end;
	for(position=0x30U;position<=header_end-0x10U;position+=0x10U){
		if(nvt_get_le32(fw->data+position+4U)&&!nvt_get_le32(fw->data+position+8U)){
			limit=position+0x10U;
			break;
		}
	}
	if(*cascade&&limit>header_end/2U)return EINVAL;
	for(unsigned i=0;i<2U;i++){
		position=i*12U;
		if(!nvt_get_le32(fw->data+position+8U))return EINVAL;
		r=nvt36_add_partition(
			fw,parts,count,
			nvt_get_le32(fw->data+position),
			nvt_get_le32(fw->data+position+4U),
			nvt_get_le32(fw->data+position+8U),
			nvt_get_le32(fw->data+0x18U+i*4U)
		);
		if(r)return r;
	}
	for(position=0x30U;position<=limit-0x10U;position+=0x10U){
		r=nvt36_add_partition(
			fw,parts,count,
			nvt_get_le32(fw->data+position+8U),
			nvt_get_le32(fw->data+position),
			nvt_get_le32(fw->data+position+4U),
			nvt_get_le32(fw->data+position+12U)
		);
		if(r)return r;
	}
	if(*cascade){
		position=limit*2U-0x10U;
		if(position+0x10U>fw->size)return EINVAL;
		if(nvt_get_le32(fw->data+position+8U)!=limit)return EINVAL;
		r=nvt36_add_partition(
			fw,parts,count,
			nvt_get_le32(fw->data+position+8U),
			nvt_get_le32(fw->data+position),
			nvt_get_le32(fw->data+position+4U),
			nvt_get_le32(fw->data+position+12U)
		);
		if(r)return r;
	}
	if(*count<2U)return EINVAL;
	return 0;
}

static int nvt36_write_le24(nvt_ts*ts,uint32_t address,uint32_t value){
	uint8_t data[]={
		(uint8_t)value,
		(uint8_t)(value>>8),
		(uint8_t)(value>>16),
	};
	CHKRET(nvt_set_page(ts,address));
	return nvt_spi_write(ts,(uint8_t)(address&0x7fU),data,sizeof(data));
}

static int nvt36_write_le32(nvt_ts*ts,uint32_t address,uint32_t value){
	uint8_t data[]={
		(uint8_t)value,
		(uint8_t)(value>>8),
		(uint8_t)(value>>16),
		(uint8_t)(value>>24),
	};
	CHKRET(nvt_set_page(ts,address));
	return nvt_spi_write(ts,(uint8_t)(address&0x7fU),data,sizeof(data));
}

static int nvt36_set_crc_banks(nvt_ts*ts,const nvt36_partition*parts){
	CHKRET(nvt36_write_le24(ts,NVT36_ILM_DES_ADDR,parts[0].sram_addr));
	CHKRET(nvt36_write_le24(ts,NVT36_ILM_LENGTH_ADDR,parts[0].size));
	CHKRET(nvt36_write_le32(ts,NVT36_G_ILM_CHECKSUM_ADDR,parts[0].crc));
	CHKRET(nvt36_write_le24(ts,NVT36_DLM_DES_ADDR,parts[1].sram_addr));
	CHKRET(nvt36_write_le24(ts,NVT36_DLM_LENGTH_ADDR,parts[1].size));
	return nvt36_write_le32(ts,NVT36_G_DLM_CHECKSUM_ADDR,parts[1].crc);
}

static int nvt36_write_partition(
	nvt_ts*ts,const firmware*fw,const nvt36_partition*part,uint8_t*buffer
){
	size_t remaining=(size_t)part->size+1U;
	uint32_t binary=part->bin_addr,sram=part->sram_addr;
	while(remaining){
		size_t chunk=MIN(remaining,(size_t)NVT36_FW_XFER_LEN);
		CHKRET(nvt_set_page(ts,sram));
		buffer[0]=(uint8_t)(sram&0x7fU);
		memcpy(buffer+1U,fw->data+binary,chunk);
		CHKRET(nvt_spi_write_raw(ts,buffer,chunk+1U));
		sram+=chunk;
		binary+=chunk;
		remaining-=chunk;
	}
	return 0;
}

static int nvt36_wait_dma(nvt_ts*ts){
	uint8_t value=0;
	int r;
	for(unsigned i=0;i<200U;i++){
		if((r=nvt_read_addr(ts,NVT36_TX_AUTO_COPY_EN,&value,1))!=0)return r;
		if(!value)return 0;
		usleep(1000);
	}
	dev_err(&ts->dev,"NT36536 auto-copy timed out, status=%02x",value);
	return ETIMEDOUT;
}

static int nvt36_wait_reset(nvt_ts*ts){
	uint8_t state[5]={0};
	int r;
	for(unsigned i=0;i<100U;i++){
		usleep(10000);
		if((r=nvt_read_addr(ts,ts->event_buf|NVT_EVENT_MAP_RESET_COMPLETE,state,sizeof(state)))!=0)return r;
		if(state[0]>=NVT_RESET_STATE_INIT&&state[0]<=NVT_RESET_STATE_MAX)return 0;
	}
	dev_err(&ts->dev,"NT36536 reset-state timeout: %02x %02x %02x %02x %02x",
		state[0],state[1],state[2],state[3],state[4]);
	return ETIMEDOUT;
}

static const uint16_t nvt36_firmware_pids[]={0x6097U,0x609fU};

int nvt36_validate_firmware_info(const uint8_t info[38],uint16_t*pid){
	unsigned i;
	if(!info||!pid)return EINVAL;
	*pid=nvt_get_le16(info+34U);
	if(info[0]+info[1]!=0xffU)return EIO;
	for(i=0;i<ARRAY_SIZE(nvt36_firmware_pids);i++)
		if(*pid==nvt36_firmware_pids[i])return 0;
	return ENODEV;
}

static int nvt36_check_firmware_info(nvt_ts*ts){
	uint8_t info[38]={0};
	uint16_t pid;
	int r;
	CHKRET(nvt_read_addr(ts,ts->event_buf|NVT_EVENT_MAP_FWINFO,info,sizeof(info)));
	r=nvt36_validate_firmware_info(info,&pid);
	dev_debug(&ts->dev,"NT36536 firmware %02x.%02x event protocol %02x PID %04x",
		info[0],info[13],info[12],pid);
	return r;
}

static int nvt36_upload_once(
	nvt_ts*ts,const firmware*fw,const nvt36_partition*parts,unsigned count,bool cascade
){
	static const uint8_t clear_reset[6]={0};
	static const uint8_t crc_command[]={0xae,0};
	uint8_t*buffer;
	int r;
	if(!(buffer=malloc(NVT36_FW_XFER_LEN+1U)))return ENOMEM;
	if((r=nvt_bootloader_reset(ts))!=0)goto out;
	if((r=nvt36_set_crc_banks(ts,parts))!=0)goto out;
	if(cascade&&(r=nvt_write_addr(ts,NVT36_TX_AUTO_COPY_EN,0x56))!=0)goto out;
	for(unsigned i=0;i<count;i++){
		if((r=nvt36_write_partition(ts,fw,&parts[i],buffer))!=0)goto out;
	}
	dev_debug(&ts->dev,"NT36536 firmware SRAM transfer complete");
	if(cascade){
		if((r=nvt36_wait_dma(ts))!=0)goto out;
		dev_debug(&ts->dev,"NT36536 cascade auto-copy complete");
	}
	if((r=nvt_set_page(ts,ts->event_buf))!=0)goto out;
	if((r=nvt_spi_write(ts,NVT_EVENT_MAP_RESET_COMPLETE,clear_reset,sizeof(clear_reset)))!=0)goto out;
	if((r=nvt_spi_write(ts,NVT_EVENT_MAP_HOST_CMD,crc_command,sizeof(crc_command)))!=0)goto out;
	if((r=nvt_write_addr(ts,NVT36_BOOT_RDY_ADDR,1))!=0)goto out;
	dev_debug(&ts->dev,"NT36536 firmware boot-ready asserted");
	if((r=nvt36_wait_reset(ts))!=0)goto out;
	r=nvt36_check_firmware_info(ts);
out:
	free(buffer);
	return r;
}

int nvt36_fw_load(nvt_ts*ts){
	nvt36_partition parts[NVT36_FW_MAX_PARTITIONS];
	unsigned count=0;
	bool cascade=false;
	int r;
	if(!ts||!ts->fw)return EINVAL;
	if(!ts->chip_identified&&(r=nvt36_identify(ts))!=0)return r;
	if((r=nvt36_parse_firmware(ts->fw,parts,&count,&cascade))!=0)return r;
	dev_info(&ts->dev,"NT36536 firmware: %u partitions%s",
		count,cascade?" with cascade auto-copy":"");
	for(unsigned attempt=0;attempt<3U;attempt++){
		r=nvt36_upload_once(ts,ts->fw,parts,count,cascade);
		if(!r){
			ts->firmware_loaded=true;
			return 0;
		}
		dev_dbg(&ts->dev,"NT36536 firmware attempt %u failed: %s",attempt+1U,strerror(r));
	}
	dev_err(&ts->dev,"failed to download %s: %s",ts->fw_name?:NVT36_DEFAULT_FW_NAME,strerror(r));
	return r;
}

bool nvt36_valid_checksum(const uint8_t*data){
	uint8_t checksum=0;
	if(!data)return false;
	for(unsigned i=0;i<64U;i++)checksum+=data[i+1U];
	checksum=~checksum+1U;
	return checksum==data[65U];
}

bool nvt36_process_packet(nvt_ts*ts,const uint8_t*data){
	unsigned int seen=0;
	if(!ts||!data)return false;
	if(!nvt36_valid_checksum(data)){
		if(!ts->event_errors)
			dev_warn(&ts->dev,"NT36536 event packet checksum mismatch");
		ts->event_errors++;
		return false;
	}
	for(unsigned i=0;i<NVT_MAX_FINGERS;i++){
		unsigned offset=1U+NVT36_TOUCH_RECORD_LEN*i;
		uint8_t status=data[offset]&0x07U;
		int slot=(int)(data[offset]>>3)-1;
		unsigned x,y,width;
		if(slot<0||slot>=NVT_MAX_FINGERS)continue;
		if(status!=NVT36_TOUCH_ENTER&&status!=NVT36_TOUCH_MOVING)continue;
		if(seen&(1U<<slot))continue;
		x=((unsigned)data[offset+1U]<<8)|data[offset+2U];
		y=((unsigned)data[offset+3U]<<8)|data[offset+4U];
		if(x>ts->prop.max_x||y>ts->prop.max_y)continue;
		seen|=1U<<slot;
		width=data[offset+5U]?data[offset+5U]:1U;
		input_mt_slot(&ts->input,(unsigned)slot);
		input_mt_report_slot_state(&ts->input,MT_TOOL_FINGER,true);
		touchscreen_report_pos(&ts->input,&ts->prop,x,y,true);
		input_report_abs(&ts->input,ABS_MT_TOUCH_MAJOR,(int)width);
		input_report_abs(&ts->input,ABS_MT_PRESSURE,1);
		if(!ts->events++)
			dev_debug(&ts->dev,"NT36536 first contact slot %d at %u,%u width %u",slot,x,y,width);
	}
	input_mt_sync_frame(&ts->input);
	input_sync(&ts->input);
	return true;
}

int nvt36_process_event(nvt_ts*ts){
	uint8_t data[NVT36_POINT_DATA_LEN+1U]={0};
	int r;
	if(!ts)return EINVAL;
	CHKRET(mutex_lock(&ts->lock));
	if(!__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))r=0;
	else if((r=nvt_spi_read(ts,0,data+1U,NVT36_POINT_DATA_LEN))==0){
		bool valid=nvt36_process_packet(ts,data);
		if(!ts->reports++)dev_info(&ts->dev,"NT36536 first report read: checksum %s, IRQs %u",
			valid?"valid":"invalid",__atomic_load_n(&ts->irq_events,__ATOMIC_RELAXED));
	}
	mutex_unlock(&ts->lock);
	return r;
}
