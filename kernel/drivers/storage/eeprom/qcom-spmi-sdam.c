/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SPMI SDAM NVMEM, based on Linux qcom-spmi-sdam.c. */

#define TAG "qcom-spmi-sdam"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/storage/eeprom.h>

#define SDAM_MEM_START       0x40U
#define SDAM_MAP_ID          0x40U
#define SDAM_MAP_VERSION     0x41U
#define SDAM_SIZE            0x44U
#define SDAM_PBS_TRIG_SET    0xe5U
#define SDAM_PBS_TRIG_CLEAR  0xe6U
#define SDAM_BYTES_PER_BLOCK 32U

typedef struct qcom_sdam{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	uint32_t size;
	eeprom_device eeprom;
}qcom_sdam;

static bool sdam_valid(qcom_sdam*sdam,uint32_t offset,size_t bytes){
	uint64_t end=(uint64_t)offset+bytes;
	uint64_t memory_end=(uint64_t)SDAM_MEM_START+sdam->size;
	if(!bytes)return false;
	if(offset>=SDAM_MEM_START&&end<=memory_end)return true;
	return bytes==1&&(offset==SDAM_PBS_TRIG_SET||
		offset==SDAM_PBS_TRIG_CLEAR);
}

static bool sdam_read_only(uint32_t offset,size_t bytes){
	static const uint8_t read_only[]={
		SDAM_MAP_ID,SDAM_MAP_VERSION,SDAM_SIZE,
	};
	uint64_t end=(uint64_t)offset+bytes;
	for(unsigned i=0;i<ARRAY_SIZE(read_only);i++)
		if(offset<=read_only[i]&&end>read_only[i])return true;
	return false;
}

static int sdam_eeprom_read(
	eeprom_device*eeprom,uint32_t offset,void*buffer,size_t bytes
){
	qcom_sdam*sdam=eeprom->priv;
	if(unlikely(!sdam||!sdam_valid(sdam,offset,bytes)||(uint64_t)sdam->base+offset+bytes>UINT16_MAX+1ULL))return ERANGE;
	return spmi_read(&sdam->spmi,(uint16_t)(sdam->base+offset),buffer,bytes);
}

static int sdam_eeprom_write(
	eeprom_device*eeprom,uint32_t offset,const void*buffer,size_t bytes
){
	qcom_sdam*sdam=eeprom->priv;
	if(unlikely(!sdam||!sdam_valid(sdam,offset,bytes)||(uint64_t)sdam->base+offset+bytes>UINT16_MAX+1ULL))return ERANGE;
	if(sdam_read_only(offset,bytes))return EPERM;
	return spmi_write(&sdam->spmi,(uint16_t)(sdam->base+offset),buffer,bytes);
}

static const eeprom_ops sdam_ops={
	.read=sdam_eeprom_read,
	.write=sdam_eeprom_write,
};

static of_match sdam_matches[]={
	{"qcom,spmi-sdam",NULL},
	{NULL,NULL},
};

static int sdam_probe(device*dev){
	qcom_sdam*sdam;
	uint32_t base,size;
	uint8_t blocks;
	int r;
	if(unlikely(!dev||!(sdam=dev->data)))RET(EINVAL);
	if((r=spmi_device_init(dev,&sdam->spmi))!=0)return r;
	if(of_read_u32(&dev->of,"reg",&base)<0||base>UINT16_MAX)
		RET(EINVAL);
	sdam->dev=dev,sdam->base=(uint16_t)base;
	if((uint32_t)sdam->base+SDAM_SIZE>UINT16_MAX||(r=spmi_read(&sdam->spmi,sdam->base+SDAM_SIZE,&blocks,1))!=0)
		return r?:ERANGE;
	if(!blocks)RET(ENODEV);
	size=(uint32_t)blocks*SDAM_BYTES_PER_BLOCK;
	if(size/SDAM_BYTES_PER_BLOCK!=blocks||size<=SDAM_MEM_START||(uint64_t)sdam->base+SDAM_MEM_START+size>UINT16_MAX+1ULL)
		RET(ERANGE);
	sdam->size=size;
	/* Cell offsets count from the peripheral base, past the register header. */
	sdam->eeprom=(eeprom_device){
		.name=dev->id,
		.dev=dev,
		.ops=&sdam_ops,
		.priv=sdam,
		.size=SDAM_MEM_START+size,
		.write_size=1,
		.read_only=false,
	};
	if((r=eeprom_register_device(&sdam->eeprom))!=0)return r;
	dev_info(dev,"Qualcomm SPMI SDAM at %#x (%u bytes)",sdam->base,size);
	return 0;
}

static driver sdam_driver={
	.id="qcom-spmi-sdam",
	.name="Qualcomm SPMI SDAM NVMEM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_sdam),
	.probe=sdam_probe,
	.of=sdam_matches,
};
REGISTER_DRIVER(sdam_driver);
