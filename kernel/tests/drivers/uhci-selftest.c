/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "uhci-selftest"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/usb.h>
#include"../../drivers/usb/host/uhci-hcd/uhci-hcd.h"

static int uhci_selftest(void){
	uint8_t block[128];
	uhci_transfer transfer={.block=block,.block_size=sizeof(block)};
	void*setup=uhci_setup_packet_cpu(&transfer);
	bool valid=setup==block+sizeof(block)-sizeof(usb_ctrlrequest)&&
		(uint8_t*)setup+sizeof(usb_ctrlrequest)<=block+sizeof(block)&&
		uhci_setup_packet_dma(&transfer)==transfer.dma+
			(dma_addr_t)(sizeof(block)-sizeof(usb_ctrlrequest));
	if(!valid)log_error("FAIL: UHCI setup packet stays inside the DMA allocation");
	else log_info("UHCI setup packet offset self test passed");
	return valid?0:EIO;
}

REGISTER_DRIVER_SELFTEST(uhci,"uhci","UHCI control setup buffer bounds",uhci_selftest,SELFTEST_DEFAULT);
