// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dma-map-trace-test"
#include <kernel/core/cmdline.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/mm/memory.h>
#include <kernel/soc/dma.h>
#include <kernel/tests/selftest.h>
#include <errno.h>
#include <string.h>

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static int dma_map_trace_selftest(void){
	device first={.id="trace-map-a"},second={.id="trace-map-b"};
	char option[8],line[768];
	bool enabled=cmdline_get_value(option,sizeof(option),"dma_map_trace")&&
		!strcmp(option,"1");
	unsigned successes=0,peers=0,errors=0;
	uint64_t cursor=log_stored_bytes();
	void*cpu=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);

	passed=failed=0;
	if(!cpu)return ENOMEM;
	for(unsigned i=0;i<11;i++){
		device*dev=i<10?&first:&second;
		dma_addr_t address=dma_map_single(dev,cpu,32,DMA_TO_DEVICE);

		check(address==mm_virt_to_phys((uintn_t)cpu),
			"tracing preserves direct streaming addresses");
		if(address!=UINT64_MAX)dma_unmap_single(dev,address,32,DMA_TO_DEVICE);
	}
	check(dma_map_single(&first,cpu,0,DMA_TO_DEVICE)==UINT64_MAX&&errno==EINVAL,
		"zero-size failures retain their errno");
	check(dma_map_single(&first,NULL,32,DMA_TO_DEVICE)==UINT64_MAX&&errno==EINVAL,
		"null-buffer failures retain their errno");
	first.dma_mask=0xff;
	check(dma_map_single(&first,cpu,32,DMA_TO_DEVICE)==UINT64_MAX&&errno==EOVERFLOW,
		"DMA mask failures retain their errno after the success limit");
	check(first.dma_map_traces==(enabled?8U:0U)&&second.dma_map_traces==(enabled?1U:0U),
		"success limits are per device and unused while tracing is disabled");
	for(;;){
		size_t length;

		if(log_read(&cursor,line,sizeof(line),&length))break;
		line[MIN(length,sizeof(line)-1)]=0;
		if(strstr(line,"stream map dev=trace-map-a")){
			if(strstr(line," errno=0"))successes++;
			else errors++;
			check(strstr(line," PA=")&&strstr(line," IOVA=")&&
				strstr(line," size=")&&strstr(line," aperture=")&&
				strstr(line," mask="),"mapping records include address and window evidence");
		}
		if(strstr(line,"stream map dev=trace-map-b"))peers++;
	}
	check(successes==(enabled?8U:0U)&&peers==(enabled?1U:0U)&&errors==(enabled?3U:0U),
		"the log limits successes, keeps late failures and stays silent without the flag");
	mm_mem_free(cpu);
	log_debug("DMA map trace self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dma_map_trace,"dma-map-trace","Streaming DMA diagnostic limits",
	dma_map_trace_selftest,SELFTEST_DEFAULT);
