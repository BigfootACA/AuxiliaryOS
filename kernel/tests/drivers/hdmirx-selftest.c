// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../drivers/media/snps-hdmirx/snps-hdmirx.h"
#include <kernel/tests/selftest.h>

struct hdmirx_test_fixture{
	snps_hdmirx rx;
	hdmirx_file opened;
	file fo;
	uint8_t*regs;
};

static unsigned passed,failed;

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
	log_info("HDMI RX permissions: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx,"hdmirx-permissions","HDMI RX control permissions",hdmirx_selftest,SELFTEST_DEFAULT);

static int hdmirx_poll_selftest(void){
	passed=failed=0;
	test_poll();
	log_info("HDMI RX poll: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx_poll,"hdmirx-poll","HDMI RX poll readiness",hdmirx_poll_selftest,SELFTEST_DEFAULT);
