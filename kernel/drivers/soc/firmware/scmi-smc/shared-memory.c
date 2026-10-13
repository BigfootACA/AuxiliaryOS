/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#include"scmi-smc.h"
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>

uint32_t scmi_get_le32(const void*buffer){
	const uint8_t*p=buffer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

uint64_t scmi_get_le64(const void*buffer){
	const uint8_t*p=buffer;
	return (uint64_t)scmi_get_le32(p)|((uint64_t)scmi_get_le32(p+4)<<32);
}

void scmi_put_le32(void*buffer,uint32_t value){
	uint8_t*p=buffer;
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

void scmi_put_le64(void*buffer,uint64_t value){
	scmi_put_le32(buffer,(uint32_t)value);
	scmi_put_le32((uint8_t*)buffer+4,(uint32_t)(value>>32));
}

uint32_t scmi_shmem_read32_region(uint8_t*base,uint8_t io_width,unsigned offset){
	uint8_t*p=base+offset;
	if(io_width==4)return mmio_read32(p);
	return (uint32_t)mmio_read8(p)|((uint32_t)mmio_read8(p+1)<<8)|((uint32_t)mmio_read8(p+2)<<16)|((uint32_t)mmio_read8(p+3)<<24);
}

void scmi_shmem_write32_region(uint8_t*base,uint8_t io_width,unsigned offset,uint32_t value){
	uint8_t*p=base+offset;
	if(io_width==4){
		mmio_write32(p,value);
		return;
	}
	mmio_write8(p,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
	mmio_write8(p+2,(uint8_t)(value>>16));
	mmio_write8(p+3,(uint8_t)(value>>24));
}

uint32_t scmi_shmem_read32(scmi_smc_data*data,unsigned offset){
	return scmi_shmem_read32_region(data->shmem,data->io_width,offset);
}

void scmi_shmem_write32(scmi_smc_data*data,unsigned offset,uint32_t value){
	scmi_shmem_write32_region(data->shmem,data->io_width,offset,value);
}

void scmi_shmem_write(scmi_smc_data*data,unsigned offset,const void*buffer,size_t length){
	const uint8_t*source=buffer;
	if(data->io_width==4){
		while(length>=4U){
			mmio_write32(data->shmem+offset,scmi_get_le32(source));
			offset+=4U;
			source+=4U;
			length-=4U;
		}
		if(length){
			uint32_t value=mmio_read32(data->shmem+offset);
			for(size_t i=0;i<length;i++)
				value=(value&~(UINT32_C(0xff)<<(i*8U)))|((uint32_t)source[i]<<(i*8U));
			mmio_write32(data->shmem+offset,value);
		}
		return;
	}
	for(size_t i=0;i<length;i++)mmio_write8(data->shmem+offset+i,source[i]);
}

void scmi_shmem_read(scmi_smc_data*data,unsigned offset,void*buffer,size_t length){
	uint8_t*target=buffer;
	if(data->io_width==4){
		while(length){
			uint32_t value=mmio_read32(data->shmem+offset);
			size_t copy=MIN(length,(size_t)4);
			for(size_t i=0;i<copy;i++)target[i]=(uint8_t)(value>>(i*8U));
			offset+=4U;
			target+=copy;
			length-=copy;
		}
		return;
	}
	for(size_t i=0;i<length;i++)target[i]=mmio_read8(data->shmem+offset+i);
}

static int scmi_map_shmem_index(scmi_smc_data*data,unsigned index,uint8_t**shmem,void**mapping,uint64_t*phys,size_t*size,uint8_t*io_width){
	of_phandle_args args;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t base;
	uint64_t region_size;
	uint64_t aligned;
	uint32_t width=0;
	size_t offset;
	size_t mapped_size;
	void*result;
	int r;
	if(unlikely(!data||!data->dev||!shmem||!mapping||!phys||!size||!io_width||index>INT_MAX))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args(&data->dev->of,"shmem",0,(int)index,&args))!=0)return r;
	if(!of_is_compatible(&args.node,"arm,scmi-shmem"))return ENODEV;
	if((r=of_address_to_resource(&args.node,0,&base,&region_size))!=0)return r;
	if(region_size<SCMI_SHMEM_PAYLOAD+4U||base>UINTN_MAX||region_size>SIZE_MAX)return ERANGE;
	offset=(size_t)(base&(PAGE_SIZE-1U));
	aligned=base-offset;
	if((size_t)region_size>SIZE_MAX-offset||(size_t)region_size+offset>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	mapped_size=round_up((size_t)region_size+offset,PAGE_SIZE);
	result=vmap_phys((uintn_t)aligned,mapped_size,MEM_MMIO,flags);
	if(!result)return errno?:ENOMEM;
	*mapping=result;
	*shmem=(uint8_t*)result+offset;
	*phys=base;
	*size=(size_t)region_size;
	*io_width=of_read_u32(&args.node,"reg-io-width",&width)==0&&width==4U?4U:1U;
	return 0;
}

int scmi_map_tx_shmem(scmi_smc_data*data){
	return scmi_map_shmem_index(data,0,&data->shmem,&data->shmem_mapping,&data->shmem_phys,&data->shmem_size,&data->io_width);
}

int scmi_map_rx_shmem(scmi_smc_data*data){
	int r=scmi_map_shmem_index(data,1,&data->rx_shmem,&data->rx_shmem_mapping,&data->rx_shmem_phys,&data->rx_shmem_size,&data->rx_io_width);
	if(r)return r;
	if(data->rx_shmem_phys==data->shmem_phys){
		vfree(data->rx_shmem_mapping);
		data->rx_shmem_mapping=NULL;
		data->rx_shmem=NULL;
		data->rx_shmem_phys=0;
		data->rx_shmem_size=0;
		data->rx_io_width=0;
		return EINVAL;
	}
	return 0;
}

void scmi_unmap_shmem(scmi_smc_data*data){
	if(!data)return;
	if(data->rx_shmem_mapping)vfree(data->rx_shmem_mapping);
	data->rx_shmem_mapping=NULL;
	data->rx_shmem=NULL;
	data->rx_shmem_phys=0;
	data->rx_shmem_size=0;
	data->rx_io_width=0;
	if(data->shmem_mapping)vfree(data->shmem_mapping);
	data->shmem_mapping=NULL;
	data->shmem=NULL;
	data->shmem_phys=0;
	data->shmem_size=0;
}
