/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "cfi"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/storage/mtd.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>

#define CFI_QUERY_CMD       0x98
#define CFI_QUERY_ADDR      0x55
#define CFI_QUERY_SIG       0x10
#define CFI_CMDSET_ADDR     0x13
#define CFI_SIZE_ADDR       0x27
#define CFI_ERASE_REGIONS   0x2c
#define CFI_REGION_INFO     0x2d
#define CFI_CMDSET_INTEL    0x0001
#define CFI_CMDSET_AMD      0x0002
#define CFI_TIMEOUT         10000000
#define CFI_MAX_BANKS       8

struct cfi_bank{
	void*base;
	uint64_t length;
	unsigned width;
	uint16_t cmdset;
	char name[80];
	mtd_info mtd;
};

struct cfi_device{
	unsigned count;
	struct cfi_bank banks[CFI_MAX_BANKS];
};

static uint32_t cfi_word(unsigned width,uint8_t value){
	uint32_t word=0;
	unsigned i;
	for(i=0;i<width;i++)word|=(uint32_t)value<<(i*8);
	return word;
}

static uint32_t cfi_read_word(struct cfi_bank*bank,uint64_t offset){
	void*addr=(uint8_t*)bank->base+offset;
	switch(bank->width){
		case 1:return mmio_read8(addr);
		case 2:return mmio_read16(addr);
		default:return mmio_read32(addr);
	}
}

static unsigned cfi_mmio_allow(unsigned width){
	switch(width){
		case 1:return MMIO_ALLOW_8;
		case 2:return MMIO_ALLOW_8|MMIO_ALLOW_16;
		default:return MMIO_ALLOW_8|MMIO_ALLOW_16|MMIO_ALLOW_32;
	}
}

static void cfi_write_word(struct cfi_bank*bank,uint64_t offset,uint32_t value){
	void*addr=(uint8_t*)bank->base+offset;
	switch(bank->width){
		case 1:mmio_write8(addr,(uint8_t)value);break;
		case 2:mmio_write16(addr,(uint16_t)value);break;
		default:mmio_write32(addr,value);break;
	}
}

static uint8_t cfi_query_byte(struct cfi_bank*bank,unsigned offset){
	return (uint8_t)cfi_read_word(bank,(uint64_t)offset*bank->width);
}

static uint16_t cfi_query_u16(struct cfi_bank*bank,unsigned offset){
	return (uint16_t)cfi_query_byte(bank,offset)|
		(uint16_t)cfi_query_byte(bank,offset+1)<<8;
}

static void cfi_reset(struct cfi_bank*bank){
	uint8_t cmd=bank->cmdset==CFI_CMDSET_AMD?0xf0:0xff;
	cfi_write_word(bank,0,cfi_word(bank->width,cmd));
}

static int cfi_wait(struct cfi_bank*bank,uint64_t offset,uint32_t expected){
	uint32_t mask=cfi_word(bank->width,0x80);
	uint32_t want=expected&mask;
	unsigned i;
	for(i=0;i<CFI_TIMEOUT;i++)if((cfi_read_word(bank,offset)&mask)==want)return 0;
	RET(ETIMEDOUT);
}

static int cfi_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	struct cfi_bank*bank=mtd->priv;
	int r;
	if(unlikely(!bank||!bank->base))RET(EINVAL);
	if((r=mmio_reads(
		(uint8_t*)bank->base+from,buf,len,cfi_mmio_allow(bank->width)
	))!=0)return r;
	*retlen=len;
	return 0;
}

static uint32_t cfi_load_data(struct cfi_bank*bank,const uint8_t*data){
	uint32_t value=0;
	unsigned i;
	for(i=0;i<bank->width;i++)value|=(uint32_t)data[i]<<(i*8);
	return value;
}

static int cfi_program_word(struct cfi_bank*bank,uint64_t offset,uint32_t value){
	int r;
	if(bank->cmdset==CFI_CMDSET_INTEL){
		cfi_write_word(bank,offset,cfi_word(bank->width,0x40));
		cfi_write_word(bank,offset,value);
		r=cfi_wait(bank,offset,cfi_word(bank->width,0x80));
		cfi_write_word(bank,offset,cfi_word(bank->width,0x50));
		cfi_reset(bank);
		return r;
	}
	if(bank->cmdset==CFI_CMDSET_AMD){
		cfi_write_word(bank,0x555*bank->width,cfi_word(bank->width,0xaa));
		cfi_write_word(bank,0x2aa*bank->width,cfi_word(bank->width,0x55));
		cfi_write_word(bank,0x555*bank->width,cfi_word(bank->width,0xa0));
		cfi_write_word(bank,offset,value);
		r=cfi_wait(bank,offset,value);
		cfi_reset(bank);
		return r;
	}
	RET(ENOTSUP);
}

static int cfi_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	struct cfi_bank*bank=mtd->priv;
	const uint8_t*data=buf;
	size_t done;
	int r;
	if(unlikely(!bank||to%bank->width||len%bank->width))RET(EINVAL);
	for(done=0;done<len;done+=bank->width){
		r=cfi_program_word(bank,to+done,cfi_load_data(bank,data+done));
		if(unlikely(r)){
			*retlen=done;
			return r;
		}
	}
	*retlen=len;
	return 0;
}

static int cfi_erase(mtd_info*mtd,mtd_erase_info*erase){
	struct cfi_bank*bank=mtd->priv;
	uint64_t offset,end;
	int r;
	if(unlikely(!bank||!erase))RET(EINVAL);
	end=erase->addr+erase->len;
	for(offset=erase->addr;offset<end;offset+=mtd->erasesize){
		if(bank->cmdset==CFI_CMDSET_INTEL){
			cfi_write_word(bank,offset,cfi_word(bank->width,0x20));
			cfi_write_word(bank,offset,cfi_word(bank->width,0xd0));
			r=cfi_wait(bank,offset,cfi_word(bank->width,0x80));
			cfi_write_word(bank,offset,cfi_word(bank->width,0x50));
		}else if(bank->cmdset==CFI_CMDSET_AMD){
			cfi_write_word(bank,0x555*bank->width,cfi_word(bank->width,0xaa));
			cfi_write_word(bank,0x2aa*bank->width,cfi_word(bank->width,0x55));
			cfi_write_word(bank,0x555*bank->width,cfi_word(bank->width,0x80));
			cfi_write_word(bank,0x555*bank->width,cfi_word(bank->width,0xaa));
			cfi_write_word(bank,0x2aa*bank->width,cfi_word(bank->width,0x55));
			cfi_write_word(bank,offset,cfi_word(bank->width,0x30));
			r=cfi_wait(bank,offset,cfi_word(bank->width,0xff));
		}else RET(ENOTSUP);
		cfi_reset(bank);
		if(unlikely(r))return r;
	}
	return 0;
}

static int cfi_probe_bank(device*dev,struct cfi_bank*bank,device_mem*res,unsigned index,unsigned width){
	uint64_t reported;
	uint32_t erase_size=0;
	unsigned regions,i;
	int r;
	bank->base=(void*)(uintn_t)res->base;
	bank->length=res->length;
	bank->width=width;
	dev_debug(dev,"query CFI bank %u at 0x%"FMT_H64" width %u",index,res->base,width);
	cfi_write_word(bank,CFI_QUERY_ADDR*width,cfi_word(width,CFI_QUERY_CMD));
	if(cfi_query_byte(bank,CFI_QUERY_SIG)!='Q'||cfi_query_byte(bank,CFI_QUERY_SIG+1)!='R'||cfi_query_byte(bank,CFI_QUERY_SIG+2)!='Y'){
		cfi_reset(bank);
		RET(ENODEV);
	}
	bank->cmdset=cfi_query_u16(bank,CFI_CMDSET_ADDR);
	reported=UINT64_C(1)<<cfi_query_byte(bank,CFI_SIZE_ADDR);
	regions=cfi_query_byte(bank,CFI_ERASE_REGIONS);
	for(i=0;i<regions;i++){
		uint32_t block=(uint32_t)cfi_query_u16(bank,CFI_REGION_INFO+i*4+2)*256;
		if(!erase_size||block<erase_size)erase_size=block;
	}
	cfi_reset(bank);
	if(unlikely(!erase_size||reported>res->length))RET(EINVAL);
	if(snprintf(bank->name,sizeof(bank->name),"%s-bank%u",dev->id,index)<=0)RET(EINVAL);
	bank->mtd.name=bank->name;
	bank->mtd.type=MTD_NORFLASH;
	bank->mtd.flags=MTD_BIT_WRITEABLE;
	if(bank->cmdset==CFI_CMDSET_INTEL||bank->cmdset==CFI_CMDSET_AMD)
		bank->mtd.flags|=MTD_WRITEABLE;
	bank->mtd.size=reported;
	bank->mtd.erasesize=erase_size;
	bank->mtd.writesize=width;
	bank->mtd.dev=dev;
	bank->mtd.priv=bank;
	bank->mtd._read=cfi_read;
	bank->mtd._write=cfi_write;
	bank->mtd._erase=cfi_erase;
	CHKRET(mtd_register(&bank->mtd));
	r=mtd_parse_fixed_partitions(&bank->mtd,&dev->of);
	if(unlikely(r))return r;
	dev_info(
		dev,
		"CFI bank %u size 0x%"FMT_H64" erase 0x%x cmdset 0x%04x",
		index,
		reported,
		erase_size,
		bank->cmdset
	);
	return 0;
}

static int cfi_probe(device*dev){
	struct cfi_device*data;
	device_mem*res;
	uint32_t width=1;
	unsigned index=0;
	int r;
	if(unlikely(!dev||!dev->driver||!(data=dev->data)))RET(EINVAL);
	if(of_read_u32(&dev->of,"bank-width",&width)<0)width=1;
	if(unlikely(width!=1&&width!=2&&width!=4))RET(EINVAL);
	for(res=dev->res;res&&index<CFI_MAX_BANKS;res=res->next,index++){
		r=cfi_probe_bank(dev,&data->banks[index],res,index,width);
		if(unlikely(r))return r;
		data->count++;
	}
	if(unlikely(!data->count))RET(ENODEV);
	if(unlikely(res))RET(E2BIG);
	return 0;
}

static of_match cfi_of_match[]={
	{"cfi-flash",NULL},
	{NULL,NULL},
};

static driver cfi_driver={
	.id="cfi-flash",
	.name="Common Flash Interface NOR",
	.type=DRIVER_GENERIC,
	.probe=cfi_probe,
	.data_size=sizeof(struct cfi_device),
	.of=cfi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(cfi_driver);
