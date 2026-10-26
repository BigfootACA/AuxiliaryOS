/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../drivers/gpu/adreno/adreno.h"

typedef union adreno_test_buffer{
	uint64_t alignment;
	uint8_t bytes[ADRENO_HFI_BUFFER_BYTES];
}adreno_test_buffer;

typedef struct adreno_test_memory{
	uint8_t bytes[16];
	unsigned writes;
	int error;
}adreno_test_memory;

static int adreno_test_write(void*context,unsigned region,size_t offset,const void*data,size_t size){
	adreno_test_memory*memory=context;
	if(memory->error)return memory->error;
	if(region>1U||offset>8U||size>8U-offset)return ERANGE;
	memcpy(memory->bytes+region*8U+offset,data,size);
	memory->writes++;
	return 0;
}

static size_t adreno_test_block(uint8_t*image,uint32_t address,const uint8_t*data,uint32_t size){
	for(unsigned byte=0;byte<4U;byte++){
		image[byte]=(uint8_t)(address>>(byte*8U));
		image[4U+byte]=(uint8_t)(size>>(byte*8U));
	}
	memset(image+8U,0,8U);
	if(size)memcpy(image+ADRENO_GMU_FW_HEADER_BYTES,data,size);
	return ADRENO_GMU_FW_HEADER_BYTES+size;
}

static int adreno_hfi_selftest(void){
	static const adreno_gmu_fw_region regions[]={
		{0x1000U,8U},{0x4000U,8U},
	};
	static const uint8_t first[]={0x12U,0x34U,0x56U,0x78U};
	static const uint8_t second[]={0x9aU,0xbcU,0xdeU,0xf0U};
	uint8_t image[48];
	uint32_t input[]={0U,0x12345678U,0x90abcdefU},output[8],sequence=UINT32_MAX;
	uint32_t wrapped[]={0U,0x123U,0x456U,0x789U,0xabcU};
	unsigned length=0,passed=0,failed=0;
	adreno_test_memory memory={0};
	adreno_test_buffer*buffer=zalloc(sizeof(*buffer));
	adreno_hfi hfi;
	int error;
	if(!buffer)return ENOMEM;
	#define check(condition,name) do{if(condition){passed++;log_debug("pass: %s",name);}else{failed++;log_error("FAIL: %s",name);}}while(0)
	length=(unsigned)adreno_test_block(image,0x1004U,first,sizeof(first));
	length+=(unsigned)adreno_test_block(image+length,0x4000U,second,sizeof(second));
	error=adreno_gmu_fw_load(image,length,regions,ARRAY_SIZE(regions),adreno_test_write,&memory);
	check(!error&&memory.writes==2U&&!memcmp(memory.bytes+4U,first,sizeof(first))&&
		!memcmp(memory.bytes+8U,second,sizeof(second)),"load bounded GMU firmware blocks");
	memory.writes=0;
	error=adreno_gmu_fw_load(image,length-1U,regions,ARRAY_SIZE(regions),adreno_test_write,&memory);
	check(error==EBADMSG&&!memory.writes,"reject truncated GMU firmware before writes");
	length=(unsigned)adreno_test_block(image,0x8000U,first,sizeof(first));
	memory.writes=0;
	error=adreno_gmu_fw_load(image,length,regions,ARRAY_SIZE(regions),adreno_test_write,&memory);
	check(error==ENXIO&&!memory.writes,"reject an unmapped GMU firmware address");
	length=(unsigned)adreno_test_block(image,0x1004U,first,sizeof(first));
	length+=(unsigned)adreno_test_block(image+length,0x8000U,second,sizeof(second));
	error=adreno_gmu_fw_load(image,length,regions,ARRAY_SIZE(regions),adreno_test_write,&memory);
	check(error==ENXIO&&!memory.writes,"validate every firmware destination before copying the first block");
	length=(unsigned)adreno_test_block(image,0x1004U,first,sizeof(first));
	image[4U]=8U;
	memcpy(image+ADRENO_GMU_FW_HEADER_BYTES+4U,second,4U);
	error=adreno_gmu_fw_load(image,length+4U,regions,ARRAY_SIZE(regions),adreno_test_write,&memory);
	check(error==ENXIO&&!memory.writes,"reject firmware that starts in a region but crosses its end");
	length=(unsigned)adreno_test_block(image,1U,NULL,0U);
	length+=(unsigned)adreno_test_block(image+length,0x1000U,first,sizeof(first));
	error=adreno_gmu_fw_load(image,length,regions,ARRAY_SIZE(regions),adreno_test_write,&memory);
	check(!error&&memory.writes==1U,"skip zero-sized firmware metadata records");
	memory.writes=0;
	length=(unsigned)adreno_test_block(image,0x1001U,first,sizeof(first));
	check(adreno_gmu_fw_load(image,length,regions,ARRAY_SIZE(regions),adreno_test_write,&memory)==EBADMSG&&
		!memory.writes,"reject unaligned GMU firmware data");
	length=(unsigned)adreno_test_block(image,0xfffffffcU,first,sizeof(first));
	image[4U]=8U;
	memcpy(image+ADRENO_GMU_FW_HEADER_BYTES+4U,second,4U);
	check(adreno_gmu_fw_load(image,length+4U,regions,ARRAY_SIZE(regions),adreno_test_write,&memory)==EOVERFLOW&&
		!memory.writes,"reject firmware address wraparound");
	length=(unsigned)adreno_test_block(image,0x1000U,first,sizeof(first));
	memory.error=EREMOTEIO;
	check(adreno_gmu_fw_load(image,length,regions,ARRAY_SIZE(regions),adreno_test_write,&memory)==EREMOTEIO&&
		!memory.writes,"propagate firmware destination write failures");
	memory.error=0;
	check(adreno_hfi_init(&hfi,buffer->bytes,sizeof(buffer->bytes)-1U,0x10000000U,true)==EINVAL,
		"reject HFI storage missing the last queue byte");
	check(adreno_hfi_init(&hfi,buffer->bytes,sizeof(buffer->bytes),0xffffd000U,true)==EINVAL,
		"reject HFI DMA ranges crossing the 32-bit aperture");
	check(adreno_hfi_init(&hfi,buffer->bytes+1U,sizeof(buffer->bytes)-1U,0x10000000U,true)==EINVAL,
		"reject unaligned HFI queue storage");
	error=adreno_hfi_init(&hfi,buffer->bytes,sizeof(buffer->bytes),0x10000000U,true);
	check(!error&&((adreno_hfi_table_header*)buffer->bytes)->num_queues==ADRENO_HFI_QUEUE_COUNT,
		"initialize three bounded HFI queues");
	check(!error&&hfi.queues[1].header->iova==0x10002000U&&hfi.queues[2].header->iova==0x10003000U,
		"place HFI queue buffers at aligned DMA offsets");
	if(!error){
		check(((adreno_hfi_table_header*)buffer->bytes)->size==168U&&
			((adreno_hfi_table_header*)buffer->bytes)->qhdr0_offset==6U&&
			((adreno_hfi_table_header*)buffer->bytes)->qhdr_size==12U,
			"preserve firmware queue table layout and units");
		error=adreno_hfi_queue_write(&hfi.queues[0],42U,input,ARRAY_SIZE(input),&sequence);
		check(!error&&sequence==1U,"encode HFI command and sequence");
		check(hfi.queues[0].header->write_index==4U&&hfi.queues[0].data[3]==0xfafafafaU,
			"align modern HFI messages with firmware padding");
		check(adreno_hfi_queue_read(&hfi.queues[0],output,1U,&length)==EMSGSIZE&&
			hfi.queues[0].header->read_index==0U,"leave an HFI message queued when the reader buffer is too small");
		error=adreno_hfi_queue_read(&hfi.queues[0],output,ARRAY_SIZE(output),&length);
		check(!error&&length==ARRAY_SIZE(input)&&output[0]==((1U<<20)|(3U<<8)|42U)&&
			output[1]==input[1]&&output[2]==input[2],"read a padded HFI queue message");
		hfi.queues[0].header->read_index=1020U;
		hfi.queues[0].header->write_index=1020U;
		error=adreno_hfi_queue_write(&hfi.queues[0],7U,wrapped,ARRAY_SIZE(wrapped),&sequence);
		check(!error&&hfi.queues[0].header->write_index==4U,"wrap an HFI command across the queue boundary");
		error=adreno_hfi_queue_read(&hfi.queues[0],output,ARRAY_SIZE(output),&length);
		check(!error&&length==ARRAY_SIZE(wrapped)&&!memcmp(output+1U,wrapped+1U,sizeof(wrapped)-sizeof(uint32_t))&&
			hfi.queues[0].header->read_index==4U,"read an HFI message across the queue boundary");
		hfi.queues[0].header->read_index=4U;
		hfi.queues[0].header->write_index=0U;
		hfi.queues[0].data[0]=0xfeedbeefU;
		error=adreno_hfi_queue_write(&hfi.queues[0],42U,input,ARRAY_SIZE(input),NULL);
		check(error==ENOSPC&&hfi.queues[0].header->write_index==0U&&hfi.queues[0].data[0]==0xfeedbeefU,
			"reserve padding before writing any part of an HFI message");
		hfi.queues[0].header->read_index=hfi.queues[0].header->size;
		check(adreno_hfi_queue_read(&hfi.queues[0],output,ARRAY_SIZE(output),&length)==EBADMSG,
			"reject corrupt HFI ring indexes");
		hfi.queues[0].header->read_index=0U;
		hfi.queues[0].header->write_index=4U;
		hfi.queues[0].data[0]=0U;
		check(adreno_hfi_queue_read(&hfi.queues[0],output,ARRAY_SIZE(output),&length)==EBADMSG&&
			hfi.queues[0].header->read_index==0U,"reject zero-length HFI messages without consuming data");
		hfi.queues[0].data[0]=(8U<<8)|1U;
		check(adreno_hfi_queue_read(&hfi.queues[0],output,ARRAY_SIZE(output),&length)==EBADMSG,
			"reject an HFI message longer than its published data");
		hfi.queues[0].header->write_index=0U;
		check(adreno_hfi_queue_read(&hfi.queues[0],output,ARRAY_SIZE(output),&length)==EAGAIN&&
			hfi.queues[0].header->rx_request==1U,"rearm firmware notification on an empty HFI queue");
		hfi.queues[0].header->size=2048U;
		check(adreno_hfi_queue_write(&hfi.queues[0],42U,input,ARRAY_SIZE(input),NULL)==EBADMSG,
			"reject firmware changes to the allocated HFI capacity");
	}
	error=adreno_hfi_init(&hfi,buffer->bytes,sizeof(buffer->bytes),0x10000000U,false);
	check(!error&&hfi.queues[1].header->type==((10U<<8)|4U)&&hfi.queues[2].header->type==((10U<<8)|5U),
		"preserve legacy GMU response and debug queue IDs");
	if(!error){
		error=adreno_hfi_queue_write(&hfi.queues[0],5U,input,ARRAY_SIZE(input),NULL);
		check(!error&&hfi.queues[0].header->write_index==3U,"legacy HFI messages do not add modern padding");
	}
	log_info("=== Adreno HFI self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(buffer);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(adreno_hfi,"adreno-hfi","Adreno firmware and HFI protocol",adreno_hfi_selftest,SELFTEST_DEFAULT);
