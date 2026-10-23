/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "smem-smbios"
#include"qcom-smem.h"
#include<stdio.h>
#include<string.h>
#include<kernel/core/fdt.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/crypt/hash.h>
#include<kernel/firmware/smbios-platform.h>

#define SOCINFO_SERIAL_VERSION  10U
#define SOCINFO_SERIAL_OFFSET   96U
#define SOCINFO_CHIP_ID_VERSION 13U
#define SOCINFO_CHIP_ID_OFFSET  124U
#define SOCINFO_CHIP_ID_LENGTH  32U

#define SOCINFO_ID_OFFSET 4U

#define SMEM_DDR_INFO_ITEM 603U
#define DDR_PARTS_END      66U
#define DDR_FREQ_OFFSET    72U
#define DDR_FREQ_STRIDE    8U

/* Unversioned: the size tells the layout, as in Linux's smem_dramc. */
typedef struct ddr_layout{
	size_t frequencies;
	size_t channels_offset;
}ddr_layout;

static bool ddr_layout_for(size_t size,ddr_layout*layout){
	if(size==200U||size==224U)*layout=(ddr_layout){13U,192U};
	else if(size==208U)*layout=(ddr_layout){14U,200U};
	else if(size>=272U)*layout=(ddr_layout){14U,208U};
	else return false;
	return true;
}

static uint8_t ddr_smbios_type(uint8_t type){
	switch(type){
		case 1:return 0x1BU;
		case 2:return 0x1CU;
		case 5:return 0x1DU;
		case 6:case 7:return 0x1EU;
		case 8:case 9:return 0x23U;
		default:return 0;
	}
}

static void ddr_vendor(uint8_t id,char*name,size_t size){
	switch(id){
		case 0x01:snprintf(name,size,"Samsung");break;
		case 0x06:snprintf(name,size,"SK hynix");break;
		case 0xFF:snprintf(name,size,"Micron");break;
		default:snprintf(name,size,"JEDEC vendor 0x%02X",id);break;
	}
}

static void describe_memory(smbios_platform_info*info){
	size_t size=0;
	ddr_layout layout;
	const uint8_t*ddr=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMEM_DDR_INFO_ITEM,&size);
	if(!ddr||!ddr_layout_for(size,&layout)||layout.channels_offset>=size)return;
	uint32_t highest=0;
	for(size_t i=0;i<layout.frequencies;i++){
		const uint8_t*entry=ddr+DDR_FREQ_OFFSET+i*DDR_FREQ_STRIDE;
		uint32_t khz=smem_read_le32(entry);
		if(entry[4]&&khz>highest)highest=khz;
	}
	info->memory_type=ddr_smbios_type(ddr[1]);
	ddr_vendor(ddr[0],info->memory_vendor,sizeof(info->memory_vendor));
	if(highest/500U<=UINT16_MAX)info->memory_speed=(uint16_t)(highest/500U);
	if(ddr[layout.channels_offset]<=8U)info->memory_width=(uint16_t)(ddr[layout.channels_offset]*16U);
}

/* The last 16 bytes of SHA-1 over the serial, as the platform UEFI derives the UUID. */
static bool serial_uuid(uint32_t serial,uint8_t uuid[16]){
	uint8_t input[16]={0},digest[CRYPTO_SHA1_DIGEST_SIZE];
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA1);
	bool done=false;
	input[0]=(uint8_t)serial,input[1]=(uint8_t)(serial>>8),input[2]=(uint8_t)(serial>>16),input[3]=(uint8_t)(serial>>24);
	if(!hash)return false;
	if(!crypto_hash_update(hash,input,sizeof(input))&&!crypto_hash_final(hash,digest,sizeof(digest))){
		memcpy(uuid,digest+sizeof(digest)-16U,16U);
		done=true;
	}
	crypto_hash_free(hash);
	return done;
}

static void describe(smbios_platform_info*info){
	size_t size=0;
	const uint8_t*socinfo;
	if(!qcom_smem_is_available())return;
	if((socinfo=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMEM_SOCINFO_ITEM,&size))&&size>=8U){
		uint32_t format=smem_read_le32(socinfo),id=smem_read_le32(socinfo+SOCINFO_ID_OFFSET);
		if(format>=SOCINFO_SERIAL_VERSION&&size>=SOCINFO_SERIAL_OFFSET+4U){
			uint32_t serial=smem_read_le32(socinfo+SOCINFO_SERIAL_OFFSET);
			if(serial){
				snprintf(info->serial,sizeof(info->serial),"%u",serial);
				info->has_uuid=serial_uuid(serial,info->uuid);
			}
		}
		if(format>=SOCINFO_CHIP_ID_VERSION&&size>=SOCINFO_CHIP_ID_OFFSET+SOCINFO_CHIP_ID_LENGTH){
			const char*chip=(const char*)socinfo+SOCINFO_CHIP_ID_OFFSET;
			size_t length=strnlen(chip,SOCINFO_CHIP_ID_LENGTH);
			if(length&&length<sizeof(info->soc)){
				memcpy(info->soc,chip,length);
				info->soc[length]=0;
			}
		}
		if(!*info->soc&&qcom_soc_id_name(id))snprintf(info->soc,sizeof(info->soc),"%s",qcom_soc_id_name(id));
		if(qcom_soc_product_name(fdt_address,id))
			snprintf(info->processor,sizeof(info->processor),"%s",qcom_soc_product_name(fdt_address,id));
	}
	describe_memory(info);
}

static const smbios_platform_source smem_source={.describe=describe};
REGISTER_SMBIOS_PLATFORM_SOURCE(smem_source);
