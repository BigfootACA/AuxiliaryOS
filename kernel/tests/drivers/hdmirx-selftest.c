// SPDX-License-Identifier: GPL-2.0-or-later
#include"../../drivers/media/snps-hdmirx/snps-hdmirx.h"
#include"../../media/core-internal.h"
#include<kernel/tests/selftest.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/video/pixel-format.h>

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: hdmirx: %s",message);}
}

typedef struct hdmirx_test_fixture{
	snps_hdmirx rx;
	uint8_t*regs;
	uint8_t*frame;
	media_session*session;
	file*ring,*slot;
	mm_struct*mm;
	aux_media_layout layout;
	const char*format;             /* asked for, BG24 when not set */
}hdmirx_test_fixture;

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


static bool fixture_init(hdmirx_test_fixture*f){
	if(!f)return false;
	memzero(f,sizeof(*f));
	f->rx.timing=(hdmirx_timing){.width=130,.height=104,
		.hfrontporch=8,.hsync=8,.hbackporch=8,
		.vfrontporch=8,.vsync=8,.vbackporch=8,
		.pixelclock_hz=25000000};
	f->rx.pixel_format=HDMIRX_PIXEL_FORMAT_RGB888;
	f->rx.color_depth=24;
	if(aux_media_layout_init(&f->layout,AUX_MEDIA_FOURCC_BGR888,
		AUX_MEDIA_MODIFIER_LINEAR,f->rx.timing.width,f->rx.timing.height))
		return false;
	if(hdmirx_frame_layout(f->rx.pixel_format,&f->rx.timing,&f->rx.stride_y,
		&f->rx.stride_uv,&f->rx.y_size,&f->rx.uv_offset,&f->rx.frame_size))
		return false;
	f->regs=zalloc(0x6000U);
	f->frame=zalloc(f->rx.frame_size);
	if(!f->regs||!f->frame)return false;
	f->rx.regs=f->regs;
	f->rx.regs_size=0x6000U;
	mutex_init(&f->rx.control_lock,"hdmirx-test-control");
	spinlock_init(&f->rx.reg_lock);
	spinlock_init(&f->rx.state_lock);
	completion_init(&f->rx.avi_packet,"hdmirx-avi");
	f->rx.event_wait=(wait_queue)wait_queue_initiator("hdmirx-test-events");
	f->rx.ready=true;
	f->rx.power_present=true;
	f->rx.plugged=true;
	f->rx.signal_locked=true;
	f->rx.capture=f->frame;
	f->rx.capture_dma=0;
	f->rx.capture_size=f->rx.frame_size;
	strcpy(f->rx.name,"hdmirx-selftest");
	mmio_write32(f->regs+MAINUNIT_STATUS,TMDSVALID_STABLE_ST);
	mmio_write32(f->regs+DMA_STATUS10,HDMIRX_LOCK);
	mmio_write32(f->regs+CMU_STATUS,TMDSQPCLK_LOCKED_ST);
	mmio_write32(f->regs+DMA_STATUS2,130U<<16|104U);
	mmio_write32(f->regs+DMA_STATUS3,154U<<16|128U);
	mmio_write32(f->regs+DMA_STATUS4,8U<<16|8U);
	mmio_write32(f->regs+DMA_STATUS5,8U<<16|8U);
	mmio_write32(f->regs+CMU_TMDSQPCLK_FREQ,6250);
	for(unsigned i=0;i<f->rx.frame_size;i++)f->frame[i]=(uint8_t)(i^0x5aU);
	return true;
}

static void fixture_free(hdmirx_test_fixture*f){
	if(!f)return;
	if(f->session&&f->ring)media_session_close(f->session);
	if(f->ring)file_unref(f->ring);
	if(f->slot)file_unref(f->slot);
	if(f->mm)mm_unref(f->mm);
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
	int r=build_map(&writer,f->format?:"BG24",f->rx.timing.width,f->rx.timing.height,
		hdmirx_default_edid,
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
	if(shmem_file_create("hdmirx-selftest-slot",f->layout.size,
		FILE_READ|FILE_WRITE,slot))return false;
	return true;
}

static bool register_frame_slot(hdmirx_test_fixture*f){
	media_session*session=f->session;
	file*slot=f->slot;
	static uint8_t reply[256];
	ipcbus_writer writer;
	const void*data;
	size_t len,reply_len=0;
	int32_t status=0;
	ipcbus_khandle handles[1];
	size_t nhandles=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"slots");ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"index");ipcbus_write_int(&writer,64);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,"frame");
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,0);
	ipcbus_write_key(&writer,"size");ipcbus_write_int(&writer,f->layout.size);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,session->path,"RegisterBuffers",
		data,len,&slot,1,reply,sizeof(reply),&reply_len,&status,0,handles,1,
		&nhandles);
	ipcbus_writer_fini(&writer);
	if(nhandles)file_unref(handles[0].file);
	if(r||status){
		log_error("hdmirx test RegisterBuffers failed r=%d status=%d",r,status);
		return false;
	}
	return true;
}

typedef struct hdmirx_worker_test{
	snps_hdmirx*rx;
	completion sampled,release;
	int result;
	bool control_available;
}hdmirx_worker_test;

static void hold_publication(snps_hdmirx*rx,void*data){
	hdmirx_worker_test*test=data;
	if(rx!=test->rx)return;
	if(!mutex_trylock(&rx->control_lock)){
		test->control_available=true;
		mutex_unlock(&rx->control_lock);
	}
	complete(&test->sampled);
	wait_for_completion_uninterruptible(&test->release);
}

static int worker_step(void*data){
	hdmirx_worker_test*test=data;
	test->result=hdmirx_worker_step(test->rx,true);
	return 0;
}

static task*start_step(hdmirx_worker_test*test,snps_hdmirx*rx){
	test->rx=rx;
	completion_init(&test->sampled,"hdmirx-sampled");
	completion_init(&test->release,"hdmirx-publish");
	task*worker=task_create_kernel_ex("hdmirx-hotplug",worker_step,test,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker)return NULL;
	hdmirx_worker_publish_test_set_hook(hold_publication,test);
	if(!task_start(worker))return worker;
	hdmirx_worker_publish_test_set_hook(NULL,NULL);
	task_free(worker);
	return NULL;
}

static bool finish_step(task*worker,hdmirx_worker_test*test){
	complete(&test->release);
	int r=selftest_task_join(worker,NULL);
	hdmirx_worker_publish_test_set_hook(NULL,NULL);
	return !r&&!test->result;
}

static int configure_generation(media_session*session){
	ipcbus_writer writer;
	const void*data;
	size_t len=0,reply_len=0;
	_Alignas(8) uint8_t reply[128];
	int status=0;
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

static bool signal_irq(hdmirx_test_fixture*f){
	mmio_write32(f->regs+MAINUNIT_0_INT_MASK_N,TMDSQPCLK_OFF_CHG);
	mmio_write32(f->regs+MAINUNIT_0_INT_STATUS,TMDSQPCLK_OFF_CHG);
	bool handled=hdmirx_hdmi_irq(0,&f->rx);
	mmio_write32(f->regs+MAINUNIT_0_INT_STATUS,0);
	return handled;
}

static bool is_event(const aux_media_cqe*cqe,unsigned code){
	return cqe->flags==AUX_CQE_EVENT&&
		AUX_MEDIA_EVENT_CODE(cqe->pts_or_event)==code;
}

static int close_session(media_session*session){
	_Alignas(8) uint8_t reply[64];
	size_t len=0;
	int status=0;
	int r=ipcbus_kconn_call(NULL,session->path,"Close",NULL,0,
		reply,sizeof(reply),&len,&status,0);
	return r?:status;
}

static bool open_fixture(hdmirx_test_fixture*f){
	return fixture_init(f)&&open_media_session(f,&f->session,
		&f->ring,&f->mm,&f->slot);
}

static bool submit_capture(hdmirx_test_fixture*f,uint64_t cookie){
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_CAPTURE,.nr_slots=1,
		.user_data=cookie,.generation=media_session_generation(f->session),
		.slots={64}};
	return !ring_doorbell(f->session,f->ring,f->mm,0x56000000,&sqe);
}

static bool dma_frame(hdmirx_test_fixture*f,uint64_t cookie){
	if(!submit_capture(f,cookie))return false;
	/* Wait for the real submit callback to arm the DMA registers. */
	for(unsigned i=0;i<1000;i++){
		if(hdmirx_read(&f->rx,DMA_CONFIG6)&HDMIRX_DMA_EN)break;
		task_msleep(1);
	}
	if(!(hdmirx_read(&f->rx,DMA_CONFIG6)&HDMIRX_DMA_EN))return false;
	for(unsigned i=0;i<=HDMIRX_FILTER_FRAMES;i++){
		mmio_write32(f->regs+DMA_STATUS1,LINE_FLAG_INT_EN);
		if(!hdmirx_dma_irq(0,&f->rx))return false;
	}
	mmio_write32(f->regs+DMA_STATUS1,HDMIRX_DMA_IDLE_INT);
	return hdmirx_dma_irq(0,&f->rx);
}

static bool frame_matches(hdmirx_test_fixture*f){
	shmem_kmapping*map=NULL;
	void*address=NULL;
	if(shmem_kmap(f->slot,0,f->layout.size,false,&map,&address))return false;
	size_t pitch=f->layout.planes[0].pitch;
	bool matches=true;
	for(unsigned row=0;row<f->rx.timing.height;row++)
		if(memcmp((uint8_t*)address+row*pitch,
			f->frame+row*f->rx.stride_y,pitch)){
			matches=false;
			break;
		}
	shmem_kunmap(map);
	return matches;
}

static void test_media_session(void){
	hdmirx_test_fixture f;
	if(!open_fixture(&f)){
		check(false,"open capture fixture");
		goto out;
	}
	hdmirx_state_probe probe={.rx=&f.rx};
	bool enabled=irq_enabled();
	hdmirx_state_lock_test_set_hook(hdmirx_state_probe_hook,&probe);
	int r=configure_generation(f.session);
	hdmirx_state_lock_test_set_hook(NULL,NULL);
	check(enabled&&probe.entered&&probe.irq_masked&&irq_enabled(),
		"Configure masks IRQs while sampling receiver state");
	if(r||!register_frame_slot(&f)){
		check(false,"configure capture and register tight frame slot");
		goto out;
	}
	aux_media_cqe cqe={0};
	check(dma_frame(&f,0x5100)&&wait_cqe(f.session,&cqe)&&
		cqe.user_data==0x5100&&!cqe.result&&cqe.slot==64&&
		(cqe.flags&AUX_CQE_FRAME)&&cqe.aux32==f.layout.size&&frame_matches(&f),
		"unaligned capture fills a tight slot with the right rows and byte count");

	check(signal_irq(&f),"HDMI interrupt requests a timing refresh");
	hdmirx_worker_test test={0};
	task*worker=start_step(&test,&f.rx);
	if(!worker){
		check(false,"start the Configure hotplug worker");
		goto out;
	}
	bool sampled=!wait_for_completion_timeout(&test.sampled,2000);
	/*
	 * Test the old lock inversion without leaving a hung guest. The worker
	 * is stopped immediately before publication. Only call Configure if
	 * the worker has released the lock that Configure needs.
	 */
	check(sampled&&test.control_available&&!configure_generation(f.session),
		"Configure completes before the hotplug worker may publish");
	bool finished=finish_step(worker,&test);
	check(finished&&pop_cqe(f.session,&cqe)&&
		is_event(&cqe,AUX_MEDIA_EVENT_SOURCE_CHANGE),
		"hotplug worker publishes the HDMI interrupt");

	check(!hdmirx_worker_step(&f.rx,false)&&pop_cqe(f.session,&cqe)&&
		is_event(&cqe,AUX_MEDIA_EVENT_SOURCE_CHANGE),
		"unplug publishes a source change");
out:
	fixture_free(&f);
}

typedef struct hdmirx_copy_race{
	uint8_t*frame;
	unsigned copies,newer;
}hdmirx_copy_race;

/* A newer frame lands in the buffer once this one is copied. */
static void copy_race_hook(snps_hdmirx*rx,void*data){
	hdmirx_copy_race*race=data;
	if(race->copies++>=race->newer)return;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	race->frame[0]++;
	rx->sequence++;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
}

static void test_copy_race(unsigned newer){
	hdmirx_test_fixture f;
	if(!open_fixture(&f)||configure_generation(f.session)||
		!register_frame_slot(&f)){
		check(false,"configure the copy race fixture");
		goto out;
	}
	hdmirx_copy_race race={.frame=f.frame,.newer=newer};
	aux_media_cqe cqe={0};
	unsigned dropped=0;
	hdmirx_copy_test_set_hook(copy_race_hook,&race);
	bool good=dma_frame(&f,0x5300)&&wait_cqe(f.session,&cqe);
	while(good&&is_event(&cqe,AUX_MEDIA_EVENT_FRAME_DROPPED)){
		dropped++;
		good=wait_cqe(f.session,&cqe);
	}
	hdmirx_copy_test_set_hook(NULL,NULL);
	if(newer==1)check(good&&cqe.user_data==0x5300&&!cqe.result&&
		(cqe.flags&AUX_CQE_FRAME)&&race.copies==2&&dropped==1&&
		frame_matches(&f),"a frame replaced while copied is captured again");
	else check(good&&cqe.user_data==0x5300&&cqe.result==-EAGAIN&&
		race.copies==dropped&&f.rx.dropped_frames==dropped,
		"a capture that never keeps up ends");
out:
	fixture_free(&f);
}

static void test_configured_fourcc(void){
	hdmirx_test_fixture f;
	bool good=fixture_init(&f);
	f.rx.pixel_format=HDMIRX_PIXEL_FORMAT_YUV422;
	f.format="NV16";
	good=good&&open_media_session(&f,&f.session,&f.ring,&f.mm,&f.slot)&&
		!configure_generation(f.session);
	check(good&&f.session->format.raw_fourcc&&
		!strcmp(f.session->format.raw_fourcc,"NV16"),
		"Configure reports the format of the source");
	fixture_free(&f);
}

static void test_close_signal_race(void){
	hdmirx_test_fixture f;
	if(!open_fixture(&f)||configure_generation(f.session)){
		check(false,"configure the close race fixture");
		goto out;
	}
	unsigned refs=__atomic_load_n(&f.session->refs,__ATOMIC_ACQUIRE);
	check(signal_irq(&f),"HDMI interrupt starts the close race");
	hdmirx_worker_test test={0};
	task*worker=start_step(&test,&f.rx);
	if(!worker){
		check(false,"start the close race worker");
		goto out;
	}
	bool sampled=!wait_for_completion_timeout(&test.sampled,2000);
	bool unlocked=sampled&&test.control_available;
	/* Keep the ring open on failure so the mutation cannot free it early. */
	bool pinned=unlocked&&__atomic_load_n(&f.session->refs,
		__ATOMIC_ACQUIRE)>refs;
	check(pinned,"hotplug worker owns a session reference before Close");
	if(pinned){
		int r=close_session(f.session);
		file_unref(f.ring);
		f.ring=NULL;
		check(!r&&f.rx.media->nsessions==0,
			"closing detaches the session while the worker keeps it alive");
	}
	bool finished=finish_step(worker,&test);
	if(pinned)check(finished&&!f.rx.media->nsessions,
		"worker retires the closed session after publication");
out:
	fixture_free(&f);
}

static void test_no_signal_session(void){
	hdmirx_test_fixture f;
	if(!fixture_init(&f)){
		check(false,"allocate the no-signal fixture");
		return;
	}
	f.rx.signal_locked=false;
	if(!open_media_session(&f,&f.session,&f.ring,&f.mm,&f.slot)||
		configure_generation(f.session)!=-ENOLINK||f.rx.media_session!=f.session){
		check(false,"retain a no-signal Configure session for source changes");
		fixture_free(&f);
		return;
	}
	f.rx.signal_locked=true;
	hdmirx_media_signal_change(&f.rx,f.session,true,0);
	aux_media_cqe cqe={0};
	check(pop_cqe(f.session,&cqe)&&is_event(&cqe,AUX_MEDIA_EVENT_SOURCE_CHANGE),
		"publish a source change after a no-signal Configure");
	fixture_free(&f);
}

static void test_yuv_layout(void){
	hdmirx_timing timing={.width=128,.height=96};
	unsigned sy,suv,ysize,offset,size;
	check(!hdmirx_frame_layout(HDMIRX_PIXEL_FORMAT_YUV420,&timing,&sy,&suv,
		&ysize,&offset,&size)&&sy==128&&suv==128&&ysize==128U*96U&&
		offset==ysize&&size==ysize+128U*48U,
		"describe the NV12 capture layout");
	check(!hdmirx_frame_layout(HDMIRX_PIXEL_FORMAT_YUV422,&timing,&sy,&suv,
		&ysize,&offset,&size)&&offset==ysize&&size==ysize+128U*96U,
		"describe the NV16 capture layout");
}

static void test_dma_error_submit(bool recover_first){
	hdmirx_test_fixture f;
	if(!open_fixture(&f)||configure_generation(f.session)||
		!register_frame_slot(&f)){
		check(false,"configure DMA recovery fixture");
		goto out;
	}
	aux_media_cqe cqe={0};
	if(!dma_frame(&f,0x5200)||!wait_cqe(f.session,&cqe)||cqe.result){
		check(false,"start DMA before injecting a hardware error");
		goto out;
	}
	mmio_write32(f.regs+DMA_STATUS1,HDMIRX_LOCK_DISABLE_INT);
	check(hdmirx_dma_irq(0,&f.rx),"DMA interrupt stops active capture");
	hdmirx_worker_test test={0};
	task*worker=start_step(&test,&f.rx);
	if(!worker){
		check(false,"start DMA error worker");
		goto out;
	}
	bool sampled=!wait_for_completion_timeout(&test.sampled,2000);
	bool unlocked=sampled&&test.control_available;
	if(!unlocked){
		check(false,"DMA worker releases control before publication");
		finish_step(worker,&test);
		goto out;
	}
	check(configure_generation(f.session)==-EAGAIN,
		"Configure cannot acknowledge an unpublished DMA error");
	check(submit_capture(&f,0x5201)&&wait_cqe(f.session,&cqe)&&
		is_event(&cqe,AUX_MEDIA_EVENT_ERROR)&&
		AUX_MEDIA_EVENT_PAYLOAD(cqe.pts_or_event)==EIO,
		"a new submit cannot erase the DMA error");
	check(wait_cqe(f.session,&cqe)&&cqe.user_data==0x5201&&cqe.result==-EIO,
		"capture completion carries the hardware failure");
	if(!recover_first){
		check(finish_step(worker,&test)&&!pop_cqe(f.session,&cqe),
			"submit and worker publish exactly one DMA error");
		goto out;
	}
	check(!configure_generation(f.session),
		"Configure acknowledges a published DMA error");
	check(finish_step(worker,&test)&&!pop_cqe(f.session,&cqe)&&
		!(f.session->hdr->flags&AUX_RING_FAILED),
		"delayed worker cannot fail a recovered session");
	check(dma_frame(&f,0x5202)&&wait_cqe(f.session,&cqe)&&
		cqe.user_data==0x5202&&!cqe.result&&(cqe.flags&AUX_CQE_FRAME),
		"capture resumes after acknowledging the DMA error");
out:
	fixture_free(&f);
}

static void test_dma_ordering(void){
	hdmirx_test_fixture*f=zalloc(sizeof(*f));
	if(!f||!fixture_init(f)){
		check(false,"allocate DMA fixture");
		fixture_free(f);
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
	hdmirx_state_probe state_probe={0};
	if(!f||!fixture_init(f)){
		check(false,"allocate IRQ-safe state-lock fixture");
		fixture_free(f);
		free(f);
		return;
	}
	f->rx.streaming=true;
	mmio_write32(f->regs+DMA_STATUS1,LINE_FLAG_INT_EN);
	state_probe.rx=&f->rx;
	hdmirx_state_lock_test_set_hook(hdmirx_state_probe_hook,&state_probe);
	bool normal=irq_enabled()&&hdmirx_dma_irq(0,&f->rx)&&irq_enabled();
	bool normal_masked=state_probe.entered&&state_probe.irq_masked;
	state_probe=(hdmirx_state_probe){.rx=&f->rx};
	mmio_write32(f->regs+DMA_STATUS1,HDMIRX_LOCK_DISABLE_INT);
	bool error=irq_enabled()&&hdmirx_dma_irq(0,&f->rx)&&irq_enabled();
	bool error_masked=state_probe.entered&&state_probe.irq_masked;
	hdmirx_state_lock_test_set_hook(NULL,NULL);
	check(normal&&normal_masked&&error&&error_masked,
		"DMA handler masks IRQs at the receiver state lock");
	fixture_free(f);
	free(f);
}

static int hdmirx_selftest(void){
	passed=failed=0;
	test_media_session();
	test_copy_race(1);
	test_copy_race(1000);
	test_configured_fourcc();
	test_close_signal_race();
	test_no_signal_session();
	test_yuv_layout();
	test_dma_error_submit(false);
	test_dma_error_submit(true);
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
