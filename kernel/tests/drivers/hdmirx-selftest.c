// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../drivers/media/snps-hdmirx/snps-hdmirx.h"
#include <kernel/tests/selftest.h>
#include <kernel/task/signal.h>

struct hdmirx_test_fixture{
	snps_hdmirx rx;
	hdmirx_file opened;
	file fo;
	uint8_t*regs;
};

static unsigned passed,failed;

struct hdmirx_lock_holder{
	mutex*lock;
	completion entered;
	int result;
};

static int hdmirx_hold_control(void*argument){
	struct hdmirx_lock_holder*holder=argument;
	holder->result=mutex_lock(holder->lock);
	complete(&holder->entered);
	if(!holder->result){
		task_msleep(20);
		mutex_unlock(holder->lock);
	}
	return 0;
}

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static bool fixture_init(struct hdmirx_test_fixture*f){
	if(!f)return false;
	memzero(f,sizeof(*f));
	f->regs=zalloc(0x6000U);
	if(!f->regs)return false;
	f->rx.regs=f->regs;
	f->rx.regs_size=0x6000U;
	spinlock_init(&f->rx.reg_lock);
	spinlock_init(&f->rx.dma_lock);
	spinlock_init(&f->rx.state_lock);
	f->rx.event_wait=(wait_queue)wait_queue_initiator("hdmirx-test-events");
	f->opened.rx=&f->rx;
	f->fo.private=&f->opened;
	mutex_init(&f->rx.control_lock,"hdmirx-test-control");
	return true;
}

static void fixture_free(struct hdmirx_test_fixture*f){
	free(f->regs);
	f->regs=NULL;
}

static void test_dma_irq(void){
	struct hdmirx_test_fixture f;
	if(!fixture_init(&f)){
		check(false,"allocate DMA IRQ fixture");
		return;
	}
	f.rx.streaming=true;
	f.rx.interlaced=true;
	f.rx.line_flag_count=8;
	f.rx.active_buffer=0;
	f.rx.pending_buffer=1;
	f.rx.pending_valid=true;
	mmio_write32(f.regs+DMA_STATUS1,LINE_FLAG_INT_EN|HDMIRX_DMA_IDLE_INT);
	check(hdmirx_dma_irq(0,&f.rx),"handle merged DMA status bits");
	check(f.rx.line_flag_count==9&&f.rx.sequence==1&&f.rx.completed_buffer==0&&
		f.rx.active_buffer==1&&!f.rx.pending_valid,
		"consume an old interlaced IDLE before the new line flag");
	f.rx.line_flag_count=8;
	f.rx.sequence=4;
	f.rx.pending_valid=true;
	mmio_write32(f.regs+DMA_STATUS1,LINE_FLAG_INT_EN);
	(void)hdmirx_dma_irq(0,&f.rx);
	check(f.rx.line_flag_count==9&&f.rx.sequence==4&&f.rx.pending_valid,
		"a line flag without IDLE does not complete a frame");
	fixture_free(&f);
}

static void test_permissions(void){
	struct hdmirx_test_fixture f;
	hdmirx_file other;
	if(!fixture_init(&f)){
		check(false,"allocate ioctl fixture");
		return;
	}
	f.fo.flags=FILE_READ;
	check(hdmirx_ioctl(&f.fo,HDMIRX_IOC_STREAM_OFF,0,NULL,NULL)==EACCES,
		"a read-only description cannot stop capture");
	f.fo.flags=FILE_WRITE;
	other=(hdmirx_file){.rx=&f.rx};
	f.rx.streaming=true;
	f.rx.stream_owner=&other;
	check(hdmirx_ioctl(&f.fo,HDMIRX_IOC_STREAM_OFF,0,NULL,NULL)==EPERM&&
		f.rx.streaming,
		"a non-owner cannot stop shared capture");
	f.rx.stream_owner=&f.opened;
	check(hdmirx_ioctl(&f.fo,HDMIRX_IOC_STREAM_OFF,0,NULL,NULL)==0&&!f.rx.streaming,
		"the stream owner can stop capture");
	fixture_free(&f);
}

static void test_dma_error_owner(void){
	struct hdmirx_test_fixture f;
	if(!fixture_init(&f)){
		check(false,"allocate DMA error fixture");
		return;
	}
	f.rx.streaming=true;
	f.rx.stream_owner=&f.opened;
	mmio_write32(f.regs+DMA_STATUS1,HDMIRX_LOCK_DISABLE_INT);
	check(hdmirx_dma_irq(0,&f.rx)&&!f.rx.streaming&&!f.rx.stream_owner,
		"a DMA error stops streaming and clears its owner");
	fixture_free(&f);
}

static void test_close_owner(void){
	struct hdmirx_test_fixture f;
	file owner_fo={0};
	struct hdmirx_lock_holder holder;
	task*worker=NULL;
	signal_state*saved,*signals=NULL;
	int r,join=EIO;
	if(!fixture_init(&f)){
		check(false,"allocate close fixture");
		return;
	}
	f.rx.ready=true;
	r=hdmirx_open(&owner_fo,&f.rx);
	if(r){
		check(false,"open an owner for close cleanup");
		fixture_free(&f);
		return;
	}
	f.rx.streaming=true;
	f.rx.stream_owner=owner_fo.private;
	holder=(struct hdmirx_lock_holder){.lock=&f.rx.control_lock};
	completion_init(&holder.entered,"hdmirx-close-lock");
	worker=task_create_kernel_ex("hdmirx-close-holder",hdmirx_hold_control,
		&holder,TASK_PRIORITY_DEFAULT,false);
	if(worker&&!task_start(worker)&&!selftest_wait_completion(&holder.entered)&&
		!holder.result){
		saved=task_current()->signals;
		signals=signal_state_new();
		if(signals){
			signals->pending=sigmask(SIGUSR1);
			task_current()->signals=signals;
			r=hdmirx_close(&owner_fo);
			task_current()->signals=saved;
			signal_state_free(signals);
			signals=NULL;
			join=task_join(worker,NULL);
			worker=NULL;
			check(!r&&!join&&!owner_fo.private&&!f.rx.streaming&&
				!f.rx.stream_owner&&!f.rx.users,
				"close waits out interruption and clears the stream owner");
		}
	}
	if(signals){
		task_current()->signals=saved;
		signal_state_free(signals);
	}
	if(worker)task_join(worker,NULL);
	if(owner_fo.private)hdmirx_close(&owner_fo);
	fixture_free(&f);
}

static void test_poll(void){
	struct hdmirx_test_fixture f;
	uint32_t mask;
	if(!fixture_init(&f)){
		check(false,"allocate poll fixture");
		return;
	}
	f.rx.ready=true;
	mask=hdmirx_poll(&f.fo,NULL);
	check(!(mask&(POLLIN|POLLRDNORM|POLLPRI)),
		"an idle receiver is not readable");
	f.rx.sequence=1;
	mask=hdmirx_poll(&f.fo,NULL);
	check((mask&(POLLIN|POLLRDNORM))==(POLLIN|POLLRDNORM)&&
		!(mask&POLLPRI),"a new frame is normal readable data");
	f.opened.last_sequence=f.rx.sequence;
	f.rx.cec_used=1;
	mask=hdmirx_poll(&f.fo,NULL);
	check((mask&POLLPRI)&&!(mask&(POLLIN|POLLRDNORM)),
		"CEC backlog is priority data");
	fixture_free(&f);
}

static int hdmirx_selftest(void){
	passed=failed=0;
	test_permissions();
	test_dma_error_owner();
	test_close_owner();
	log_info("HDMI RX permissions: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx,"hdmirx-permissions","HDMI RX control permissions",hdmirx_selftest,SELFTEST_DEFAULT);

static int hdmirx_dma_selftest(void){
	passed=failed=0;
	test_dma_irq();
	log_info("HDMI RX DMA: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx_dma,"hdmirx-dma","HDMI RX DMA interrupt ordering",hdmirx_dma_selftest,SELFTEST_DEFAULT);

static int hdmirx_poll_selftest(void){
	passed=failed=0;
	test_poll();
	log_info("HDMI RX poll: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx_poll,"hdmirx-poll","HDMI RX poll readiness",hdmirx_poll_selftest,SELFTEST_DEFAULT);
