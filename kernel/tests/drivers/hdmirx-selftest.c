// SPDX-License-Identifier: GPL-2.0-or-later
#include"../../drivers/media/snps-hdmirx/snps-hdmirx.h"
#include"../../media/core-internal.h"
#include<kernel/tests/selftest.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/soc/cpu.h>

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: hdmirx: %s",message);}
}

typedef struct hdmirx_test_fixture{
	snps_hdmirx rx;
	uint8_t*regs;
	uint8_t*frame;
}hdmirx_test_fixture;

typedef struct hdmirx_irq_probe{
	hdmirx_test_fixture*fixture;
	bool in_irq,handled;
}hdmirx_irq_probe;

typedef struct hdmirx_state_probe{
	snps_hdmirx*rx;
	bool entered,irq_masked;
}hdmirx_state_probe;

static void hdmirx_state_probe_hook(snps_hdmirx*rx,void*argument){
	hdmirx_state_probe*probe=argument;
	if(probe&&probe->rx==rx){
		probe->entered=true;
		probe->irq_masked=!irq_enabled();
	}
}

static bool hdmirx_test_dma_irq(unsigned irq,void*argument){
	hdmirx_irq_probe*probe=argument;
	cpu*current=cpu_get_current();
	(void)irq;
	probe->in_irq=current&&current->irq_frame&&!irq_enabled();
	probe->handled=hdmirx_dma_irq(0,&probe->fixture->rx);
	return probe->handled;
}

static bool hdmirx_call_dma_irq(hdmirx_test_fixture*fixture,
	hdmirx_irq_probe*probe){
	static irq_chip chip={.name="hdmirx-irq-test"};
	irq_domain*domain=NULL;
	cpu_context frame={0};
	cpu*current=cpu_get_current();
	cpu_context*outer=current->irq_frame;
	uintn_t flags;
	unsigned irq;
	bool dispatched=false,registered=false;
	probe->fixture=fixture;
	domain=irq_domain_create("hdmirx-irq-test",NULL,-1,1,&chip,NULL,NULL,NULL,0);
	if(!domain||irq_domain_create_mapping(domain,0,IRQ_TYPE_LEVEL_HIGH,&irq))
		goto out;
	if(irq_register(irq,hdmirx_test_dma_irq,probe,"hdmirx-irq-test"))
		goto dispose;
	registered=true;
	irq_enable(irq);
	flags=irq_save();
	current->irq_frame=&frame;
	dispatched=irq_dispatch_domain(domain,0,0);
	current->irq_frame=outer;
	irq_restore(flags);
	irq_disable(irq);
dispose:
	if(registered)(void)irq_unregister_handler(irq,hdmirx_test_dma_irq,probe);
	(void)irq_domain_dispose_mapping(irq);
out:
	if(domain)(void)irq_domain_remove(domain);
	return dispatched&&probe->handled&&probe->in_irq;
}

static bool fixture_init(hdmirx_test_fixture*f){
	if(!f)return false;
	memzero(f,sizeof(*f));
	f->regs=zalloc(0x6000U);
	f->frame=zalloc(64U*64U*3U);
	if(!f->regs||!f->frame){
		free(f->regs);
		free(f->frame);
		return false;
	}
	f->rx.regs=f->regs;
	f->rx.regs_size=0x6000U;
	mutex_init(&f->rx.control_lock,"hdmirx-test-control");
	spinlock_init(&f->rx.reg_lock);
	spinlock_init(&f->rx.dma_lock);
	spinlock_init(&f->rx.state_lock);
	f->rx.event_wait=(wait_queue)wait_queue_initiator("hdmirx-test-events");
	f->rx.ready=true;
	f->rx.power_present=true;
	f->rx.plugged=true;
	f->rx.signal_locked=true;
	f->rx.timing=(hdmirx_timing){.width=64,.height=64,
		.hfrontporch=8,.hsync=8,.hbackporch=8,
		.vfrontporch=8,.vsync=8,.vbackporch=8,
		.pixelclock_hz=25000000};
	f->rx.pixel_format=HDMIRX_PIXEL_FORMAT_RGB888;
	f->rx.color_depth=24;
	f->rx.stride_y=192;
	f->rx.stride_uv=192;
	f->rx.frame_size=64U*64U*3U;
	f->rx.stream_generation=1;
	f->rx.capture=f->frame;
	f->rx.capture_dma=0;
	f->rx.capture_size=f->rx.frame_size;
	strcpy(f->rx.name,"hdmirx-selftest");
	for(unsigned i=0;i<f->rx.frame_size;i++)f->frame[i]=(uint8_t)(i^0x5aU);
	return true;
}

static void fixture_free(hdmirx_test_fixture*f){
	if(!f)return;
	if(f->rx.media)hdmirx_media_unregister(&f->rx);
	free(f->frame);
	free(f->regs);
	f->frame=NULL;
	f->regs=NULL;
}

static int build_map(ipcbus_writer*w,const char*format,
	uint32_t width,uint32_t height,const void*edid,size_t edid_len,
	const void**data,size_t*len){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"codec");ipcbus_write_string(w,"hdmi");
	ipcbus_write_key(w,"direction");ipcbus_write_string(w,"capture");
	if(format){ipcbus_write_key(w,"format");ipcbus_write_string(w,format);}
	ipcbus_write_key(w,"width");ipcbus_write_int(w,width);
	ipcbus_write_key(w,"height");ipcbus_write_int(w,height);
	if(edid){ipcbus_write_key(w,"edid");ipcbus_write_blob(w,edid,edid_len);}
	ipcbus_write_map_end(w);
	return ipcbus_writer_finish(w,data,len);
}

static int ring_doorbell(media_session*session,file*ring,mm_struct*mm,
	uintn_t address,const aux_media_sqe*sqe){
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,__ATOMIC_ACQUIRE);
	memcpy((uint8_t*)session->sq+(uint64_t)(tail&(
		session->sq_entries-1))*AUX_MEDIA_SQE_SIZE,sqe,sizeof(*sqe));
	__atomic_store_n(&session->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	uint32_t count=1;
	if(mm_copy_to_user(mm,address,&count,sizeof(count)))return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,address,sizeof(count),&writes);
}

static bool pop_cqe(media_session*session,aux_media_cqe*out){
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE);
	if(head==tail)return false;
	*out=*(aux_media_cqe*)((uint8_t*)session->cq+(uint64_t)(head&(
		session->cq_entries-1))*AUX_MEDIA_CQE_SIZE);
	__atomic_store_n(&session->hdr->cq_head,head+1,__ATOMIC_RELEASE);
	return true;
}

static bool wait_cqe(media_session*session,aux_media_cqe*out){
	for(unsigned i=0;i<1000;i++){
		if(pop_cqe(session,out))return true;
		task_msleep(1);
	}
	return false;
}

static bool open_media_session(hdmirx_test_fixture*f,media_session**out,
	file**ring,mm_struct**mm,file**slot){
	static uint8_t reply[1024];
	static ipcbus_writer writer;
	const void*data;
	size_t len=0,reply_len=0;
	int32_t status=0;
	ipcbus_khandle handles[1];
	size_t nhandles=0;
	if(hdmirx_media_register(&f->rx))return false;
	int r=build_map(&writer,"RGB3",64,64,hdmirx_default_edid,
		sizeof(hdmirx_default_edid),&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,f->rx.media->path,"CreateSession",
		data,len,NULL,0,reply,sizeof(reply),&reply_len,&status,0,handles,1,
		&nhandles);
	ipcbus_writer_fini(&writer);
	if(r||status||nhandles!=1){
		if(nhandles)file_unref(handles[0].file);
		hdmirx_media_unregister(&f->rx);
		return false;
	}
	*ring=file_ref(handles[0].file);
	file_unref(handles[0].file);
	*out=f->rx.media->sessions;
	*mm=mm_new();
	if(!*mm)return false;
	if(mm_map_area(*mm,0x56000000,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_SHARED,NULL,0))return false;
	if(shmem_file_create("hdmirx-selftest-slot",f->rx.frame_size,
		FILE_READ|FILE_WRITE,slot))return false;
	return true;
}

static bool configure_media_session(hdmirx_test_fixture*f,media_session*session,
	file*ring,mm_struct*mm,file*slot){
	static uint8_t reply[256];
	ipcbus_writer writer;
	const void*data;
	size_t len,reply_len=0;
	int32_t status=0;
	ipcbus_khandle handles[1];
	size_t nhandles=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,
		(int64_t)session->generation);
	ipcbus_write_map_end(&writer);
	if(ipcbus_writer_finish(&writer,&data,&len))return false;
	int r=ipcbus_kconn_call(NULL,session->path,"Configure",data,len,
		reply,sizeof(reply),&reply_len,&status,0);
	ipcbus_writer_fini(&writer);
	if(r||status){
		log_error("hdmirx test configure failed r=%d status=%d",r,status);
		return false;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"slots");ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"index");ipcbus_write_int(&writer,64);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,"frame");
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,0);
	ipcbus_write_key(&writer,"size");ipcbus_write_int(&writer,f->rx.frame_size);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,session->path,"RegisterBuffers",
		data,len,&slot,1,reply,sizeof(reply),&reply_len,&status,0,handles,1,
		&nhandles);
	ipcbus_writer_fini(&writer);
	if(nhandles)file_unref(handles[0].file);
	if(r||status){
		log_error("hdmirx test RegisterBuffers failed r=%d status=%d",r,status);
		return false;
	}
	f->rx.stream_generation=1;
	f->rx.media_session=session;
	f->rx.stream_owner=session;
	f->rx.streaming=true;
	f->rx.completed_valid=true;
	f->rx.sequence=1;
	f->rx.completed_buffer=0;
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_CAPTURE,.nr_slots=1,
		.user_data=0x5100,.generation=session->generation,.slots={64}};
	r=ring_doorbell(session,ring,mm,0x56000000,&sqe);
	if(r)log_error("hdmirx test capture doorbell failed r=%d",r);
	return !r;
}

typedef struct hdmirx_race_context{
	snps_hdmirx*rx;
	media_session*session;
	completion ready;
	completion configure_ready;
	completion configure_done;
	completion release;
	completion close_ready,close_done;
	int result;
	int close_result;
}hdmirx_race_context;

static void race_hold_hook(void*argument){
	hdmirx_race_context*context=argument;
	complete(&context->ready);
	while(wait_for_completion(&context->release)==EINTR){}
}

static void configure_enter_hook(void*argument){
	hdmirx_race_context*context=argument;
	complete(&context->configure_ready);
}

static int configure_generation(media_session*session){
	static uint8_t reply[128];
	ipcbus_writer writer;
	const void*data;
	size_t len=0,reply_len=0;
	int32_t status=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,media_session_generation(session));
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call(NULL,session->path,"Configure",data,len,
		reply,sizeof(reply),&reply_len,&status,0);
	ipcbus_writer_fini(&writer);
	return r?:status;
}

static int configure_race_worker(void*argument){
	hdmirx_race_context*context=argument;
	context->result=configure_generation(context->session);
	complete(&context->configure_done);
	return 0;
}

static int signal_once_worker(void*argument){
	hdmirx_race_context*context=argument;
	mmio_write32(context->rx->regs+SCDC_INT_MASK_N,SCDCTMDSCCFG_CHG);
	mmio_write32(context->rx->regs+SCDC_INT_STATUS,SCDCTMDSCCFG_CHG);
	(void)hdmirx_hdmi_irq(0,context->rx);
	hdmirx_worker_test_notify(context->rx,true);
	return 0;
}

static void trigger_worker_notify(snps_hdmirx*rx,bool connected){
	mmio_write32(rx->regs+SCDC_INT_MASK_N,SCDCTMDSCCFG_CHG);
	mmio_write32(rx->regs+SCDC_INT_STATUS,SCDCTMDSCCFG_CHG);
	(void)hdmirx_hdmi_irq(0,rx);
	hdmirx_worker_test_notify(rx,connected);
}

static int close_race_worker(void*argument){
	hdmirx_race_context*context=argument;
	static uint8_t reply[64];
	size_t reply_len=0;
	int32_t status=0;
	complete(&context->close_ready);
	context->close_result=ipcbus_kconn_call(NULL,context->session->path,
		"Close",NULL,0,reply,sizeof(reply),&reply_len,&status,0);
	if(!context->close_result)context->close_result=status;
	complete(&context->close_done);
	return 0;
}

static void test_configure_hotplug_race(hdmirx_test_fixture*f,media_session*session){
	hdmirx_race_context context={.rx=&f->rx,.session=session};
	completion_init(&context.ready,"hdmirx-configure-race");
	completion_init(&context.configure_ready,"hdmirx-configure-entered");
	completion_init(&context.configure_done,"hdmirx-configure-done");
	completion_init(&context.release,"hdmirx-configure-release");
	for(unsigned i=0;i<8;i++){
		task*signal_worker,*configure_worker;
		completion_reinit(&context.ready);
		completion_reinit(&context.configure_ready);
		completion_reinit(&context.configure_done);
		completion_reinit(&context.release);
		context.result=EIO;
		hdmirx_media_signal_test_set_hook(race_hold_hook,&context);
		hdmirx_media_configure_control_test_set_hook(configure_enter_hook,&context);
		signal_worker=task_create_kernel_ex("hdmirx-signal-race",
			signal_once_worker,&context,TASK_PRIORITY_DEFAULT,false);
		if(!signal_worker||task_start(signal_worker)){
			if(signal_worker)task_free(signal_worker);
			hdmirx_media_signal_test_set_hook(NULL,NULL);
			hdmirx_media_configure_control_test_set_hook(NULL,NULL);
			check(false,"start the hotplug race worker");
			continue;
		}
		check(!selftest_wait_completion(&context.ready),
			"hold control_lock inside a hotplug notification");
		configure_worker=task_create_kernel_ex("hdmirx-configure-race",
			configure_race_worker,&context,TASK_PRIORITY_DEFAULT,false);
		if(configure_worker&&!task_start(configure_worker)){}
		else if(configure_worker){task_free(configure_worker);configure_worker=NULL;}
		check(wait_for_completion_timeout(&context.configure_done,5)==ETIMEDOUT,
			"Configure remains blocked on the held control lock");
		complete(&context.release);
		check(!task_join(signal_worker,NULL)&&configure_worker&&
			!task_join(configure_worker,NULL)&&context.result!=ETIMEDOUT,
			"Configure and hotplug complete without a lock inversion");
		hdmirx_media_signal_test_set_hook(NULL,NULL);
		hdmirx_media_configure_control_test_set_hook(NULL,NULL);
		aux_media_cqe ignored;
		while(pop_cqe(session,&ignored)){}
	}
}

static void test_close_signal_race(hdmirx_test_fixture*f,media_session*session){
	hdmirx_race_context context={.rx=&f->rx,.session=session};
	completion_init(&context.ready,"hdmirx-close-race");
	completion_init(&context.close_ready,"hdmirx-close-ready");
	completion_init(&context.close_done,"hdmirx-close-done");
	completion_init(&context.release,"hdmirx-close-release");
	hdmirx_media_signal_after_unlock_test_set_hook(race_hold_hook,&context);
	task*signal_worker=task_create_kernel_ex("hdmirx-close-signal",
		signal_once_worker,&context,TASK_PRIORITY_DEFAULT,false);
	if(!signal_worker||task_start(signal_worker)){
		if(signal_worker)task_free(signal_worker);
		hdmirx_media_signal_after_unlock_test_set_hook(NULL,NULL);
		check(false,"start the close/source-change race worker");
		return;
	}
	check(!selftest_wait_completion(&context.ready),
		"start source changes before closing the media session");
	task*close_worker=task_create_kernel_ex("hdmirx-close-race",
		close_race_worker,&context,TASK_PRIORITY_DEFAULT,false);
	if(close_worker&&!task_start(close_worker)){}
	else if(close_worker){task_free(close_worker);close_worker=NULL;}
	check(!selftest_wait_completion(&context.close_ready),
		"enter Close while the signal path holds its session reference");
	check(wait_for_completion_timeout(&context.close_done,5)==ETIMEDOUT,
		"Close waits for the signal path reference");
	complete(&context.release);
	check(close_worker&&!task_join(signal_worker,NULL)&&
		(!close_worker||!task_join(close_worker,NULL))&&!context.close_result,
		"close and source-change complete without use-after-free");
	hdmirx_media_signal_after_unlock_test_set_hook(NULL,NULL);
}

static void test_media_session(void){
	hdmirx_test_fixture f;
	media_session*session=NULL;
	file*ring=NULL,*slot=NULL;
	mm_struct*mm=NULL;
	if(!fixture_init(&f)){
		check(false,"allocate media fixture");
		return;
	}
	check(open_media_session(&f,&session,&ring,&mm,&slot),
		"open a capture session through media core");
	if(session&&ring&&mm&&slot){
		hdmirx_state_probe state_probe={.rx=&f.rx};
		hdmirx_state_lock_test_set_hook(hdmirx_state_probe_hook,&state_probe);
		bool configured=configure_media_session(&f,session,ring,mm,slot);
		hdmirx_state_lock_test_set_hook(NULL,NULL);
		check(configured,"configure the HDMI capture session and submit a frame");
		check(state_probe.entered&&state_probe.irq_masked,
			"Configure takes the IRQ-safe receiver state lock");
		aux_media_cqe frame={0},done={0};
		bool first=wait_cqe(session,&frame),second=wait_cqe(session,&done);
		check(first&&second&&frame.flags==AUX_CQE_FRAME&&frame.slot==64&&
			!frame.result&&done.flags==AUX_CQE_REQUEST_DONE&&!done.result,
			"deliver a capture frame through registered media slots");
		shmem_kmapping*map=NULL;
		void*address=NULL;
		if(!shmem_kmap(slot,0,f.rx.frame_size,false,&map,&address)){
			check(!memcmp(address,f.frame,f.rx.frame_size),
				"copy the DMA frame into the framework slot");
			shmem_kunmap(map);
		}else check(false,"map the framework capture slot");
		test_configure_hotplug_race(&f,session);
		f.rx.timing.width=128;
		f.rx.timing.height=64;
		trigger_worker_notify(&f.rx,true);
		aux_media_cqe change={0};
		check(pop_cqe(session,&change)&&change.flags==AUX_CQE_EVENT&&
			AUX_MEDIA_EVENT_CODE(change.pts_or_event)==AUX_MEDIA_EVENT_SOURCE_CHANGE,
			"publish a source change after timing changes");
		f.rx.power_present=false;
		f.rx.plugged=false;
		trigger_worker_notify(&f.rx,false);
		aux_media_cqe unplug={0};
		check(pop_cqe(session,&unplug)&&unplug.flags==AUX_CQE_EVENT&&
			AUX_MEDIA_EVENT_CODE(unplug.pts_or_event)==AUX_MEDIA_EVENT_SOURCE_CHANGE,
			"publish a source change when the input is unplugged");
		test_close_signal_race(&f,session);
	}
	if(slot)file_unref(slot);
	if(ring)file_unref(ring);
	if(mm)mm_unref(mm);
	fixture_free(&f);
}

static void test_dma_error_submit(void){
	hdmirx_test_fixture f;
	media_session*session=NULL;
	file*ring=NULL,*slot=NULL;
	mm_struct*mm=NULL;
	if(!fixture_init(&f)||!open_media_session(&f,&session,&ring,&mm,&slot)){
		check(false,"allocate a DMA-error media session");
		fixture_free(&f);
		return;
	}
	check(configure_media_session(&f,session,ring,mm,slot),
		"configure the DMA-error media session");
	aux_media_cqe initial={0};
	(void)wait_cqe(session,&initial);
	(void)wait_cqe(session,&initial);
	while(pop_cqe(session,&initial)){}
	mmio_write32(f.regs+DMA_STATUS1,HDMIRX_LOCK_DISABLE_INT);
	check(hdmirx_dma_irq(0,&f.rx),
		"latch a DMA error through the production IRQ path");
	f.rx.signal_locked=true;
	f.rx.stream_owner=NULL;
	f.rx.streaming=false;
	f.rx.completed_valid=false;
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_CAPTURE,.nr_slots=1,
		.user_data=0x5101,.generation=session->generation,.slots={64}};
	check(!ring_doorbell(session,ring,mm,0x56000000,&sqe),
		"submit capture work after a DMA error latch");
	aux_media_cqe error={0},completion={0},duplicate={0};
	check(wait_cqe(session,&error)&&error.flags==AUX_CQE_EVENT&&
		AUX_MEDIA_EVENT_CODE(error.pts_or_event)==AUX_MEDIA_EVENT_ERROR,
		"submit-side DMA failure emits one media error event");
	check(wait_cqe(session,&completion)&&completion.user_data==0x5101&&
		completion.result==-EIO,
		"submit-side DMA failure completes the capture job with EIO");
	trigger_worker_notify(&f.rx,true);
	bool duplicate_present=pop_cqe(session,&duplicate);
	if(duplicate_present)log_error("hdmirx duplicate CQE flags=%u result=%d event=%u",
		duplicate.flags,duplicate.result,AUX_MEDIA_EVENT_CODE(duplicate.pts_or_event));
	check(!duplicate_present,
		"worker-side DMA observation does not duplicate the submit error");
	static uint8_t reply[64];
	size_t reply_len=0;
	int32_t status=0;
	(void)ipcbus_kconn_call(NULL,session->path,"Close",NULL,0,reply,
		sizeof(reply),&reply_len,&status,0);
	if(slot)file_unref(slot);
	if(ring)file_unref(ring);
	if(mm)mm_unref(mm);
	fixture_free(&f);
}

static void test_dma_ordering(void){
	hdmirx_test_fixture*f=zalloc(sizeof(*f));
	if(!f||!fixture_init(f)){
		check(false,"allocate DMA fixture");
		free(f);
		return;
	}
	f->rx.streaming=true;
	f->rx.interlaced=true;
	f->rx.line_flag_count=8;
	f->rx.active_buffer=0;
	f->rx.pending_buffer=1;
	f->rx.pending_valid=true;
	mmio_write32(f->regs+DMA_STATUS1,LINE_FLAG_INT_EN|HDMIRX_DMA_IDLE_INT);
	check(hdmirx_dma_irq(0,&f->rx)&&f->rx.sequence==1&&
		f->rx.completed_buffer==0&&f->rx.active_buffer==1,
		"complete the previous interlaced buffer before programming the next");
	f->rx.interlaced=false;
	f->rx.line_flag_count=7;
	f->rx.sequence=0;
	f->rx.active_buffer=0;
	f->rx.pending_buffer=1;
	f->rx.pending_valid=true;
	mmio_write32(f->regs+DMA_STATUS1,LINE_FLAG_INT_EN|HDMIRX_DMA_IDLE_INT);
	(void)hdmirx_dma_irq(0,&f->rx);
	check(f->rx.sequence==1&&f->rx.pending_valid&&f->rx.pending_buffer==0,
		"keep the next progressive buffer pending after a merged interrupt");
	fixture_free(f);
	free(f);
}

static void test_state_lock_irqsafe(void){
	hdmirx_test_fixture*f=zalloc(sizeof(*f));
	hdmirx_irq_probe probe={0};
	hdmirx_state_probe state_probe={0};
	if(!f||!fixture_init(f)){
		check(false,"allocate IRQ-safe state-lock fixture");
		free(f);
		return;
	}
	f->rx.streaming=true;
	mmio_write32(f->regs+DMA_STATUS1,LINE_FLAG_INT_EN);
	state_probe.rx=&f->rx;
	hdmirx_state_lock_test_set_hook(hdmirx_state_probe_hook,&state_probe);
	bool normal=hdmirx_call_dma_irq(f,&probe);
	bool normal_masked=state_probe.entered&&state_probe.irq_masked;
	state_probe=(hdmirx_state_probe){.rx=&f->rx};
	mmio_write32(f->regs+DMA_STATUS1,HDMIRX_LOCK_DISABLE_INT);
	bool error=hdmirx_call_dma_irq(f,&probe);
	bool error_masked=state_probe.entered&&state_probe.irq_masked;
	hdmirx_state_lock_test_set_hook(NULL,NULL);
	check(HDMIRX_STATE_LOCK_IRQSAFE==1U&&normal&&normal_masked&&error&&error_masked,
		"state-lock users remain safe when DMA runs from IRQ context");
	fixture_free(f);
	free(f);
}

static int hdmirx_selftest(void){
	passed=failed=0;
	test_media_session();
	test_dma_error_submit();
	log_info("HDMI RX media: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx,"hdmirx","HDMI RX media framework",hdmirx_selftest,SELFTEST_DEFAULT);

static int hdmirx_dma_selftest(void){
	passed=failed=0;
	test_state_lock_irqsafe();
	test_dma_ordering();
	log_info("HDMI RX DMA: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hdmirx_dma,"hdmirx-dma","HDMI RX DMA interrupt ordering",hdmirx_dma_selftest,SELFTEST_DEFAULT);
