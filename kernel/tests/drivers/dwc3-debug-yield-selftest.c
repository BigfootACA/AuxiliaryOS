/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dwc3-debug-yield-test"
#include"../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"
#include<kernel/tests/selftest.h>

/*
 * The register windows a boot debugger drives once DWC3 is yielded: the core
 * block, plus the Qualcomm glue's QSCRATCH in its own window only when no
 * page of it overlaps or touches the core's.
 */
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

/* The windows a Qualcomm DWC3 with these registers hands a boot debugger; 0 without memory. */
size_t dwc3_debug_test_windows(uint64_t core,uint64_t core_size,uint64_t scratch,uint64_t scratch_size,
	device_debug_mmio*windows,size_t max){
	dwc3_host*host=zalloc(sizeof(*host));
	size_t n;
	if(!host)return 0;
	host->base=(uint8_t*)(uintn_t)core;
	host->length=core_size;
	host->qcom=true;
	host->qcom_binding.qscratch.base=(uint8_t*)(uintn_t)scratch;
	host->qcom_binding.qscratch.length=scratch_size;
	n=dwc3_host_debug_windows(host,windows,max);
	free(host);
	return n;
}

static int dwc3_debug_yield_selftest(void){
	device_debug_mmio w[DEVICE_DEBUG_MMIO_MAX];
	dwc3_host*host=zalloc(sizeof(*host));
	size_t n;
	if(!host)return ENOMEM;
	passed=failed=0;
	check(!dwc3_host_debug_windows(host,w,DEVICE_DEBUG_MMIO_MAX),"a host without registers has no windows");
	host->base=(uint8_t*)(uintn_t)UINT64_C(0xa600000);
	host->length=0xd93c;
	n=dwc3_host_debug_windows(host,w,DEVICE_DEBUG_MMIO_MAX);
	check(n==1&&w[0].base==UINT64_C(0xa600000)&&w[0].size==0xd93c,"a plain DWC3 hands over its core block");
	host->qcom=true;
	host->qcom_binding.qscratch.base=(uint8_t*)(uintn_t)UINT64_C(0xa6f8800);
	host->qcom_binding.qscratch.length=0x400;
	n=dwc3_host_debug_windows(host,w,DEVICE_DEBUG_MMIO_MAX);
	check(n==2&&w[1].base==UINT64_C(0xa6f8800)&&w[1].size==0x400,"a QSCRATCH outside the core is a second window");
	check(dwc3_host_debug_windows(host,w,1)==1&&w[0].base==UINT64_C(0xa600000),"the caller's room bounds the windows");
	check(!dwc3_host_debug_windows(host,w,0),"no room, no windows");
	host->qcom_binding.qscratch.base=(uint8_t*)(uintn_t)UINT64_C(0xa60c000);
	host->qcom_binding.qscratch.length=0x400;
	n=dwc3_host_debug_windows(host,w,DEVICE_DEBUG_MMIO_MAX);
	check(n==1&&w[0].base==UINT64_C(0xa600000)&&w[0].size==0xd93c,"a QSCRATCH inside the core block adds nothing");
	host->qcom_binding.qscratch.base=(uint8_t*)(uintn_t)UINT64_C(0xa60d800);
	host->qcom_binding.qscratch.length=0x400;
	n=dwc3_host_debug_windows(host,w,DEVICE_DEBUG_MMIO_MAX);
	check(n==1&&w[0].base==UINT64_C(0xa600000)&&w[0].size==0xdc00,"one running past the core block widens the core window");
	host->qcom_binding.qscratch.base=(uint8_t*)(uintn_t)UINT64_C(0xa60dc00);
	host->qcom_binding.qscratch.length=0x200;
	n=dwc3_host_debug_windows(host,w,DEVICE_DEBUG_MMIO_MAX);
	check(n==1&&w[0].base==UINT64_C(0xa600000)&&w[0].size==0xde00,"one sharing only the core's last page joins its window");
	free(host);
	log_info("dwc3 debug windows: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dwc3_debug_windows,"dwc3-debug-windows","DWC3 register windows for a boot debugger",
	dwc3_debug_yield_selftest,SELFTEST_DEFAULT);
