// SPDX-License-Identifier: GPL-2.0-only
/*
 * Decode sessions end to end, both HFI generations: a media session on the
 * vcodec media device, its slots in shmem, jobs through the ring, the fake
 * firmware decoding and a recording IOMMU. Every buffer the firmware gets
 * must still be mapped when it comes back (dma_after_unmap), and every
 * mapping must be gone once its job completed.
 */
#define TAG "vcodec-dec-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../media/core-internal.h"
#include"../../drivers/media/qcom/vcodec/fakefw.h"
#include"../../drivers/media/qcom/vcodec/bufsize.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen1.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen2.h"

typedef struct gen{
	const char*name;
	const vcodec_soc*soc;
	uint32_t stop;			/* the command whose drop strands the buffers at close */
	uint32_t input,drain;		/* the commands of a DECODE and a DRAIN; gen1 drains with an empty input */
}gen;

static const gen gens[]={
	{"gen2",&vcodec_soc_sm8750,HFI2_CMD_STOP,HFI2_CMD_BUFFER,HFI2_CMD_DRAIN},
	{"gen1",&vcodec_soc_sdm845,HFI1_CMD_SESSION_FLUSH,HFI1_CMD_SESSION_EMPTY_BUFFER,HFI1_CMD_SESSION_EMPTY_BUFFER},
};

static const gen*g;
static unsigned passed,failed;

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s: %s",g->name,what);}}while(0)

#define WIDTH 1920U
#define HEIGHT 1088U
#define FRAME_BYTES 12345U
#define BITSTREAM_SLOTS 4U
#define FRAME_SLOTS 6U

typedef struct harness{
	vcodec_core*core;
	vcodec_fakefw*fw;
	media_session*session;
	file*ring;
	mm_struct*mm;
	uintn_t count_address;
	file*slot[AUX_MEDIA_SLOT_MAX];
	uint64_t user_data;
}harness;

static int step_ok(vcodec_core*core){(void)core;return 0;}
static void step_none(vcodec_core*core){(void)core;}
static int step_hfi_open(vcodec_core*core){return vcodec_hfi_init(core);}
static void step_hfi_close(vcodec_core*core){vcodec_hfi_deinit(core);}

/* The idle collapse runs when a test flushes it. */
static uint64_t hold_idle(vcodec_core*core,uint64_t ms){(void)core;(void)ms;return 3600000;}

/* Power and the PAS boot are not there; the transport and the fake firmware are real. */
static const vcodec_core_steps steps={
	.power_on=step_ok,.power_off=step_none,.firmware_load=step_ok,.firmware_unload=step_none,
	.hfi_open=step_hfi_open,.hfi_close=step_hfi_close,.idle_delay=hold_idle,
};

static bool wait_until(bool(*cond)(harness*h,unsigned n),harness*h,unsigned n){
	for(unsigned i=0;i<3000;i++){
		if(cond(h,n))return true;
		task_msleep(1);
	}
	return cond(h,n);
}

static bool cq_has(harness*h,unsigned n){
	return (uint32_t)(__atomic_load_n(&h->session->hdr->cq_tail,__ATOMIC_ACQUIRE)-
		__atomic_load_n(&h->session->hdr->cq_head,__ATOMIC_ACQUIRE))>=n;
}

static bool maps_at(harness*h,unsigned n){
	return vcodec_fakefw_live_maps(h->fw)==n;
}

static bool pop(harness*h,aux_media_cqe*out){
	media_session*s=h->session;
	uint32_t head=__atomic_load_n(&s->hdr->cq_head,__ATOMIC_ACQUIRE);
	if(head==__atomic_load_n(&s->hdr->cq_tail,__ATOMIC_ACQUIRE))return false;
	*out=*(aux_media_cqe*)((uint8_t*)s->cq+(uint64_t)(head&(s->hdr->cq_entries-1))*AUX_MEDIA_CQE_SIZE);
	__atomic_store_n(&s->hdr->cq_head,head+1,__ATOMIC_RELEASE);
	return true;
}

/*
 * The firmware has n DECODEs and DRAINs since the log was reset. A submit runs on the session's worker, after the
 * doorbell write returned; it gives them in order, so every frame submitted before them was taken too.
 */
static bool fw_sent(harness*h,unsigned n){
	unsigned got=0;
	for(unsigned i=0;i<vcodec_fakefw_count(h->fw);i++){
		const vcodec_fakefw_cmd*cmd=vcodec_fakefw_cmd_at(h->fw,i);
		if(cmd&&(cmd->type==g->drain||(cmd->type==g->input&&(g->soc->hfi==VCODEC_HFI_GEN1||cmd->arg[0]==HFI2_BUFFER_BITSTREAM))))got++;
	}
	return got>=n;
}

/* A frame given since the log was reset: gen1 queues it, gen2 parks it mapped, the n-th mapping. */
static bool frame_taken(harness*h,unsigned n){
	if(g->soc->hfi!=VCODEC_HFI_GEN1)return vcodec_fakefw_live_maps(h->fw)>=n;
	for(unsigned i=0;i<vcodec_fakefw_count(h->fw);i++){
		const vcodec_fakefw_cmd*cmd=vcodec_fakefw_cmd_at(h->fw,i);
		if(cmd&&cmd->type==HFI1_CMD_SESSION_FILL_BUFFER)return true;
	}
	return false;
}

static bool session_failed(harness*h,unsigned n){
	(void)n;
	return __atomic_load_n(&h->session->state,__ATOMIC_ACQUIRE)==MEDIA_SESSION_FAILED;
}

/* All CQEs now in the ring, n at least, as an array; returns how many. */
static unsigned reap(harness*h,aux_media_cqe*out,unsigned max,unsigned n){
	unsigned got=0;
	wait_until(cq_has,h,n);
	while(got<max&&pop(h,&out[got]))got++;
	return got;
}

static const aux_media_cqe*by_user(const aux_media_cqe*c,unsigned n,uint64_t user){
	for(unsigned i=0;i<n;i++)if(c[i].user_data==user&&!(c[i].flags&AUX_CQE_EVENT))return &c[i];
	return NULL;
}

static const aux_media_cqe*event(const aux_media_cqe*c,unsigned n,uint32_t code){
	for(unsigned i=0;i<n;i++)if(c[i].flags&AUX_CQE_EVENT&&AUX_MEDIA_EVENT_CODE(c[i].pts_or_event)==code)return &c[i];
	return NULL;
}

static int call(harness*h,const char*method,ipcbus_writer*w){
	static uint8_t reply[512];
	const void*data;
	size_t len=0;
	int status=0,r=ipcbus_writer_finish(w,&data,&len);
	if(!r)r=ipcbus_kconn_call(NULL,h->session->path,method,data,len,reply,sizeof(reply),&len,&status,0);
	ipcbus_writer_fini(w);
	return r?r:status<0?-status:status;
}

static int configure(harness*h){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,(int64_t)h->session->generation);
	ipcbus_write_map_end(&w);
	return call(h,"Configure",&w);
}

static int flush(harness*h){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	return call(h,"Flush",&w);
}

static int register_slot(harness*h,uint16_t index,size_t size){
	static uint8_t reply[256];
	ipcbus_writer w;
	const void*data;
	size_t len=0,handles=0;
	ipcbus_khandle out[1];
	int status=0,r;
	file*f=NULL;
	if((r=shmem_file_create("vcodec-test-slot",size,FILE_READ|FILE_WRITE,&f)))return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"slots");
	ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"index");ipcbus_write_int(&w,index);
	ipcbus_write_key(&w,"role");ipcbus_write_string(&w,index<AUX_MEDIA_BITSTREAM_SLOTS?"bitstream":"frame");
	ipcbus_write_key(&w,"fd");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"size");ipcbus_write_int(&w,(int64_t)size);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,h->session->path,"RegisterBuffers",data,len,&f,1,reply,sizeof(reply),&len,
		&status,0,out,1,&handles);
	ipcbus_writer_fini(&w);
	h->slot[index]=f;
	return r?r:status<0?-status:status;
}

static int submit(harness*h,uint8_t opcode,uint16_t slot,uint32_t bytes,uint64_t pts,uint64_t*user){
	media_session*s=h->session;
	uint32_t tail=__atomic_load_n(&s->hdr->sq_tail,__ATOMIC_ACQUIRE),one=1;
	aux_media_sqe sqe={.opcode=opcode,.nr_slots=slot==AUX_MEDIA_SLOT_NONE?0:1,.user_data=++h->user_data,.pts=pts,
		.generation=(uint32_t)s->generation,.bytes=bytes,.slots={slot}};
	size_t writes=0;
	*user=sqe.user_data;
	memcpy((uint8_t*)s->sq+(uint64_t)(tail&(s->hdr->sq_entries-1))*AUX_MEDIA_SQE_SIZE,&sqe,sizeof(sqe));
	__atomic_store_n(&s->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	if(mm_copy_to_user(h->mm,h->count_address,&one,sizeof(one)))return EFAULT;
	return file_write_user(h->ring,h->mm,h->count_address,sizeof(one),&writes);
}

static uint32_t bitstream_bytes(void){
	vcodec_dec_geom geom={.codec=VCODEC_CODEC_HEVC,.width=WIDTH,.height=HEIGHT};
	if(g->soc->hfi==VCODEC_HFI_GEN1)return vcodec_gen1_bitstream_size(WIDTH,HEIGHT);
	return vcodec_gen2_bitstream_size(&geom,g->soc->max_mbpf);
}

/* A frame slot: the layout's size, and on gen1 the page more the fake firmware asks for OUTPUT2 (review M7). */
static uint32_t frame_bytes(uint32_t w,uint32_t h){
	return vcodec_frame_layout_of(g->soc->hfi,VCODEC_COLOR_NV12,w,h).size+(g->soc->hfi==VCODEC_HFI_GEN1?4096U:0U);
}

static const char*harness_fourcc="NV12";

/* A session on the harness's media device, its ring mapped and its slots registered. */
static bool new_session(harness*h,uint32_t width,uint32_t height){
	static uint8_t reply[1024];
	char path[64];
	ipcbus_writer w;
	const void*data;
	size_t len=0,handles=0;
	ipcbus_khandle out[1];
	int status=0,r;
	snprintf(path,sizeof(path),"/kernel/media/%s",h->core->media_name);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"codec");ipcbus_write_string(&w,"hevc");
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,"decode");
	ipcbus_write_key(&w,"width");ipcbus_write_int(&w,width);
	ipcbus_write_key(&w,"height");ipcbus_write_int(&w,height);
	ipcbus_write_key(&w,"raw_fourcc");ipcbus_write_string(&w,harness_fourcc);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,path,"CreateSession",data,len,NULL,0,reply,sizeof(reply),&len,&status,0,
		out,1,&handles);
	ipcbus_writer_fini(&w);
	if(r||status||handles!=1||!out[0].file)return false;
	h->ring=out[0].file;
	for(media_session*s=h->core->media->sessions;s;s=s->next)if(s->ring==h->ring)h->session=s;
	if(!h->session||!(h->mm=mm_new()))return false;
	h->count_address=0x54000000U+(uintn_t)round_up(h->session->ring_size,PAGE_SIZE)+PAGE_SIZE;
	if(mm_map_area(h->mm,h->count_address,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,NULL,0))return false;
	for(uint16_t i=0;i<BITSTREAM_SLOTS;i++)if(register_slot(h,i,bitstream_bytes()))return false;
	for(uint16_t i=0;i<FRAME_SLOTS;i++)
		if(register_slot(h,(uint16_t)(AUX_MEDIA_BITSTREAM_SLOTS+i),frame_bytes(WIDTH,HEIGHT)))return false;
	return true;
}

static bool open_harness(harness*h,uint32_t width,uint32_t height){
	memset(h,0,sizeof(*h));
	if(!(h->core=calloc(1,sizeof(*h->core))))return false;
	h->core->soc=g->soc;
	if(!(h->fw=vcodec_fakefw_create(h->core)))return false;
	h->core->steps=&steps;
	h->core->hfi.timeout_ms=300;
	vcodec_fakefw_decoder(h->fw,WIDTH,HEIGHT,FRAME_BYTES);
	if(vcodec_core_start(h->core)||!h->core->media)return false;
	return new_session(h,width,height);
}

/* The session closed and everything of it let go; the core and the fake firmware stay. */
static void drop_session(harness*h){
	if(h->session)media_session_close(h->session);
	h->session=NULL;
	if(h->ring)file_unref(h->ring);
	h->ring=NULL;
	for(unsigned i=0;i<AUX_MEDIA_SLOT_MAX;i++)if(h->slot[i])file_unref(h->slot[i]);
	memset(h->slot,0,sizeof(h->slot));
	if(h->mm)mm_unref(h->mm);
	h->mm=NULL;
}

static void close_harness(harness*h){
	drop_session(h);
	if(h->core){
		vcodec_core_stop(h->core);
		vcodec_media_down(h->core);
	}
	if(h->fw)vcodec_fakefw_destroy(h->fw);
	free(h->core);
}

#define FRAME(i) ((uint16_t)(AUX_MEDIA_BITSTREAM_SLOTS+(i)))

/* configure -> frames given -> bitstreams decoded -> frames back -> drain -> EOS -> close. */
static void session_tests(void){
	harness h;
	aux_media_cqe c[32];
	uint64_t dec[3],frame[4],drain;
	const aux_media_cqe*e;
	vcodec_fakefw_stats st;
	unsigned n;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session on the media device");close_harness(&h);return;}
	CHECK(!configure(&h)&&h.session->state==MEDIA_SESSION_RUNNING&&h.session->format.width==WIDTH&&
		h.session->format.raw_min_buffers>=4,"Configure opens the HFI session and publishes the format");
	/* The count_min of the fake HFI 4xx firmware's OUTPUT2 requirement. */
	CHECK(g->soc->hfi!=VCODEC_HFI_GEN1||h.session->format.raw_min_buffers==5,"the firmware's minimum frame count");
	for(unsigned i=0;i<4;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&frame[i]);
	for(unsigned i=0;i<3;i++)submit(&h,AUX_MEDIA_OP_DECODE,(uint16_t)i,1000,1000*(i+1),&dec[i]);
	n=reap(&h,c,ARRAY_SIZE(c),6);
	CHECK(n==6,"three bitstreams and three frames come back");
	for(unsigned i=0;i<3;i++)CHECK((e=by_user(c,n,dec[i]))&&!e->result,"a bitstream is consumed");
	CHECK((e=by_user(c,n,frame[0]))&&!e->result&&(e->flags&AUX_CQE_FRAME)&&(e->flags&AUX_CQE_KEYFRAME)&&
		e->pts_or_event==1000&&e->aux32==FRAME_BYTES&&e->slot==FRAME(0),"the first frame is a key frame with its pts");
	CHECK((e=by_user(c,n,frame[2]))&&!e->result&&!(e->flags&AUX_CQE_KEYFRAME)&&e->pts_or_event==3000,
		"later frames keep their own pts");
	CHECK(!by_user(c,n,frame[3]),"the fourth frame waits for a picture");
	CHECK(wait_until(maps_at,&h,h.core->hfi.sessions?h.core->hfi.sessions->nibuf+1U:1U),
		"only the waiting frame and the internal buffers stay mapped");
	{
		vcodec_inst*in=h.core->hfi.sessions;
		unsigned dpb=0;
		for(unsigned i=0;in&&i<in->nibuf;i++)if(in->ibuf[i].kind==VCODEC_BUF_DPB&&in->ibuf[i].queued)dpb++;
		CHECK(dpb>=4,"the DPB the firmware asked for is queued");
	}
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,0,&drain);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(n==2&&(e=by_user(c,n,frame[3]))&&(e->flags&AUX_CQE_EOS)&&!(e->flags&AUX_CQE_FRAME),
		"the drain hands the waiting frame back empty, as the last");
	CHECK((e=by_user(c,n,drain))&&!e->result&&(e->flags&AUX_CQE_EOS),"and the DRAIN job completes with EOS");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(st.maps_read_only==3&&st.maps_write_only==4,"bitstreams mapped read only, frames writable only");
	CHECK(st.frames==3&&!st.dma_after_unmap&&!st.bad_unmaps&&!st.bad_commands,
		"no buffer came back unmapped, every unmap matched a map, every command checked");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0),"closing the session frees the internal buffers too");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(st.allocs==st.frees&&!h.core->zombies,"no buffer outlives its session");
	close_harness(&h);
}

/* Review item 4: a slot smaller than the firmware may touch is refused, unmapped. */
static void small_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t dec,frame;
	unsigned n,maps;
	const aux_media_cqe*e;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for small slots");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	maps=vcodec_fakefw_live_maps(h.fw);
	CHECK(!register_slot(&h,10,4096)&&!register_slot(&h,FRAME(10),frame_bytes(WIDTH,HEIGHT)-4096),"register small slots");
	submit(&h,AUX_MEDIA_OP_DECODE,10,100,1,&dec);
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(10),0,0,&frame);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(n==2&&(e=by_user(c,n,dec))&&e->result==-EINVAL,"a bitstream slot under the firmware's size is EINVAL");
	CHECK((e=by_user(c,n,frame))&&e->result==-EINVAL,"a frame slot under the frame size is EINVAL");
	CHECK(vcodec_fakefw_live_maps(h.fw)==maps,"and neither stays mapped");
	close_harness(&h);
}

/* A new size mid-stream: frames back, a source change, Configure, then the new size. */
static void drc_tests(void){
	harness h;
	aux_media_cqe c[32];
	uint64_t dec[2],frame[4],later;
	const aux_media_cqe*e;
	uint32_t generation;
	unsigned n;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for a size change");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	for(unsigned i=0;i<3;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&frame[i]);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&dec[0]);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(n==2&&(e=by_user(c,n,frame[0]))&&(e->flags&AUX_CQE_FRAME),"a frame at the first size");
	generation=(uint32_t)h.session->generation;
	vcodec_fakefw_stream(h.fw,1280,720);
	submit(&h,AUX_MEDIA_OP_DECODE,1,1000,2000,&dec[1]);
	n=reap(&h,c,ARRAY_SIZE(c),3);
	CHECK((e=event(c,n,AUX_MEDIA_EVENT_SOURCE_CHANGE))&&h.session->state==MEDIA_SESSION_RECONFIG&&
		h.session->format.width==1280&&h.session->format.height==720&&h.session->generation==generation+1U,
		"the change reaches the client as a source change with the new size");
	CHECK((e=by_user(c,n,frame[1]))&&e->result==-ECANCELED&&(e=by_user(c,n,frame[2]))&&e->result==-ECANCELED,
		"the frames given at the old size come back unused");
	CHECK(!vcodec_fakefw_get_stats(h.fw).internal_releases,"the buffers stay until Configure");
	CHECK(!configure(&h)&&h.session->state==MEDIA_SESSION_RUNNING,"Configure takes the new size");
	CHECK(vcodec_fakefw_get_stats(h.fw).internal_releases,"the buffers sized for the old stream are replaced");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(3),0,0,&later);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,dec[1]))&&!e->result,"the bitstream that changed the size is decoded after it");
	CHECK((e=by_user(c,n,later))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==2000,"into a frame of the new size");
	CHECK(!vcodec_fakefw_get_stats(h.fw).dma_after_unmap&&!vcodec_fakefw_get_stats(h.fw).bad_unmaps,"no DMA after an unmap");
	close_harness(&h);
}

/* A firmware asking for more than the host allows: a size which would round up to nothing, then a count. */
static void bad_requirement_tests(void){
	static const uint32_t bad[][2]={{0xfffff001U,1},{0x20000,1000}};
	if(g->soc->hfi!=VCODEC_HFI_GEN1)return;
	for(unsigned i=0;i<ARRAY_SIZE(bad);i++){
		harness h;
		if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for a bad requirement");close_harness(&h);return;}
		vcodec_fakefw_scratch(h.fw,bad[i][0],bad[i][1]);
		CHECK(configure(&h)==EPROTO,"a buffer requirement out of bounds is refused");
		vcodec_fakefw_scratch(h.fw,0,0);
		CHECK(configure(&h),"and the session which could not start stays unusable");
		close_harness(&h);
		if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open another session");close_harness(&h);return;}
		CHECK(!configure(&h),"a new session with a usual requirement works");
		close_harness(&h);
	}
}

/* The largest size the table publishes: the host's own buffers are larger than any bound on the firmware's. */
static void largest_size_tests(void){
	harness h;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,8192,8192)){CHECK(false,"open a session of the largest size");close_harness(&h);return;}
	CHECK(!configure(&h),"Configure takes the largest published size");
	close_harness(&h);
}

/* An input buffer coming back while a release is awaited is not that release. */
static void lost_release_tests(void){
	harness h;
	aux_media_cqe c[32];
	uint64_t dec[2],frame;
	unsigned n;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to lose a release");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&dec[0]);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(n==2,"a frame at the first size");
	vcodec_fakefw_stream(h.fw,1280,720);
	submit(&h,AUX_MEDIA_OP_DECODE,1,1000,2000,&dec[1]);
	(void)reap(&h,c,ARRAY_SIZE(c),1);
	h.core->hfi.timeout_ms=200;
	vcodec_fakefw_lose_release(h.fw,true);
	CHECK(configure(&h),"Configure fails when a release is not answered");
	CHECK(!vcodec_fakefw_get_stats(h.fw).early_frees,"the firmware's buffer is kept");
	h.core->hfi.timeout_ms=0;
	vcodec_fakefw_lose_release(h.fw,false);
	close_harness(&h);
}

/* Flush: every buffer back from the firmware first, then the jobs are cancelled; decoding goes on. */
static void flush_tests(void){
	harness h;
	aux_media_cqe c[32];
	uint64_t dec[2],frame[2],again,frame2;
	const aux_media_cqe*e;
	unsigned n;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to flush");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&frame[i]);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_DECODE,(uint16_t)i,1000,1000*(i+1),&dec[i]);
	CHECK(wait_until(fw_sent,&h,2),"the firmware has both DECODEs");
	CHECK(!cq_has(&h,1)&&vcodec_fakefw_live_maps(h.fw)>=4,"a stalled firmware holds every buffer, still mapped");
	vcodec_fakefw_hold(h.fw,false);
	CHECK(!flush(&h),"Flush");
	n=reap(&h,c,ARRAY_SIZE(c),4);
	CHECK(n==4&&(e=by_user(c,n,frame[0]))&&e->result==-ECANCELED&&(e=by_user(c,n,dec[1])),
		"the flushed jobs complete once the firmware let go of them");
	CHECK(!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"none was unmapped while the firmware had it");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(2),0,0,&frame2);
	submit(&h,AUX_MEDIA_OP_DECODE,2,1000,5000,&again);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,frame2))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==5000,"decoding goes on after a flush");
	close_harness(&h);
}

/*
 * The worker takes SQEs in order, so a parameter job's completion says every submit before it has returned;
 * it is the only completion, or one of those ran out of turn.
 */
static bool only_barrier(harness*h){
	aux_media_cqe c[8];
	uint64_t user;
	submit(h,AUX_MEDIA_OP_SET_PARAMS,AUX_MEDIA_SLOT_NONE,0,0,&user);
	return reap(h,c,ARRAY_SIZE(c),1)==1&&c[0].user_data==user&&!(c[0].flags&AUX_CQE_EVENT)&&!c[0].result;
}

/*
 * Gen2: a DECODE queued while a drain runs waits in the host and goes after
 * it, behind the RESUME of the frames' port the drain paused (Linux iris);
 * a flush ends one still waiting, once.
 */
static void drain_defer_tests(void){
	harness h;
	aux_media_cqe c[16];
	uint64_t dec[4],frame[2],drain;
	const aux_media_cqe*e;
	vcodec_fakefw_stats st;
	int d_at=-1,r_at=-1,b_at=-1;
	unsigned n;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to drain");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	/* A picture with no frame to go to: the DRAIN waits for one. */
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&dec[0]);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&by_user(c,n,dec[0]),"the bitstream is consumed");
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,0,&drain);
	submit(&h,AUX_MEDIA_OP_DECODE,1,1000,2000,&dec[1]);
	CHECK(only_barrier(&h)&&!vcodec_fakefw_get_stats(h.fw).input_mid_drain,"a DECODE during a drain waits in the host");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame[0]);
	n=reap(&h,c,ARRAY_SIZE(c),3);
	CHECK((e=by_user(c,n,frame[0]))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==1000&&(e=by_user(c,n,drain))&&!e->result&&
		(e->flags&AUX_CQE_EOS),"the drain ends with the picture before it");
	CHECK((e=by_user(c,n,dec[1]))&&!e->result,"then the waiting bitstream goes");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(1),0,0,&frame[1]);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK((e=by_user(c,n,frame[1]))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==2000,"and decodes");
	for(unsigned i=0;i<vcodec_fakefw_count(h.fw);i++){
		const vcodec_fakefw_cmd*cmd=vcodec_fakefw_cmd_at(h.fw,i);
		if(!cmd)continue;
		if(cmd->type==HFI2_CMD_DRAIN&&d_at<0)d_at=(int)i;
		if(cmd->type==HFI2_CMD_RESUME&&cmd->arg[0]==HFI2_CMD_DRAIN)r_at=r_at<0&&cmd->port==HFI2_PORT_RAW?(int)i:INT32_MAX;
		if(cmd->type==HFI2_CMD_BUFFER&&cmd->arg[0]==HFI2_BUFFER_BITSTREAM&&b_at<0)b_at=(int)i;
	}
	CHECK(d_at>=0&&r_at>d_at&&r_at!=INT32_MAX&&b_at>r_at,"after the drain: one RESUME of the frames' port, then the bitstream");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(!st.input_mid_drain&&!st.bad_resume&&!st.bad_commands,"no input reached a draining firmware, no stray RESUME");
	submit(&h,AUX_MEDIA_OP_DECODE,2,1000,3000,&dec[2]);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,0,&drain);
	submit(&h,AUX_MEDIA_OP_DECODE,3,1000,4000,&dec[3]);
	CHECK(only_barrier(&h),"a DECODE waits for the drain");
	CHECK(!flush(&h),"Flush");
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,dec[3]))&&e->result==-ECANCELED&&(e=by_user(c,n,drain))&&e->result==-ECANCELED,
		"a flush ends the waiting DECODE and the DRAIN, once");
	media_session_close(h.session);
	h.session=NULL;
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(wait_until(maps_at,&h,0)&&!st.dma_after_unmap&&!st.bad_unmaps,"everything is unmapped once");
	close_harness(&h);
}

/* Review item 5: the owner dies while the firmware holds buffers. */
static void owner_death_tests(bool stuck){
	harness h;
	uint64_t user;
	unsigned held;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for owner death");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&user);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_DECODE,(uint16_t)i,1000,1000,&user);
	CHECK(wait_until(fw_sent,&h,2),"the firmware has both DECODEs");
	held=vcodec_fakefw_live_maps(h.fw);
	CHECK(held>=4,"the firmware holds four user buffers");
	if(stuck){
		h.core->hfi.timeout_ms=50;
		vcodec_fakefw_expect(h.fw,g->stop,VCODEC_FAKEFW_DROP,2);
		/* Hold the system error's teardown back, to look at the zombie before the halt. */
		mutex_lock(&h.core->lock);
	}
	/* What a dead owner's bus watch does. */
	media_session_close(h.session);
	h.session=NULL;
	if(!stuck){
		CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies,"the close takes every buffer back, then unmaps");
	}else{
		CHECK(h.core->zombies&&vcodec_fakefw_live_maps(h.fw)>=4&&h.core->state==VCODEC_CORE_RECOVERING,
			"a firmware that keeps them past its stop is a system error; the buffers stay mapped");
		mutex_unlock(&h.core->lock);
		flush_work(&h.core->fail_work);
		flush_delayed_work(&h.core->recover_work);
		CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies&&h.core->state==VCODEC_CORE_ON,
			"once the VPU is halted they are unmapped, and the core recovers");
	}
	CHECK(!vcodec_fakefw_get_stats(h.fw).dma_after_unmap&&!vcodec_fakefw_get_stats(h.fw).bad_unmaps,
		"the firmware never had an unmapped buffer");
	close_harness(&h);
}

/* A watchdog mid-session: the session fails at once, its buffers wait for the halt. */
static void sys_error_tests(void){
	harness h;
	aux_media_cqe c[16];
	uint64_t frame,user,drain;
	const aux_media_cqe*e;
	unsigned n;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for a system error");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,0,&drain);
	CHECK(wait_until(fw_sent,&h,2),"the firmware has the DECODE and the DRAIN");
	mutex_lock(&h.core->lock);
	vcodec_fakefw_irq(h.fw,VCODEC_IRQ_WATCHDOG);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(event(c,n,AUX_MEDIA_EVENT_ERROR)&&h.session->state==MEDIA_SESSION_FAILED&&h.core->state==VCODEC_CORE_RECOVERING,
		"the session fails with the core");
	/* Review M1: the DRAIN does not wait for the halt, nor for close. */
	CHECK((e=by_user(c,n,drain))&&e->result==-ECANCELED,"the DRAIN in flight ends at once, cancelled");
	CHECK(!by_user(c,n,user)&&vcodec_fakefw_live_maps(h.fw)>=2,"the held buffers are neither completed nor unmapped");
	mutex_unlock(&h.core->lock);
	flush_work(&h.core->fail_work);
	/* The work completes them one at a time: both are waited for. */
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,frame))&&e->result==-ESHUTDOWN&&(e=by_user(c,n,user))&&e->result==-ESHUTDOWN&&!by_user(c,n,drain),
		"after the halt they complete with ESHUTDOWN, the DRAIN not again");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0)&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"and everything is unmapped");
	close_harness(&h);
}

/* A handoff in the middle of a decode: nothing of the VPU's is left mapped, and only online starts it again. */
static void handoff_tests(void){
	harness h;
	uint64_t user;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for a handoff");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&user);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	task_msleep(20);
	vcodec_core_offline(h.core);
	CHECK(!h.core->live&&h.core->state==VCODEC_CORE_OFF,"offline halts the VPU");
	/* by the session's own work, soon after */
	CHECK(wait_until(session_failed,&h,0),"and fails the session");
	CHECK(vcodec_core_start(h.core)==ESHUTDOWN&&!h.core->live,"no start while offline");
	drop_session(&h);
	CHECK(wait_until(maps_at,&h,0)&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,
		"what the session still mapped goes with it");
	vcodec_fakefw_hold(h.fw,false);
	vcodec_core_online(h.core);
	CHECK(!vcodec_core_start(h.core)&&h.core->live&&h.core->state==VCODEC_CORE_ON,"an abandoned handoff lets it start again");
	close_harness(&h);
}

/* Review M4: a P010 output is programmed with its byte stride. */
static void p010_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t dec;
	vcodec_frame_layout l=vcodec_frame_layout_of(g->soc->hfi,VCODEC_COLOR_P010,WIDTH,HEIGHT);
	bool found=false;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	harness_fourcc="P010";
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a P010 session");harness_fourcc="NV12";close_harness(&h);return;}
	harness_fourcc="NV12";
	CHECK(!configure(&h),"configure P010");
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&dec);
	reap(&h,c,ARRAY_SIZE(c),1);
	for(unsigned i=0;i<vcodec_fakefw_count(h.fw);i++){
		const vcodec_fakefw_cmd*cmd=vcodec_fakefw_cmd_at(h.fw,i);
		if(cmd&&cmd->type==HFI2_PROP_LINEAR_STRIDE_SCANLINE)found=cmd->arg[0]==(l.stride<<16|l.scanlines);
	}
	CHECK(found&&l.stride==round_up(WIDTH*2U,256U),"the stride sent is the P010 frame's bytes per line");
	close_harness(&h);
}

/* Review M5, M2: a buffer that is not the one queued under its tag stops the firmware, not the job. */
static void bad_buffer_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t frame;
	uint32_t msg[64];
	unsigned maps;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for a bad buffer");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	maps=vcodec_fakefw_live_maps(h.fw);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame);
	CHECK(wait_until(frame_taken,&h,maps+1U),"the session has the frame");
	mutex_lock(&h.core->lock);
	memset(msg,0,sizeof(msg));
	if(g->soc->hfi==VCODEC_HFI_GEN2){
		hfi2_buffer b={.type=HFI2_BUFFER_RAW,.index=1,.base_address=0x7fff0000U,.data_size=FRAME_BYTES};
		if(hfi2_begin(msg,sizeof(msg),h.core->hfi.sessions->session_id,77)||
		   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_BUFFER,.payload_info=HFI2_PAYLOAD_STRUCTURE,
			.port=HFI2_PORT_RAW,.flags=HFI2_FW_SUCCESS},&b,sizeof(b)))CHECK(false,"build a stray buffer");
	}else{
		msg[0]=100;msg[1]=HFI1_MSG_SESSION_FILL_BUFFER;msg[2]=h.core->hfi.sessions->session_id;msg[3]=1;
		msg[13]=FRAME_BYTES;msg[21]=1;msg[23]=0x7fff0000U;
	}
	if(vcodec_fakefw_push(h.fw,msg,msg[0],true))CHECK(false,"push a stray buffer");
	/* The push queued the HFI worker: once it has run, the whole system error has. */
	flush_work(&h.core->hfi.work);
	CHECK(h.core->sys_errors==1&&h.core->hfi.error==EPROTO&&!cq_has(&h,2),
		"a known tag with another buffer's address is a system error; the job is not completed");
	CHECK(vcodec_fakefw_live_maps(h.fw)>=1,"and its slot stays mapped until the halt");
	mutex_unlock(&h.core->lock);
	flush_work(&h.core->fail_work);
	reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"nothing was unmapped while the firmware had it");
	close_harness(&h);
}

/* Review M3: a stop that failed leaves the internal buffers the firmware's until the halt. */
static void internal_halt_tests(void){
	harness h;
	vcodec_fakefw_stats st;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session for a failed stop");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	h.core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(h.fw,HFI2_CMD_STOP,VCODEC_FAKEFW_DROP,2);
	mutex_lock(&h.core->lock);
	flush(&h);
	media_session_close(h.session);
	h.session=NULL;
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(st.allocs>st.frees&&h.core->zombies,"after the failed stop and the close the internal buffers are still allocated");
	mutex_unlock(&h.core->lock);
	flush_work(&h.core->fail_work);
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(st.allocs==st.frees&&!h.core->zombies,"the halt frees them");
	close_harness(&h);
}

/* Review M6: Configure holds to the capability row; the advertised slot size fits its largest frame. */
static void geometry_tests(void){
	media_caps rows[16];
	size_t n=vcodec_caps_export(g->soc,rows,ARRAY_SIZE(rows));
	harness h;
	uint32_t max=0;
	for(size_t i=0;i<n;i++)if(!strcmp(rows[i].codec,"hevc")&&!strcmp(rows[i].direction,"decode"))max=rows[i].width.max;
	if(!max){CHECK(false,"find the HEVC decode row");return;}
	if(!open_harness(&h,max+2U,HEIGHT)){CHECK(false,"open an oversized session");close_harness(&h);return;}
	CHECK(configure(&h)==EINVAL,"a width past the row's maximum is refused");
	close_harness(&h);
}

/* Review M2: the job entries were only ever touched with jobs_lock held (job_at() counts the others). */
extern unsigned vcodec_test_jobs_unlocked;
extern void(*vcodec_test_submit_hook)(vcodec_inst*inst);
extern void vcodec_test_complete_done(vcodec_inst*inst);

static harness*hook_harness;
static uint64_t hook_user;
static bool hook_ran;

/* Completions of one job in the ring, without taking them. */
static unsigned cq_count(harness*h,uint64_t user){
	media_session*s=h->session;
	uint32_t head=__atomic_load_n(&s->hdr->cq_head,__ATOMIC_ACQUIRE),tail=__atomic_load_n(&s->hdr->cq_tail,__ATOMIC_ACQUIRE);
	unsigned n=0;
	for(uint32_t i=head;i!=tail;i++){
		const aux_media_cqe*c=(const aux_media_cqe*)((uint8_t*)s->cq+(uint64_t)(i&(s->hdr->cq_entries-1))*AUX_MEDIA_CQE_SIZE);
		if(c->user_data==user&&!(c->flags&AUX_CQE_EVENT))n++;
	}
	return n;
}

/* In the submit, its entry mapped and not given: a watchdog, the VPU halted, the work's completions. */
static void halt_in_submit(vcodec_inst*inst){
	vcodec_test_submit_hook=NULL;
	vcodec_hfi_sys_error(inst->core,ETIMEDOUT);
	flush_work(&inst->core->fail_work);
	/* The work itself waits for the control lock the submit holds; another CPU's would not. */
	vcodec_test_complete_done(inst);
	/* Checked here: a job completed now is completed again by its submit, after it was freed. */
	hook_ran=true;
	CHECK(!cq_count(hook_harness,hook_user),"the halt and the work leave a job its submit owns alone");
}

/*
 * Review M2: a halt never ends an entry its submit still owns; the job completes once, unmapped. A frame the
 * submit parks after the halt ends too.
 */
static void owned_halt_tests(uint8_t opcode,uint16_t slot,uint32_t bytes){
	harness h;
	aux_media_cqe c[8];
	unsigned n,once=0;
	vcodec_fakefw_stats st;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to halt in a submit");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	hook_harness=&h;
	hook_ran=false;
	vcodec_test_submit_hook=halt_in_submit;
	submit(&h,opcode,slot,bytes,1000,&hook_user);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	vcodec_test_submit_hook=NULL;
	for(unsigned i=0;i<n;i++)if(c[i].user_data==hook_user&&!(c[i].flags&AUX_CQE_EVENT))once++;
	CHECK(hook_ran,"the halt came while the submit owned its entry");
	CHECK(once==1&&by_user(c,n,hook_user)->result<0,"the submit ends it, completed once with an error");
	media_session_close(h.session);
	h.session=NULL;
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(wait_until(maps_at,&h,0)&&!st.dma_after_unmap&&!st.bad_unmaps,"its slot is unmapped once");
	close_harness(&h);
}

/* In the submit: a watchdog, and the core is up again before the submit sends anything. */
static void recover_in_submit(vcodec_inst*inst){
	vcodec_test_submit_hook=NULL;
	vcodec_hfi_sys_error(inst->core,ETIMEDOUT);
	flush_work(&inst->core->fail_work);
	flush_delayed_work(&inst->core->recover_work);
	vcodec_fakefw_reset_log(hook_harness->fw);
	hook_ran=true;
}

/* A submit that spans the recovery gives the new firmware nothing of its dead session. */
static void stale_submit_tests(void){
	harness h;
	aux_media_cqe c[8];
	const aux_media_cqe*e;
	unsigned n;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to recover in a submit");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	hook_harness=&h;
	hook_ran=false;
	vcodec_test_submit_hook=recover_in_submit;
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&hook_user);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	vcodec_test_submit_hook=NULL;
	CHECK(hook_ran&&h.core->state==VCODEC_CORE_ON,"the core recovered while the submit ran");
	CHECK((e=by_user(c,n,hook_user))&&e->result==-ESHUTDOWN,"its job ends with ESHUTDOWN");
	CHECK(!vcodec_fakefw_count(h.fw),"the recovered firmware hears nothing of the dead session");
	close_harness(&h);
}

extern void(*vcodec_test_work_hook)(media_session*session,bool completed);
static media_session*work_session;
static unsigned work_refs;
static bool work_held,work_checked;
static completion work_release;

/* Holds the first work of a close at its start, then looks at the session it goes on to use. */
static void hold_work(media_session*session,bool completed){
	if(!completed){
		if(!__atomic_exchange_n(&work_held,true,__ATOMIC_ACQ_REL))(void)wait_for_completion_timeout(&work_release,5000);
	}else if(__atomic_load_n(&work_held,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&work_checked,__ATOMIC_ACQUIRE)){
		work_session=session;
		work_refs=session?__atomic_load_n(&session->refs,__ATOMIC_ACQUIRE):0;
		__atomic_store_n(&work_checked,true,__ATOMIC_RELEASE);
	}
}

/*
 * A zombie's close returns with its work still to run. The test holds the session, so the work's use of it is seen
 * without a use after free: it must have a reference of its own, also once it has completed the last jobs.
 */
static void work_after_close_tests(bool held_jobs){
	harness h;
	media_session*session;
	aux_media_cqe c[8];
	uint64_t user;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to close under its work");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	/* The internal buffers go to the firmware with the first picture. */
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	CHECK(reap(&h,c,ARRAY_SIZE(c),1)==1,"the bitstream is consumed");
	vcodec_fakefw_hold(h.fw,true);
	if(held_jobs){
		vcodec_fakefw_reset_log(h.fw);
		for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&user);
		submit(&h,AUX_MEDIA_OP_DECODE,1,1000,2000,&user);
		CHECK(wait_until(fw_sent,&h,1),"the firmware holds user buffers");
	}
	task_msleep(50);
	h.core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(h.fw,g->stop,VCODEC_FAKEFW_DROP,2);
	mutex_lock(&h.core->lock);
	session=h.session;
	media_session_get(session);
	completion_init(&work_release,"vcodec-work");
	work_held=work_checked=false;
	work_session=NULL;
	/* The harness's ring reference would keep one of the session's: the count below is the test's and the work's. */
	file_unref(h.ring);
	h.ring=NULL;
	vcodec_test_work_hook=hold_work;
	media_session_close(session);
	h.session=NULL;
	CHECK(h.core->zombies,"the close leaves a zombie");
	mutex_unlock(&h.core->lock);
	/* The halt takes the zombie and waits for the work before it ends the jobs. */
	for(unsigned i=0;i<1000U&&h.core->zombies;i++)task_msleep(1);
	task_msleep(50);
	complete(&work_release);
	for(unsigned i=0;i<1000U&&!__atomic_load_n(&work_checked,__ATOMIC_ACQUIRE);i++)task_msleep(1);
	vcodec_test_work_hook=NULL;
	CHECK(work_checked&&(!work_session||work_refs>=2U),"the work uses no session it holds no reference to");
	flush_work(&h.core->fail_work);
	media_session_put(session);
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies,"the halt ends the zombie");
	close_harness(&h);
}

extern void(*vcodec_test_close_hook)(vcodec_inst*inst);
static bool close_hook_ran;

/* In the close, detached and not yet a zombie: the system error's teardown halts the VPU now. */
static void halt_in_close(vcodec_inst*inst){
	vcodec_test_close_hook=NULL;
	close_hook_ran=true;
	mutex_unlock(&inst->core->lock);
	flush_work(&inst->core->fail_work);
}

/* Review r3 M1: a halt between a close's detach and its zombie still ends the jobs the firmware held. */
static void close_halt_tests(void){
	harness h;
	uint64_t user;
	vcodec_fakefw_stats st;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to halt in its close");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&user);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	CHECK(wait_until(fw_sent,&h,1)&&vcodec_fakefw_live_maps(h.fw)>=3,"the firmware holds three user buffers");
	h.core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(h.fw,g->stop,VCODEC_FAKEFW_DROP,2);
	/* The stop times out into a system error; its teardown waits for the hook. */
	mutex_lock(&h.core->lock);
	close_hook_ran=false;
	vcodec_test_close_hook=halt_in_close;
	media_session_close(h.session);
	h.session=NULL;
	vcodec_test_close_hook=NULL;
	if(!close_hook_ran)mutex_unlock(&h.core->lock);
	CHECK(close_hook_ran,"the halt came between the detach and the zombie");
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies,"the close ends its held jobs itself, waiting for no later halt");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(!st.dma_after_unmap&&!st.bad_unmaps,"nothing was unmapped while the firmware had it");
	close_harness(&h);
}

/* Design §8: after a watchdog the core comes back by itself; its sessions stay failed, a new one decodes. */
static void recovery_tests(void){
	harness h;
	aux_media_cqe c[16];
	uint64_t frame,dec,user;
	const aux_media_cqe*e;
	unsigned n;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to recover under");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	CHECK(wait_until(fw_sent,&h,1),"the firmware has the DECODE");
	vcodec_fakefw_irq(h.fw,VCODEC_IRQ_WATCHDOG);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	flush_work(&h.core->fail_work);
	flush_delayed_work(&h.core->recover_work);
	CHECK(h.core->state==VCODEC_CORE_ON&&h.core->hfi.running,"the core is up again after the watchdog");
	n+=reap(&h,c+n,ARRAY_SIZE(c)-n,n>=2?0:2-n);
	CHECK(event(c,n,AUX_MEDIA_EVENT_ERROR)&&(e=by_user(c,n,user))&&e->result==-ESHUTDOWN,
		"the session failed and its job ended once, with ESHUTDOWN");
	CHECK(configure(&h)!=0,"the failed session stays failed");
	drop_session(&h);
	vcodec_fakefw_hold(h.fw,false);
	if(!new_session(&h,WIDTH,HEIGHT)){CHECK(false,"a new session after the recovery");close_harness(&h);return;}
	CHECK(!configure(&h),"a new session configures on the recovered firmware");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,7000,&dec);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,frame))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==7000,"and decodes a frame");
	close_harness(&h);
}

/* Gen1: the DPB the close's flush brings back is the close's; it is no stray buffer of a system error. */
static void close_dpb_tests(void){
	harness h;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to close");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	drop_session(&h);
	CHECK(!h.core->sys_errors&&h.core->state==VCODEC_CORE_ON,"closing a configured session is no system error");
	close_harness(&h);
}

static vcodec_core*collapse_hook_core;
static int collapse_hook_state=-1;

/* In the close, detached and not yet a zombie: the idle collapse, if it is due, runs now. */
static void collapse_in_close(vcodec_inst*inst){
	(void)inst;
	vcodec_test_close_hook=NULL;
	flush_delayed_work(&collapse_hook_core->collapse_work);
	collapse_hook_state=(int)collapse_hook_core->state;
}

/* Review F M2: a session the firmware failed closes into a zombie; the core stays up until then, and after. */
static void close_collapse_tests(void){
	harness h;
	uint32_t msg[64];
	uint64_t user;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to fail and close");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&user);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	CHECK(wait_until(fw_sent,&h,1),"the firmware has the DECODE");
	/* The firmware fails the session, not the core: it keeps the buffers it has. */
	memset(msg,0,sizeof(msg));
	if(g->soc->hfi==VCODEC_HFI_GEN2){
		if(hfi2_begin(msg,sizeof(msg),h.core->hfi.sessions->session_id,88)||
		   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_ERROR_FATAL,.payload_info=HFI2_PAYLOAD_NONE,
			.port=HFI2_PORT_NONE},NULL,0))CHECK(false,"build a session error");
	}else{
		msg[0]=24;msg[1]=HFI1_MSG_EVENT_NOTIFY;msg[2]=h.core->hfi.sessions->session_id;
		msg[3]=HFI1_EVENT_SESSION_ERROR;msg[4]=HFI1_ERR_SESSION_FATAL;
	}
	if(vcodec_fakefw_push(h.fw,msg,msg[0],true))CHECK(false,"push a session error");
	CHECK(wait_until(session_failed,&h,0),"the session takes the error");
	CHECK(h.core->state==VCODEC_CORE_ON&&!h.core->sys_errors&&vcodec_fakefw_live_maps(h.fw)>=3,
		"the session failed, the core is on and the firmware holds three buffers");
	collapse_hook_core=h.core;
	collapse_hook_state=-1;
	vcodec_test_close_hook=collapse_in_close;
	drop_session(&h);
	vcodec_test_close_hook=NULL;
	CHECK(collapse_hook_state==VCODEC_CORE_ON,"between its detach and its zombie the closing session keeps the core up");
	flush_delayed_work(&h.core->collapse_work);
	CHECK(h.core->zombies&&h.core->state==VCODEC_CORE_ON&&vcodec_fakefw_live_maps(h.fw)>=3,
		"and the zombie keeps it up after, its buffers mapped");
	close_harness(&h);
}

/* Design §11: with no session the VPU collapses; a session's Configure wakes it and decoding goes on. */
static void idle_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t frame,dec;
	const aux_media_cqe*e;
	unsigned n,doorbells;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to go idle after");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	flush_delayed_work(&h.core->collapse_work);
	CHECK(h.core->state==VCODEC_CORE_ON,"a configured session keeps the core up");
	drop_session(&h);
	flush_delayed_work(&h.core->collapse_work);
	CHECK(h.core->state==VCODEC_CORE_COLLAPSED&&h.core->hfi.collapsed,"with the last session closed it collapses");
	doorbells=vcodec_fakefw_get_stats(h.fw).doorbells;
	if(!new_session(&h,WIDTH,HEIGHT)){CHECK(false,"a session on the collapsed core");close_harness(&h);return;}
	CHECK(h.core->state==VCODEC_CORE_COLLAPSED&&vcodec_fakefw_get_stats(h.fw).doorbells==doorbells,
		"creating a session alone does not wake it");
	CHECK(!configure(&h)&&h.core->state==VCODEC_CORE_ON&&!h.core->hfi.collapsed,"its Configure wakes it");
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,9000,&dec);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,frame))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==9000,"and it decodes");
	close_harness(&h);
}

extern void(*vcodec_test_halt_hook)(vcodec_core*core);
static harness*halt_hook_harness;
static bool halt_hook_ran;

/* In the halt, the zombies taken and the sessions not yet walked: the owner dies now. */
static void close_in_halt(vcodec_core*core){
	(void)core;
	vcodec_test_halt_hook=NULL;
	halt_hook_ran=true;
	media_session_close(halt_hook_harness->session);
	halt_hook_harness->session=NULL;
}

/* Review r4 M1: a close that starts while a halt runs, and leaves the sessions before its walk, ends its jobs. */
static void halt_close_tests(void){
	harness h;
	uint64_t user;
	vcodec_fakefw_stats st;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to close in a halt");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(i),0,0,&user);
	submit(&h,AUX_MEDIA_OP_DECODE,0,1000,1000,&user);
	CHECK(wait_until(fw_sent,&h,1)&&vcodec_fakefw_live_maps(h.fw)>=3,"the firmware holds three user buffers");
	halt_hook_harness=&h;
	halt_hook_ran=false;
	vcodec_test_halt_hook=close_in_halt;
	vcodec_hfi_sys_error(h.core,ETIMEDOUT);
	flush_work(&h.core->fail_work);
	vcodec_test_halt_hook=NULL;
	CHECK(halt_hook_ran,"the close came in the halt, between the zombies and the walk");
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies,"a close inside a running halt ends its held jobs itself, waiting for no later halt");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(!st.dma_after_unmap&&!st.bad_unmaps,"nothing the closed session gave was unmapped while the firmware had it");
	close_harness(&h);
}

/* The core stops with no system error, as for a remove. */
static void stop_in_submit(vcodec_inst*inst){
	vcodec_test_submit_hook=NULL;
	vcodec_core_stop(inst->core);
	hook_ran=true;
}

/* Gen2 frames waiting for the output port end then too, parked before the halt or by a submit that spanned it. */
static void stop_parked_tests(bool in_submit){
	harness h;
	aux_media_cqe c[8];
	const aux_media_cqe*e;
	uint64_t frame,barrier;
	unsigned n;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,WIDTH,HEIGHT)){CHECK(false,"open a session to stop the core");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	hook_harness=&h;
	hook_ran=false;
	if(in_submit)vcodec_test_submit_hook=stop_in_submit;
	submit(&h,AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0,0,&frame);
	if(!in_submit){
		/* A decoder's parameter job completes at once: the frame's submit has returned. */
		submit(&h,AUX_MEDIA_OP_SET_PARAMS,AUX_MEDIA_SLOT_NONE,0,0,&barrier);
		n=reap(&h,c,ARRAY_SIZE(c),1);
		CHECK(n==1&&by_user(c,n,barrier),"the frame waits for the output port");
		vcodec_core_stop(h.core);
	}
	n=reap(&h,c,ARRAY_SIZE(c),1);
	vcodec_test_submit_hook=NULL;
	CHECK((!in_submit||hook_ran)&&n==1&&(e=by_user(c,n,frame))&&e->result==-ESHUTDOWN,
		in_submit?"a frame submitted across the stop ends with ESHUTDOWN":"the stop ends a waiting frame with ESHUTDOWN");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0)&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"the frame is unmapped");
	close_harness(&h);
}

static int vcodec_dec_selftest(void){
	fd_table*files=fdtable_new(),*old=task_current()->files;
	passed=failed=0;
	if(!files){
		log_error("FAIL: a descriptor table");
		return EIO;
	}
	task_current()->files=files;
	for(size_t i=0;i<ARRAY_SIZE(gens);i++){
		g=&gens[i];
		session_tests();
		small_tests();
		drc_tests();
		lost_release_tests();
		bad_requirement_tests();
		largest_size_tests();
		flush_tests();
		drain_defer_tests();
		owner_death_tests(false);
		owner_death_tests(true);
		sys_error_tests();
		handoff_tests();
		p010_tests();
		bad_buffer_tests();
		internal_halt_tests();
		geometry_tests();
		owned_halt_tests(AUX_MEDIA_OP_DECODE,0,1000);
		owned_halt_tests(AUX_MEDIA_OP_GIVE_FRAME,FRAME(0),0);
		stale_submit_tests();
		close_halt_tests();
		halt_close_tests();
		work_after_close_tests(false);
		work_after_close_tests(true);
		stop_parked_tests(false);
		stop_parked_tests(true);
		recovery_tests();
		close_dpb_tests();
		idle_tests();
		close_collapse_tests();
		CHECK(!vcodec_test_jobs_unlocked,"every job entry was read and written under jobs_lock");
	}
	task_current()->files=old;
	fdtable_unref(files);
	log_info("vcodec decode: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_dec,"qcom-vcodec-dec","Qualcomm video codec decode sessions on the fake firmware",
	vcodec_dec_selftest,SELFTEST_DEFAULT);
