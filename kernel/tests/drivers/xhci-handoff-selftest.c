/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "xhci-handoff-test"
#include"../../drivers/usb/host/xhci.h"
#include"../../drivers/usb/core/usb-internal.h"
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int submit(usb_hcd*hcd,usb_urb*urb){
	(void)hcd;
	(void)urb;
	return 0;
}

static int scan(usb_hcd*hcd){
	(void)hcd;
	return 0;
}

static const usb_hcd_ops fixture_ops={.submit_urb=submit,.scan_ports=scan};

static void poller_freeze(usb_hcd*hcd){
	sched_handoff*handoff=sched_handoff_prepare();
	if(!check(handoff&&hcd->poll_task,"prepare a transaction with the actual USB core polling worker"))goto done;
	bool sleeping=false;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit: if(!sleeping)task_msleep(1);",__FILE__,__LINE__);
		do{
			sched_lock_acquire();
			sleeping=hcd->poll_task->handoff_waitable&&hcd->poll_task->state==TASK_SLEEP;
			sched_lock_release();
			if(!sleeping)task_msleep(1);
		}while(((!sleeping) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(!check(sleeping,"idle USB polling registers a real handoff-safe wait"))goto done;
	int error=sched_handoff_begin(handoff,selftest_wait_budget());
	if(!error)error=sched_handoff_freeze(handoff,selftest_wait_budget());
	if(check(!error,"machine freeze reaches the USB polling worker without waiting for its timeout")){
		sched_lock_acquire();
		bool frozen=hcd->poll_task->handoff_frozen&&!hcd->poll_task->oncpu;
		sched_lock_release();
		check(frozen,"the actual HCD poller has acknowledged a lock-free frozen boundary");
	}
done:
	if(handoff){
		check(!sched_handoff_cancel(handoff),"cancel USB worker freeze without stopping the controller");
		check(!sched_handoff_destroy(handoff),"release the USB worker freeze transaction");
	}
	check(!usb_rescan_hcd(hcd),"ordinary USB port scanning remains available after freeze rollback");
}

static void gate_tests(xhci_controller*xhci,usb_device*udev){
	void*prepared=NULL,*other=NULL;
	usb_hcd*held=NULL;
	check(!usb_hcd_acquire_device(udev,&held)&&held==&xhci->hcd,"a live HCD accepts and retains a device operation");
	if(held)usb_hcd_release_device(held,udev);
	if(!check(!xhci_handoff_prepare(xhci,&prepared),"prepare a handoff without changing running hardware"))return;
	check(!xhci->hcd.handoff_closed&&xhci->running,"prepare leaves normal publication enabled");
	check(xhci_handoff_drain(prepared,0)==EINVAL&&!xhci->hcd.handoff_closed,"invalid drain deadline changes no lifecycle state");
	xhci->interrupt_readers=1;
	check(xhci_handoff_drain(prepared,1)==ETIMEDOUT&&xhci->hcd.handoff_closed,"an unfinished IRQ reader prevents a successful drain");
	check(usb_hcd_acquire_device(udev,&held)==EBUSY&&!held,"closed publication refuses new device operations");
	check(usb_hcd_begin_enumeration(&xhci->hcd)==EBUSY,"closed publication also refuses enumeration");
	check(xhci_handoff_prepare(xhci,&other)==EBUSY&&!other,"another transaction cannot prepare a closed controller");
	xhci->interrupt_readers=0;
	xhci_handoff_rollback(prepared);
	check(!xhci->hcd.handoff_closed&&xhci->running,"timeout rollback reopens the same live HCD without resetting it");
	if(check(!usb_hcd_begin_enumeration(&xhci->hcd),"enumeration resumes after cancellation"))
		usb_hcd_end_enumeration(&xhci->hcd);
	xhci_handoff_release(prepared);
}

static struct{
	completion done;
	bool observed;
}reset_fixture;

static int reset_worker(void*arg){
	xhci_controller*xhci=arg;
	selftest_wait_loop_state("xHCI reset command is asserted","command=%#x",mmio_read32(xhci->op)){
		uint32_t command=mmio_read32(xhci->op);
		if(command&XHCI_CMD_RESET){
			reset_fixture.observed=true;
			mmio_write32(xhci->op,command&~XHCI_CMD_RESET);
			mmio_write32(xhci->op+4,XHCI_STS_HALTED);
			complete(&reset_fixture.done);
			return 0;
		}
		task_msleep(1);
	}
}

static bool stop_tests(xhci_controller*xhci,mm_pinned_region*memory,bool halted){
	void*prepared=NULL;
	task*worker=NULL;
	uint64_t*data=mm_pinned_data(memory);
	const uint64_t marker=UINT64_C(0x123456789abcdef0);
	data[0]=marker;
	xhci->command_ring.trbs=(void*)data;
	xhci->command_ring.dma=mm_pinned_phys(memory);
	xhci->dcbaa=data+16;
	xhci->running=true;
	xhci->dma_quiesced=false;
	mmio_write32(xhci->op,XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE);
	mmio_write32(xhci->op+4,halted?XHCI_STS_HALTED:0);
	mmio_write32(xhci->runtime+0x20,XHCI_IMAN_ENABLE);
	if(!check(!xhci_handoff_prepare(xhci,&prepared)&&!xhci_handoff_drain(prepared,1),"prepare and drain an idle simulated controller")){
		xhci_handoff_rollback(prepared);
		xhci_handoff_release(prepared);
		return true;
	}
	if(halted){
		reset_fixture.observed=false;
		completion_init(&reset_fixture.done,"xhci-reset-fixture");
		worker=task_create_kernel_ex(
			"xhci-reset-fixture",reset_worker,xhci,TASK_PRIORITY_DEFAULT,false
		);
		if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
		check(worker!=NULL,"start a bounded controller reset emulator");
	}
	int error=xhci_handoff_stop(prepared,halted?100:1);
	if(worker){
		if(!check(
			!selftest_wait_completion(&reset_fixture.done),
			"the reset emulator finishes"
		)){
			xhci_handoff_release(prepared);
			return false;
		}
		int code=0;
		check(
			!task_join(worker,&code)&&!code&&reset_fixture.observed,
			"the controller acknowledges HCRST before DMA retirement"
		);
	}
	if(halted){
		check(!error&&!xhci->running&&xhci->dma_quiesced,"confirmed Halted status completes hardware retirement");
		check(!(mmio_read32(xhci->op)&(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE)),"stop clears both running and interrupt-enable command bits");
		check(!(mmio_read32(xhci->runtime+0x20)&XHCI_IMAN_ENABLE),"stop also disables the interrupter");
	}else check(error==ETIMEDOUT&&!xhci->dma_quiesced,"a controller that never halts is never reported DMA-safe");
	check(
		data[0]==marker&&xhci->command_ring.trbs==(void*)data&&xhci->dcbaa==data+16&&
		mm_pinned_phys(memory)==xhci->command_ring.dma,
		"successful or failed stop preserves the exact live DMA storage and its contents"
	);
	xhci_handoff_rollback(prepared);
	check(xhci->hcd.handoff_closed,"irreversible stop never reopens publication through rollback");
	xhci_handoff_release(prepared);
	/* This is private RAM standing in for registers; no real controller or
	 * DMA engine is resumed. Restore only the fixture gate for its next case. */
	usb_hcd_handoff_resume(&xhci->hcd);
	return true;
}

static int selftest(void){
	passed=failed=0;
	xhci_controller*xhci=zalloc(sizeof(*xhci));
	mm_pinned_region*memory=mm_pinned_alloc(0);
	uint8_t*registers=zalloc(256);
	usb_device*udev=NULL;
	bool registered=false;
	if(!check(xhci&&memory&&registers,"allocate independent controller, register and DMA fixtures"))goto done;
	xhci->op=registers;
	xhci->runtime=registers+128;
	xhci->hcd.ops=&fixture_ops;
	strlcpy(xhci->hcd.bus.name,"xhci-handoff-fixture",sizeof(xhci->hcd.bus.name));
	if(!check(!usb_register_hcd(&xhci->hcd),"register a real USB lifecycle fixture without hardware"))goto done;
	registered=true;
	xhci->running=true;
	udev=usb_alloc_device(&xhci->hcd.bus,NULL,1,USB_SPEED_FULL);
	if(!check(udev!=NULL,"allocate a device associated with the fixture bus"))goto done;
	udev->enumerating=true;
	gate_tests(xhci,udev);
	poller_freeze(&xhci->hcd);
	if(!stop_tests(xhci,memory,true))goto report;
	stop_tests(xhci,memory,false);
done:
	if(udev)usb_free_device(udev);
	if(registered)check(!usb_unregister_hcd(&xhci->hcd),"remove the fixture without changing real host controllers");
	mm_pinned_unref(memory);
	free(registers);
	free(xhci);
report:
	log_info("xHCI handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xhci_handoff,"xhci-handoff","USB publication, bounded halt and retained DMA storage",selftest,SELFTEST_DEFAULT);
