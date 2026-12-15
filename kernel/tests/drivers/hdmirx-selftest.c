// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../drivers/media/snps-hdmirx/snps-hdmirx.h"
#include <kernel/tests/selftest.h>
#include <kernel/soc/cpu.h>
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

struct hdmirx_state_lock_test{
	snps_hdmirx*rx;
	bool irq_masked;
};

struct hdmirx_irq_test{
	struct hdmirx_test_fixture*fixture;
	bool in_irq;
	bool handled;
};

struct hdmirx_capture_race{
	snps_hdmirx*rx;
	completion first_allocated;
	completion allow_first;
	completion release_done;
	void*first;
	int first_result;
};

struct hdmirx_capture_worker{
	struct hdmirx_capture_race*race;
};

struct hdmirx_capture_release_worker{
	struct hdmirx_capture_race*race;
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

static void hdmirx_state_lock_probe(snps_hdmirx*rx,void*data){
	struct hdmirx_state_lock_test*test=data;
	if(test&&test->rx==rx)test->irq_masked=!irq_enabled();
}

static bool hdmirx_test_dma_irq(unsigned irq,void*argument){
	struct hdmirx_irq_test*test=argument;
	cpu*current=cpu_get_current();
	(void)irq;
	test->in_irq=current&&current->irq_frame&&!irq_enabled();
	test->handled=hdmirx_dma_irq(0,&test->fixture->rx);
	return test->handled;
}

static bool hdmirx_call_dma_irq(
	struct hdmirx_test_fixture*f,struct hdmirx_irq_test*test
){
	static irq_chip chip={.name="hdmirx-irq-test"};
	irq_domain*domain=NULL;
	cpu_context frame={0};
	cpu*current=cpu_get_current();
	cpu_context*outer=current->irq_frame;
	uintn_t flags;
	unsigned irq;
	bool dispatched=false,registered=false;
	test->fixture=f;
	domain=irq_domain_create("hdmirx-irq-test",NULL,-1,1,&chip,NULL,NULL,NULL,0);
	if(!domain||irq_domain_create_mapping(domain,0,IRQ_TYPE_LEVEL_HIGH,&irq))goto out;
	if(irq_register(irq,hdmirx_test_dma_irq,test,"hdmirx-irq-test"))goto dispose;
	registered=true;
	irq_enable(irq);
	flags=irq_save();
	current->irq_frame=&frame;
	dispatched=irq_dispatch_domain(domain,0,0);
	current->irq_frame=outer;
	irq_restore(flags);
	irq_disable(irq);
dispose:
	if(registered)(void)irq_unregister_handler(irq,hdmirx_test_dma_irq,test);
	(void)irq_domain_dispose_mapping(irq);
out:
	if(domain)(void)irq_domain_remove(domain);
	return dispatched&&test->handled&&test->in_irq;
}

static void hdmirx_capture_pause(
	snps_hdmirx*rx,void*capture,dma_addr_t dma,void*data
){
	struct hdmirx_capture_race*race=data;
	(void)rx;
	(void)dma;
	race->first=capture;
	complete(&race->first_allocated);
	while(wait_for_completion(&race->allow_first)==EINTR){}
}

static int hdmirx_capture_alloc_worker(void*argument){
	struct hdmirx_capture_worker*worker=argument;
	int r=hdmirx_alloc_capture(worker->race->rx);
	worker->race->first_result=r;
	return r;
}

static int hdmirx_capture_release_worker(void*argument){
	struct hdmirx_capture_release_worker*worker=argument;
	hdmirx_release_capture(worker->race->rx);
	complete(&worker->race->release_done);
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
	f.rx.interlaced=false;
	f.rx.line_flag_count=7;
	f.rx.sequence=0;
	f.rx.active_buffer=0;
	f.rx.pending_buffer=1;
	f.rx.pending_valid=true;
	mmio_write32(f.regs+DMA_STATUS1,LINE_FLAG_INT_EN|HDMIRX_DMA_IDLE_INT);
	(void)hdmirx_dma_irq(0,&f.rx);
	check(f.rx.sequence==1&&f.rx.completed_buffer==0&&f.rx.active_buffer==1&&
		f.rx.pending_valid&&f.rx.pending_buffer==0,
		"leave the next progressive buffer pending after a merged interrupt");
	f.rx.line_flag_count=8;
	f.rx.sequence=4;
	f.rx.pending_valid=true;
	mmio_write32(f.regs+DMA_STATUS1,LINE_FLAG_INT_EN);
	(void)hdmirx_dma_irq(0,&f.rx);
	check(f.rx.line_flag_count==9&&f.rx.sequence==4&&f.rx.pending_valid,
		"a line flag without IDLE does not complete a frame");
	fixture_free(&f);
}

static void test_state_lock_irqsave(void){
	struct hdmirx_test_fixture*f=zalloc(sizeof(*f));
	struct hdmirx_state_lock_test probe;
	struct hdmirx_irq_test irq_test={0};
	file opened={0};
	bool opened_ok;
	check(HDMIRX_STATE_LOCK_IRQSAFE==1U,
		"HDMI RX state-lock users follow the IRQ-safe contract");
	if(!f||!fixture_init(f)){
		check(false,"allocate state-lock fixture");
		free(f);
		return;
	}
	f->rx.ready=true;
	mmio_write32(f->regs+DMA_STATUS1,LINE_FLAG_INT_EN);
	probe=(struct hdmirx_state_lock_test){.rx=&f->rx};
	hdmirx_state_lock_test_set_hook(hdmirx_state_lock_probe,&probe);
	opened_ok=!hdmirx_open(&opened,&f->rx);
	hdmirx_state_lock_test_set_hook(NULL,NULL);
	check(opened_ok,"open through the production state-lock caller");
	check(probe.irq_masked,
		"the production state lock masks local IRQs before an IRQ can run");
	check(hdmirx_call_dma_irq(f,&irq_test),
		"run the HDMI RX DMA production caller from IRQ context");
	if(opened.private)hdmirx_close(&opened);
	fixture_free(f);
	free(f);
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

static void test_capture_publication(void){
	struct hdmirx_test_fixture f;
	struct hdmirx_capture_race race;
	struct hdmirx_capture_worker first_worker;
	struct hdmirx_capture_release_worker release_worker;
	task*first=NULL,*release=NULL;
	uintptr_t address=0;
	bool first_started=false,release_started=false;
	int first_join=EIO,release_join=EIO;
	if(!fixture_init(&f)){
		check(false,"allocate capture publication fixture");
		return;
	}
	f.rx.ready=true;
	race=(struct hdmirx_capture_race){.rx=&f.rx,.first_result=EIO};
	completion_init(&race.first_allocated,"hdmirx-capture-first");
	completion_init(&race.allow_first,"hdmirx-capture-release");
	completion_init(&race.release_done,"hdmirx-capture-release-done");
	first_worker=(struct hdmirx_capture_worker){.race=&race};
	release_worker=(struct hdmirx_capture_release_worker){.race=&race};
	hdmirx_capture_test_set_size(PAGE_SIZE);
	hdmirx_capture_test_set_hook(hdmirx_capture_pause,&race);
	first=task_create_kernel_ex("hdmirx-capture-first",hdmirx_capture_alloc_worker,
		&first_worker,TASK_PRIORITY_DEFAULT,false);
	if(first&&!task_start(first)){
		first_started=true;
		if(!selftest_wait_completion(&race.first_allocated)){
			release=task_create_kernel_ex("hdmirx-capture-release",
				hdmirx_capture_release_worker,&release_worker,
				TASK_PRIORITY_DEFAULT,false);
			if(release&&!task_start(release)){
				release_started=true;
				if(selftest_wait_completion(&race.release_done))
					release_started=false;
			}
		}
	}
	complete(&race.allow_first);
	if(first_started)first_join=task_join(first,NULL);
	else if(first)task_free(first);
	if(release_started)release_join=task_join(release,NULL);
	else if(release)task_free(release);
	hdmirx_capture_test_set_hook(NULL,NULL);
	hdmirx_capture_test_set_size(0);
	check(!first_join&&!release_join&&race.first&&f.rx.capture==race.first&&
		race.first_result==0,
		"production allocation survives a concurrent release race");
	check(!hdmirx_map(&f.fo,&address,0,PAGE_SIZE,FILE_READ)&&
		address==(uintptr_t)race.first,
		"mmap observes the atomically published production allocation");
	hdmirx_release_capture(&f.rx);
	check(!f.rx.capture&&!f.rx.capture_size,
		"clear capture publication before releasing its allocation");
	fixture_free(&f);
}

static void test_close_owner(void){
	struct hdmirx_test_fixture*f=zalloc(sizeof(*f));
	file owner_fo={0};
	struct hdmirx_lock_holder holder;
	task*worker=NULL;
	signal_state*saved,*signals=NULL;
	int r,join=EIO;
	if(!f||!fixture_init(f)){
		check(false,"allocate close fixture");
		free(f);
		return;
	}
	f->rx.ready=true;
	r=hdmirx_open(&owner_fo,&f->rx);
	if(r){
		check(false,"open an owner for close cleanup");
		fixture_free(f);
		free(f);
		return;
	}
	f->rx.streaming=true;
	f->rx.stream_owner=owner_fo.private;
	holder=(struct hdmirx_lock_holder){.lock=&f->rx.control_lock};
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
			check(!r&&!join&&!owner_fo.private&&!f->rx.streaming&&
				!f->rx.stream_owner&&!f->rx.users,
				"close waits out interruption and clears the stream owner");
		}
	}
	if(signals){
		task_current()->signals=saved;
		signal_state_free(signals);
	}
	if(worker)task_join(worker,NULL);
	if(owner_fo.private)hdmirx_close(&owner_fo);
	fixture_free(f);
	free(f);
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
	f.rx.completed_valid=true;
	f.rx.sequence=1;
	mask=hdmirx_poll(&f.fo,NULL);
	check((mask&(POLLIN|POLLRDNORM))==(POLLIN|POLLRDNORM)&&
		!(mask&POLLPRI),"a new frame is normal readable data");
	f.opened.last_sequence=f.rx.sequence;
	f.rx.cec_used=1;
	mask=hdmirx_poll(&f.fo,NULL);
	check((mask&POLLPRI)&&!(mask&(POLLIN|POLLRDNORM)),
		"CEC backlog is priority data");
	f.rx.cec_used=0;
	f.rx.stream_ever_started=true;
	f.rx.streaming=false;
	mask=hdmirx_poll(&f.fo,NULL);
	check(mask&POLLHUP,"a stopped stream wakes poll waiters with hangup");
	f.rx.streaming=true;
	f.rx.stream_generation=2;
	f.opened.last_generation=1;
	f.opened.last_sequence=0;
	f.rx.sequence=1;
	f.rx.completed_valid=false;
	mask=hdmirx_poll(&f.fo,NULL);
	check(!(mask&(POLLIN|POLLRDNORM)),
		"a restarted stream is not readable before its first completed frame");
	fixture_free(&f);
}

static void test_preopen_first_frame(void){
	struct hdmirx_test_fixture*f=zalloc(sizeof(*f));
	file reader={.flags=FILE_READ|FILE_NONBLOCK};
	file owner={.flags=FILE_READ|FILE_WRITE};
	struct hdmirx_frame_event event;
	size_t done=0;
	off_t pos=0;
	uint32_t mask;
	bool started=false;
	int r,stop=EIO;
	if(!f||!fixture_init(f)){
		check(false,"allocate pre-open reader fixture");
		free(f);
		return;
	}
	f->rx.ready=true;
	f->rx.power_present=true;
	f->rx.plugged=true;
	f->rx.signal_locked=true;
	f->rx.timing.height=2;
	f->rx.capture=f->regs;
	f->rx.capture_dma=0;
	f->rx.capture_size=PAGE_SIZE;
	r=hdmirx_open(&reader,&f->rx);
	if(r){
		check(false,"open a reader before stream start");
		fixture_free(f);
		free(f);
		return;
	}
	r=hdmirx_open(&owner,&f->rx);
	if(!r)r=hdmirx_ioctl(&owner,HDMIRX_IOC_STREAM_ON,0,NULL,NULL);
	started=!r;
	if(started){
		f->rx.line_flag_count=HDMIRX_FILTER_FRAMES+1U;
		f->rx.pending_valid=true;
		mmio_write32(f->regs+DMA_STATUS1,HDMIRX_DMA_IDLE_INT);
		check(hdmirx_dma_irq(0,&f->rx),
			"complete the first frame after production stream start");
	}
	mask=hdmirx_poll(&reader,NULL);
	r=hdmirx_read_event(&reader,&event,sizeof(event),&done,&pos);
	check((mask&(POLLIN|POLLRDNORM))==(POLLIN|POLLRDNORM),
		"a pre-open reader sees the first completed frame in a new generation");
	check(started&&!r&&done==sizeof(event)&&event.sequence==1,
		"a pre-open reader receives the first completed frame");
	if(started)stop=hdmirx_ioctl(&owner,HDMIRX_IOC_STREAM_OFF,0,NULL,NULL);
	check(!started||!stop,"stop the production stream after the pre-open read");
	if(owner.private)hdmirx_close(&owner);
	hdmirx_close(&reader);
	f->rx.capture=NULL;
	f->rx.capture_size=0;
	fixture_free(f);
	free(f);
}

static int hdmirx_selftest(void){
	passed=failed=0;
	test_state_lock_irqsave();
	test_permissions();
	test_dma_error_owner();
	test_capture_publication();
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
	test_preopen_first_frame();
	log_info("HDMI RX poll: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx_poll,"hdmirx-poll","HDMI RX poll readiness",hdmirx_poll_selftest,SELFTEST_DEFAULT);
