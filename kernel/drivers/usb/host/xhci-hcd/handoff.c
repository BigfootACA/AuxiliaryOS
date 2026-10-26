/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../xhci.h"
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>

typedef struct xhci_handoff{
	xhci_controller*controller;
	bool closed;
	bool stop_started;
}xhci_handoff;

int xhci_handoff_prepare(xhci_controller*xhci,void**prepared){
	if(!xhci||!prepared)return EINVAL;
	*prepared=NULL;
	if(!xhci->op||!xhci->runtime||!xhci->running||!xhci->hcd.started||!xhci->hcd.bus.registered)return ENODEV;
	if(__atomic_load_n(&xhci->hcd.handoff_closed,__ATOMIC_ACQUIRE))return EBUSY;
	xhci_handoff*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	snapshot->controller=xhci;
	*prepared=snapshot;
	return 0;
}

static int readers_idle(xhci_controller*xhci,uint64_t timeout_ms){
	uint64_t start=timer_read_milliseconds();
	while(__atomic_load_n(&xhci->interrupt_readers,__ATOMIC_SEQ_CST)){
		if(timer_read_milliseconds()-start>=timeout_ms)return ETIMEDOUT;
		task_yield_if_safe();
		cpu_relax();
	}
	return 0;
}

int xhci_handoff_drain(void*prepared,uint64_t timeout_ms){
	xhci_handoff*snapshot=prepared;
	if(!snapshot||!timeout_ms||snapshot->closed||snapshot->stop_started)return EINVAL;
	int error=usb_hcd_handoff_close(&snapshot->controller->hcd);
	if(error)return error;
	snapshot->closed=true;
	/* Kexec retires ordinary tasks before drain. Outstanding URBs may still
	 * own buffers while waiting for events; neither this gate nor stop frees
	 * them. IRQ callbacks only acknowledge status after publication closes. */
	return readers_idle(snapshot->controller,timeout_ms);
}

void xhci_handoff_rollback(void*prepared){
	xhci_handoff*snapshot=prepared;
	if(!snapshot||!snapshot->closed||snapshot->stop_started)return;
	usb_hcd_handoff_resume(&snapshot->controller->hcd);
	snapshot->closed=false;
}

void xhci_handoff_release(void*prepared){
	free(prepared);
}

int xhci_handoff_stop(void*prepared,uint64_t timeout_ms){
	xhci_handoff*snapshot=prepared;
	if(!snapshot||!snapshot->closed||snapshot->stop_started||!timeout_ms)return EINVAL;
	xhci_controller*xhci=snapshot->controller;
	snapshot->stop_started=true;
	uint32_t command=mmio_read32(xhci->op);
	if(command==UINT32_MAX)return ENODEV;
	mmio_write32(xhci->op,command&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE));
	mmio_write32(xhci->runtime+0x20,XHCI_IMAN_PENDING);
	uint64_t start=timer_read_milliseconds();
	for(;;){
		uint32_t status=mmio_read32(xhci->op+4);
		if(status==UINT32_MAX)return ENODEV;
		if(status&XHCI_STS_HALTED)break;
		if(timer_read_milliseconds()-start>=timeout_ms)return ETIMEDOUT;
		task_yield_if_safe();
		cpu_relax();
	}
	int error=readers_idle(xhci,timeout_ms);
	if(error)return error;
	mmio_write32(xhci->op+4,XHCI_STS_IRQ_MASK);
	/* Halted is not reset: DCBAAP, the rings and the ports still describe this
	 * host. HCRST returns the controller to the state xHCI defines for an OS. */
	mmio_write32(xhci->op,mmio_read32(xhci->op)|XHCI_CMD_RESET);
	start=timer_read_milliseconds();
	for(;;){
		uint32_t control=mmio_read32(xhci->op),status=mmio_read32(xhci->op+4);
		if(control==UINT32_MAX||status==UINT32_MAX)return ENODEV;
		if(!(control&XHCI_CMD_RESET)&&!(status&XHCI_STS_CNR))break;
		if(timer_read_milliseconds()-start>=timeout_ms)return ETIMEDOUT;
		task_yield_if_safe();
		cpu_relax();
	}
	xhci->running=false;
	xhci->dma_quiesced=true;
	/* DCBAA, command/event rings, scratchpads and endpoint contexts stay
	 * allocated until the irreversible OS transition. PCI subsequently clears
	 * bus mastering, confirms transactions completed and retires DMA mappings. */
	return 0;
}
