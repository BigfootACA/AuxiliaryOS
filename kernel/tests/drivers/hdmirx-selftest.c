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

static int hdmirx_selftest(void){
	passed=failed=0;
	test_dma_irq();
	log_info("HDMI RX DMA: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx,"hdmirx-dma","HDMI RX DMA interrupt ordering",hdmirx_selftest,SELFTEST_DEFAULT);
