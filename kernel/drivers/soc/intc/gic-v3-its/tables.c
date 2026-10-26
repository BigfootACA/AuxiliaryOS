/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "gic-its"
#include"gic-v3-its-internal.h"

int its_device_table_layout(unsigned bits,unsigned entry,size_t page_size,size_t*size,uint64_t*limit){
	if(!bits||bits>32||!entry||entry>32||!size||!limit||
		(page_size!=SIZE_4KB&&page_size!=SIZE_16KB&&page_size!=SIZE_64KB))return EINVAL;
	*size=round_up(MIN((1ULL<<bits)*entry,(uint64_t)page_size*256),page_size);
	*limit=*size/entry;
	return 0;
}

static int its_setup_table(gic_its*its,unsigned index){
	uint64_t original,value,readback,limit=0;
	unsigned type,entry;
	size_t size,page_size=SIZE_64KB;
	its_table*table=&its->tables[index];
	int r;
	original=mmio_read64((uint8_t*)its->base+GITS_BASER+index*8);
	type=(unsigned)(original>>GITS_BASER_TYPE_SHIFT)&7U;
	entry=((unsigned)(original>>GITS_BASER_ENTRY_SHIFT)&0x1fU)+1U;
	if(type!=GITS_BASER_TYPE_DEVICE&&type!=GITS_BASER_TYPE_COLL)return 0;
	/* Retire inherited mappings and negotiate the hardware's table page size.
	 * At 64 KiB, BASER[15:12] encodes PA[51:48], not a page offset. */
	value=original&((7ULL<<GITS_BASER_TYPE_SHIFT)|(0x1fULL<<GITS_BASER_ENTRY_SHIFT));
	value|=GITS_BASER_SHAREABLE|GITS_BASER_CACHEABLE;
	for(;;){
		uint64_t page_bits=GITS_BASER_PAGE_4K;
		if(page_size==SIZE_64KB)page_bits=GITS_BASER_PAGE_64K;
		else if(page_size==SIZE_16KB)page_bits=GITS_BASER_PAGE_16K;
		mmio_write64((uint8_t*)its->base+GITS_BASER+index*8,value|page_bits);
		readback=mmio_read64((uint8_t*)its->base+GITS_BASER+index*8);
		if((readback&GITS_BASER_PAGE_MASK)==page_bits)break;
		if(page_size==PAGE_SIZE)return ENOTSUP;
		page_size/=4;
	}
	value=readback;
	if(type==GITS_BASER_TYPE_DEVICE){
		if((r=its_device_table_layout(its->device_bits,entry,page_size,&size,&limit)))return r;
	}else size=round_up((size_t)entry*its->collection_count,page_size);
	if(size/page_size>256)return E2BIG;
	if(!(table->cpu=dma_alloc_coherent(its->dev,size,&table->dma)))return ENOMEM;
	table->size=size;
	if((table->dma&~GITS_BASER_ADDR_MASK)||(table->dma&(page_size-1)))return ERANGE;
	value=(table->dma&GITS_BASER_ADDR_MASK)|
		(value&~(GITS_BASER_ADDR_MASK|GITS_BASER_PAGES_MASK))|
		((size/page_size)-1)|GITS_BASER_VALID;
	mmio_write64((uint8_t*)its->base+GITS_BASER+index*8,value);
	readback=mmio_read64((uint8_t*)its->base+GITS_BASER+index*8);
	uint64_t required=GITS_BASER_VALID|GITS_BASER_ADDR_MASK|GITS_BASER_PAGE_MASK|GITS_BASER_PAGES_MASK;
	if((value&required)!=(readback&required))return EIO;
	if(type==GITS_BASER_TYPE_DEVICE){
		its->device_limit=MIN(its->device_limit,limit);
		dev_info(its->dev,"GIC ITS device table: %llu entries, %zu bytes",
			(unsigned long long)limit,size);
	}
	return 0;
}

int its_setup_hardware(gic_its*its){
	uint64_t cbaser,readback;
	int r;
	mmio_write32((uint8_t*)its->base+GITS_CTLR,0);
	if((r=its_wait_ctlr(its,GITS_CTLR_QUIESCENT,true))!=0)return r;
	its->device_limit=1ULL<<its->device_bits;
	for(unsigned i=0;i<GITS_BASER_COUNT;i++)
		if((r=its_setup_table(its,i))!=0)return r;
	its->cmdq=dma_alloc_coherent(its->dev,GITS_CMDQ_SIZE,&its->cmdq_dma);
	if(!its->cmdq)return ENOMEM;
	if(its->cmdq_dma&~GITS_CBASER_ADDR_MASK)return ERANGE;
	cbaser=(its->cmdq_dma&GITS_CBASER_ADDR_MASK)|
		GITS_CBASER_SHAREABLE|GITS_CBASER_CACHEABLE|
		(GITS_CMDQ_SIZE/PAGE_SIZE-1)|GITS_BASER_VALID;
	mmio_write64((uint8_t*)its->base+GITS_CBASER,cbaser);
	readback=mmio_read64((uint8_t*)its->base+GITS_CBASER);
	if(!(readback&GITS_BASER_VALID))return EIO;
	mmio_write64((uint8_t*)its->base+GITS_CWRITER,0);
	its->cmd_write=0;
	mmio_write32((uint8_t*)its->base+GITS_CTLR,GITS_CTLR_ENABLE);
	return its_wait_ctlr(its,GITS_CTLR_ENABLE,true);
}
