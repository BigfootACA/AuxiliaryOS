// SPDX-License-Identifier: GPL-2.0-only
/*
 * Encode sessions end to end, both HFI generations: a media session on the
 * vcodec media device, raw frames and bitstream slots in shmem, jobs through
 * the ring, the fake firmware encoding and a recording IOMMU. Raw frames
 * must reach the VPU read-only, bitstream slots writable, and no buffer may
 * come back after its unmap.
 */
#define TAG "vcodec-enc-test"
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
#include<kernel/media/params.h>
#include"../../media/core-internal.h"
#include"../../drivers/media/qcom/vcodec/fakefw.h"
#include"../../drivers/media/qcom/vcodec/bufsize.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen1.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen2.h"

typedef struct gen{
	const char*name;
	const vcodec_soc*soc;
	uint32_t stop;			/* the command whose drop strands the buffers at close */
	uint32_t bitrate,keyframe;	/* the commands that carry a bitrate and a key frame request */
	uint32_t start;			/* the command that starts the session */
	/* The commands of a raw frame, a bitstream slot and a DRAIN; gen1 drains with an empty input. */
	uint32_t input,output,drain;
}gen;

static const gen gens[]={
	{"gen2",&vcodec_soc_sm8750,HFI2_CMD_STOP,HFI2_PROP_TOTAL_BITRATE,HFI2_PROP_REQUEST_SYNC_FRAME,HFI2_CMD_START,
		HFI2_CMD_BUFFER,HFI2_CMD_BUFFER,HFI2_CMD_DRAIN},
	{"gen1",&vcodec_soc_sdm845,HFI1_CMD_SESSION_FLUSH,HFI1_PROPERTY_CONFIG_VENC_TARGET_BITRATE,
		HFI1_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME,HFI1_CMD_SESSION_START,
		HFI1_CMD_SESSION_EMPTY_BUFFER,HFI1_CMD_SESSION_FILL_BUFFER,HFI1_CMD_SESSION_EMPTY_BUFFER},
};

static const gen*g;
static unsigned passed,failed;

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s: %s",g->name,what);}}while(0)

#define WIDTH 1280U
#define HEIGHT 720U
#define CODED_BYTES 4321U
/* Gen1: the firmware asks for more room per bitstream slot than the host would size. */
#define FW_EXTRA 0x10000U
#define BITSTREAM_SLOTS 4U
#define FRAME_SLOTS 6U
#define FRAME(i) ((uint16_t)(AUX_MEDIA_BITSTREAM_SLOTS+(i)))

typedef struct harness{
	vcodec_core*core;
	vcodec_fakefw*fw;
	media_session*session;
	file*ring;
	mm_struct*mm;
	uintn_t count_address;
	file*slot[AUX_MEDIA_SLOT_MAX];
	uint64_t user_data;
	uint32_t param_at;
}harness;

static int step_ok(vcodec_core*core){(void)core;return 0;}
static void step_none(vcodec_core*core){(void)core;}
static int step_hfi_open(vcodec_core*core){return vcodec_hfi_init(core);}
static void step_hfi_close(vcodec_core*core){vcodec_hfi_deinit(core);}

/* The idle collapse (design §11) runs when a test flushes it. */
static uint64_t hold_idle(vcodec_core*core,uint64_t ms){(void)core;(void)ms;return 3600000;}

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
 * The firmware has n frames, bitstream slots and DRAINs since the log was reset. A submit runs on the session's
 * worker, after the doorbell write returned; it gives them in order, so every submit before them is over too.
 */
static bool fw_has(harness*h,unsigned n){
	unsigned got=0;
	for(unsigned i=0;i<vcodec_fakefw_count(h->fw);i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(h->fw,i);
		if(!c||(c->type!=g->input&&c->type!=g->output&&c->type!=g->drain))continue;
		if(g->soc->hfi!=VCODEC_HFI_GEN1&&c->type==HFI2_CMD_BUFFER&&c->arg[0]!=HFI2_BUFFER_RAW&&c->arg[0]!=HFI2_BUFFER_BITSTREAM)continue;
		got++;
	}
	return got>=n;
}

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

static unsigned count_user(const aux_media_cqe*c,unsigned n,uint64_t user){
	unsigned k=0;
	for(unsigned i=0;i<n;i++)if(c[i].user_data==user&&!(c[i].flags&AUX_CQE_EVENT))k++;
	return k;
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

/* One SQE: up to two slots, SQE flags, and a parameter block of size bytes copied into the arena. */
static int submit_raw(harness*h,uint8_t opcode,uint16_t slot0,uint16_t slot1,uint8_t flags,uint64_t pts,
	const void*block,size_t size,uint64_t*user){
	media_session*s=h->session;
	uint32_t tail=__atomic_load_n(&s->hdr->sq_tail,__ATOMIC_ACQUIRE),one=1;
	aux_media_sqe sqe={.opcode=opcode,.flags=flags,.user_data=++h->user_data,.pts=pts,
		.generation=(uint32_t)s->generation,.slots={slot0,slot1}};
	size_t writes=0;
	sqe.nr_slots=slot0==AUX_MEDIA_SLOT_NONE?0:slot1==AUX_MEDIA_SLOT_NONE?1:2;
	if(block){
		sqe.param_offset=h->param_at;
		sqe.param_size=(uint32_t)size;
		memcpy((uint8_t*)s->param+h->param_at,block,size);
		h->param_at=(h->param_at+256U)%4096U;
	}
	*user=sqe.user_data;
	memcpy((uint8_t*)s->sq+(uint64_t)(tail&(s->hdr->sq_entries-1))*AUX_MEDIA_SQE_SIZE,&sqe,sizeof(sqe));
	__atomic_store_n(&s->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	if(mm_copy_to_user(h->mm,h->count_address,&one,sizeof(one)))return EFAULT;
	return file_write_user(h->ring,h->mm,h->count_address,sizeof(one),&writes);
}

/* An encoder frame block, as a client writes it: the envelope, then the payload. */
#define BLOCK_SIZE (sizeof(aux_media_param)+sizeof(aux_media_enc_frame))

static void block_of(uint8_t*out,uint16_t type,uint16_t size,uint16_t version,const aux_media_enc_frame*p){
	const aux_media_param hdr={.type=type,.size=size,.version=version};
	memcpy(out,&hdr,sizeof(hdr));
	memcpy(out+sizeof(hdr),p,sizeof(*p));
}

static int submit_ex(harness*h,uint8_t opcode,uint16_t slot0,uint16_t slot1,uint8_t flags,uint64_t pts,
	const aux_media_enc_frame*params,uint64_t*user){
	uint8_t b[BLOCK_SIZE];
	if(params)block_of(b,AUX_MEDIA_PARAM_ENC_FRAME,sizeof(*params),AUX_MEDIA_PARAM_VERSION,params);
	return submit_raw(h,opcode,slot0,slot1,flags,pts,params?b:NULL,sizeof(b),user);
}

static int submit(harness*h,uint8_t opcode,uint16_t slot,uint64_t pts,uint64_t*user){
	return submit_ex(h,opcode,slot,AUX_MEDIA_SLOT_NONE,0,pts,NULL,user);
}

static uint32_t host_bitstream(void){
	const vcodec_enc_geom eg={.codec=VCODEC_CODEC_H264,.width=WIDTH,.height=HEIGHT,.num_vpp=4,.rc=VCODEC_RC_VBR};
	if(g->soc->hfi==VCODEC_HFI_GEN1)return vcodec_gen1_bitstream_size(WIDTH,HEIGHT);
	return vcodec_gen2_enc_bitstream_size(&eg);
}

/* What a bitstream slot must hold: gen1 asks the firmware, which wants more here. */
static uint32_t bitstream_bytes(void){
	return host_bitstream()+(g->soc->hfi==VCODEC_HFI_GEN1?FW_EXTRA:0U);
}

static uint32_t frame_bytes(void){
	return vcodec_frame_layout_of(g->soc->hfi,VCODEC_COLOR_NV12,WIDTH,HEIGHT).size;
}

/* What the next session asks for: the codec, the profile and level, or none of either. */
static const char*want_codec="h264",*want_profile="high",*want_level="4.1";
/* Its rate control, and rc.qp {i,p,b,min,max}: a negative value is left out, NULL no qp at all. */
static const char*want_rc="vbr";
static const int*want_qp;
/* ltr {count}, when not negative. */
static int want_ltr=-1;
static uint32_t want_width=WIDTH,want_height=HEIGHT;

static bool create_session(harness*h,const char*fourcc){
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
	ipcbus_write_key(&w,"codec");ipcbus_write_string(&w,want_codec);
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,"encode");
	ipcbus_write_key(&w,"width");ipcbus_write_int(&w,want_width);
	ipcbus_write_key(&w,"height");ipcbus_write_int(&w,want_height);
	ipcbus_write_key(&w,"raw_fourcc");ipcbus_write_string(&w,fourcc);
	if(want_profile){ipcbus_write_key(&w,"profile");ipcbus_write_string(&w,want_profile);}
	if(want_level){ipcbus_write_key(&w,"level");ipcbus_write_string(&w,want_level);}
	ipcbus_write_key(&w,"framerate");
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"num");ipcbus_write_int(&w,30);
	ipcbus_write_key(&w,"den");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	if(want_ltr>=0){
		ipcbus_write_key(&w,"ltr");
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"count");ipcbus_write_int(&w,want_ltr);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_key(&w,"gop");
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,30);
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"rc");
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"mode");ipcbus_write_string(&w,want_rc);
	ipcbus_write_key(&w,"bitrate");ipcbus_write_int(&w,4000000);
	if(want_qp){
		static const char*const keys[]={"i","p","b","min","max"};
		ipcbus_write_key(&w,"qp");
		ipcbus_write_map_begin(&w);
		for(unsigned i=0;i<ARRAY_SIZE(keys);i++)
			if(want_qp[i]>=0){ipcbus_write_key(&w,keys[i]);ipcbus_write_int(&w,want_qp[i]);}
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,path,"CreateSession",data,len,NULL,0,reply,sizeof(reply),&len,&status,0,
		out,1,&handles);
	ipcbus_writer_fini(&w);
	if(r||status||handles!=1||!out[0].file)return false;
	h->ring=out[0].file;
	for(media_session*s=h->core->media->sessions;s;s=s->next)if(s->ring==h->ring)h->session=s;
	return h->session!=NULL;
}

static bool open_harness(harness*h,const char*fourcc){
	memset(h,0,sizeof(*h));
	if(!(h->core=calloc(1,sizeof(*h->core))))return false;
	h->core->soc=g->soc;
	if(!(h->fw=vcodec_fakefw_create(h->core)))return false;
	h->core->steps=&steps;
	h->core->hfi.timeout_ms=300;
	vcodec_fakefw_encoder(h->fw,CODED_BYTES,g->soc->hfi==VCODEC_HFI_GEN1?bitstream_bytes():0);
	if(vcodec_core_start(h->core)||!h->core->media||!create_session(h,fourcc)||!(h->mm=mm_new()))return false;
	h->count_address=0x54000000U+(uintn_t)round_up(h->session->ring_size,PAGE_SIZE)+PAGE_SIZE;
	if(mm_map_area(h->mm,h->count_address,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,NULL,0))return false;
	for(uint16_t i=0;i<BITSTREAM_SLOTS;i++)if(register_slot(h,i,bitstream_bytes()))return false;
	for(uint16_t i=0;i<FRAME_SLOTS;i++)if(register_slot(h,FRAME(i),frame_bytes()))return false;
	return true;
}

static void close_harness(harness*h){
	if(h->session)media_session_close(h->session);
	h->session=NULL;
	if(h->ring)file_unref(h->ring);
	for(unsigned i=0;i<AUX_MEDIA_SLOT_MAX;i++)if(h->slot[i])file_unref(h->slot[i]);
	if(h->mm)mm_unref(h->mm);
	if(h->core){
		vcodec_core_stop(h->core);
		vcodec_media_down(h->core);
	}
	if(h->fw)vcodec_fakefw_destroy(h->fw);
	free(h->core);
}

/* Whether the firmware was sent cmd (a property id for properties) carrying value. */
static bool fw_saw(harness*h,uint32_t cmd,bool check_value,uint32_t value){
	unsigned n=vcodec_fakefw_count(h->fw);
	for(unsigned i=0;i<n;i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(h->fw,i);
		bool gen1=g->soc->hfi==VCODEC_HFI_GEN1;
		uint32_t id=gen1&&c->type==HFI1_CMD_SESSION_SET_PROPERTY?c->arg[0]:c->type;
		uint32_t v=gen1?c->arg[1]:c->arg[0];
		if(id==cmd&&(!check_value||v==value))return true;
	}
	return false;
}

/* How many times the firmware was sent cmd (a property id for properties), and the last value it carried. */
static unsigned fw_sent(harness*h,uint32_t cmd,uint32_t*last){
	unsigned n=vcodec_fakefw_count(h->fw),k=0;
	for(unsigned i=0;i<n;i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(h->fw,i);
		bool gen1=g->soc->hfi==VCODEC_HFI_GEN1;
		uint32_t id;
		if(!c)continue;
		id=gen1&&c->type==HFI1_CMD_SESSION_SET_PROPERTY?c->arg[0]:c->type;
		if(id!=cmd)continue;
		k++;
		if(last)*last=gen1?c->arg[1]:c->arg[0];
	}
	return k;
}

#define PACK3(a,b,c) ((uint32_t)(a)|(uint32_t)(b)<<8|(uint32_t)(c)<<16)

/*
 * Session setup as Linux sets it: gen1 (venus venc_set_properties) work
 * mode, video core, VUI timing, IDR period, header mode, the QP range always
 * and the initial QPs Config names; gen2 (iris) the QPs Config names, the
 * frame QPs always without rate control. Out-of-range QPs are refused.
 */
static void setup_tests(void){
	static const int qp[]={30,32,34,10,40},bad_range[]={-1,-1,-1,40,10},bad_qp[]={52,-1,-1,-1,-1};
	bool gen1=g->soc->hfi==VCODEC_HFI_GEN1;
	harness h;
	uint32_t v=0;
	want_qp=qp;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for its setup");close_harness(&h);goto out;}
	CHECK(!configure(&h),"configure with QPs");
	if(gen1){
		CHECK(fw_sent(&h,HFI1_PROPERTY_PARAM_WORK_MODE,&v)==1&&v==2,"work mode 2");
		CHECK(fw_sent(&h,HFI1_PROPERTY_CONFIG_VIDEOCORES_USAGE,&v)==1&&v==VCODEC_CORE_1,"the first encoder runs on core 1");
		CHECK(fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_H264_VUI_TIMING_INFO,&v)==1&&v==1,"H.264 VUI timing info on");
		CHECK(fw_sent(&h,HFI1_PROPERTY_CONFIG_VENC_IDR_PERIOD,&v)==1&&v==1,"every intra frame an IDR");
		CHECK(fw_sent(&h,HFI1_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER,&v)==1&&v==1,
			"parameter sets with every sync frame");
		CHECK(fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_SESSION_QP_RANGE_V2,&v)==1&&v==PACK3(10,10,10),"the QP range, min first");
		CHECK(fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_INITIAL_QP,&v)==1&&v==30,"the initial QPs, I first");
	}else{
		CHECK(fw_sent(&h,HFI2_PROP_MIN_QP_PACKED,&v)==1&&v==(PACK3(10,10,10)|7U<<24),"the lowest QP, every type");
		CHECK(fw_sent(&h,HFI2_PROP_MAX_QP_PACKED,&v)==1&&v==(PACK3(40,40,40)|7U<<24),"the highest QP, every type");
		CHECK(fw_sent(&h,HFI2_PROP_QP_PACKED,&v)==1&&v==(PACK3(30,32,34)|7U<<24),"the frame QPs I, P, B");
	}
	if(gen1){
		/* A second encoder goes to the other core while the first runs; a third to the emptier one. */
		media_session*first=h.session;
		file*ring=h.ring;
		uint32_t at;
		vcodec_fakefw_reset_log(h.fw);
		CHECK(create_session(&h,"NV12")&&!configure(&h)&&
			fw_sent(&h,HFI1_PROPERTY_CONFIG_VIDEOCORES_USAGE,&at)==1&&at==VCODEC_CORE_2,"a second encoder runs on core 2");
		media_session_close(h.session);
		file_unref(h.ring);
		vcodec_fakefw_reset_log(h.fw);
		CHECK(create_session(&h,"NV12")&&!configure(&h)&&
			fw_sent(&h,HFI1_PROPERTY_CONFIG_VIDEOCORES_USAGE,&at)==1&&at==VCODEC_CORE_2,
			"and once it closed, the next one takes core 2 again");
		media_session_close(h.session);
		file_unref(h.ring);
		h.session=first;
		h.ring=ring;
	}
	close_harness(&h);
	/* Without qp: gen1 sends venus' default range, nothing else; gen2 nothing; without rate control the QPs go. */
	want_qp=NULL;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session without QPs");close_harness(&h);goto out;}
	CHECK(!configure(&h),"configure without QPs");
	if(gen1)CHECK(fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_SESSION_QP_RANGE_V2,&v)==1&&v==PACK3(1,1,1)&&
		!fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_INITIAL_QP,NULL),"the default QP range only");
	else CHECK(!fw_sent(&h,HFI2_PROP_MIN_QP_PACKED,NULL)&&!fw_sent(&h,HFI2_PROP_QP_PACKED,NULL),"no QPs");
	close_harness(&h);
	want_rc="cqp";
	if(!open_harness(&h,"NV12")){CHECK(false,"open a constant-QP session");close_harness(&h);goto out;}
	CHECK(!configure(&h),"configure constant QP");
	if(gen1)CHECK(fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_INITIAL_QP,&v)==1&&v==26,"constant QP: venus' default QPs");
	else CHECK(fw_sent(&h,HFI2_PROP_QP_PACKED,&v)==1&&v==(PACK3(26,28,30)|7U<<24),"constant QP: the default QPs");
	close_harness(&h);
	want_rc="vbr";
	want_qp=bad_range;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session with a bad QP range");close_harness(&h);goto out;}
	CHECK(configure(&h)==EINVAL,"a QP range whose min is above its max is refused");
	close_harness(&h);
	want_qp=bad_qp;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session with a bad QP");close_harness(&h);goto out;}
	CHECK(configure(&h)==EINVAL,"a QP above 51 is refused");
	close_harness(&h);
out:
	want_qp=NULL;
	want_rc="vbr";
}

/* configure -> frames in -> bitstreams out, a key frame first -> bitrate -> key frame -> drain -> close. */
static void session_tests(void){
	harness h;
	aux_media_cqe c[32];
	uint64_t bs[4],frame[4],params,paired,drain,user;
	const aux_media_cqe*e;
	vcodec_fakefw_stats st;
	unsigned n;
	if(!open_harness(&h,"NV12")){CHECK(false,"open an encode session");close_harness(&h);return;}
	CHECK(!configure(&h)&&h.session->state==MEDIA_SESSION_RUNNING&&h.session->format.width==WIDTH,
		"Configure opens and starts the encoder");
	CHECK(fw_saw(&h,g->bitrate,true,4000000),"the configured bitrate reaches the firmware");
	/* Nothing queued yet: a DRAIN has nothing to wait for. */
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&(e=by_user(c,n,drain))&&!e->result&&(e->flags&AUX_CQE_EOS),"a DRAIN before any frame ends at once");
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,(uint16_t)i,0,&bs[i]);
	for(unsigned i=0;i<3;i++)submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(i),1000U*(i+1U),&frame[i]);
	n=reap(&h,c,ARRAY_SIZE(c),5);
	CHECK(n==5&&by_user(c,n,frame[0])&&by_user(c,n,frame[2])&&!by_user(c,n,frame[2])->result,
		"every raw frame comes back once encoded");
	CHECK((e=by_user(c,n,bs[0]))&&!e->result&&(e->flags&AUX_CQE_KEYFRAME)&&(e->flags&AUX_CQE_FRAME)&&
		e->aux32==CODED_BYTES&&e->pts_or_event==1000&&e->slot==0,"the first bitstream is a key frame with its pts");
	CHECK((e=by_user(c,n,bs[1]))&&!(e->flags&AUX_CQE_KEYFRAME)&&e->pts_or_event==2000,"the next one is not");
	/* Dynamic bitrate, then a key frame on request. */
	submit_ex(&h,AUX_MEDIA_OP_SET_PARAMS,AUX_MEDIA_SLOT_NONE,AUX_MEDIA_SLOT_NONE,0,0,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_BITRATE,.bitrate=2000000},&params);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&by_user(c,n,params)&&!by_user(c,n,params)->result&&fw_saw(&h,g->bitrate,true,2000000),
		"SET_PARAMS moves the bitrate");
	submit_ex(&h,AUX_MEDIA_OP_SET_PARAMS,AUX_MEDIA_SLOT_NONE,AUX_MEDIA_SLOT_NONE,0,0,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_KEYFRAME},&params);
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,2,0,&bs[2]);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(by_user(c,n,params)&&fw_saw(&h,g->keyframe,false,0),"a key frame is asked for");
	CHECK((e=by_user(c,n,bs[2]))&&(e->flags&AUX_CQE_KEYFRAME)&&e->pts_or_event==3000,"and the next frame is one");
	/* A frame with its own bitstream slot, the key frame flag on the SQE. */
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(3),3,AUX_SQE_KEYFRAME,4000,NULL,&paired);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&(e=by_user(c,n,paired))&&!e->result&&(e->flags&AUX_CQE_FRAME)&&(e->flags&AUX_CQE_KEYFRAME)&&
		e->slot==3&&e->aux32==CODED_BYTES&&e->pts_or_event==4000,"an ENCODE with a bitstream slot completes with it");
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs[3]);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,bs[3]))&&!e->result&&(e->flags&AUX_CQE_EOS)&&!(e->flags&AUX_CQE_FRAME),
		"the drain hands a bitstream slot back empty, as the last");
	CHECK((e=by_user(c,n,drain))&&!e->result&&(e->flags&AUX_CQE_EOS)&&count_user(c,n,drain)==1,
		"and the DRAIN completes with EOS, once");
	/* Drained already: another DRAIN ends at once, without a bitstream slot to end it. */
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&(e=by_user(c,n,drain))&&!e->result&&(e->flags&AUX_CQE_EOS),"a second DRAIN ends at once, once");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(st.maps_read_only==4&&st.maps_write_only==5,"raw frames mapped read only, bitstreams writable only");
	CHECK(st.frames==4&&!st.dma_after_unmap&&!st.bad_unmaps&&!st.bad_commands,
		"no buffer came back unmapped, every unmap matched a map, every command checked");
	/* After a drain the encoder takes frames again. */
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,1,0,&bs[0]);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(4),5000,&user);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(by_user(c,n,user)&&(e=by_user(c,n,bs[0]))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==5000,
		"frames encode again after the drain");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0),"closing the session unmaps and frees everything");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(st.allocs==st.frees&&!h.core->zombies,"no buffer outlives its session");
	close_harness(&h);
}

/* Review item 4: a slot smaller than the firmware needs is refused before the VPU sees it. */
static void small_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t user;
	unsigned n,maps;
	const aux_media_cqe*e;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for small slots");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	maps=vcodec_fakefw_live_maps(h.fw);
	/* Gen1 asks for more than the host would pick: a slot of the host's size is short there too. */
	CHECK(!register_slot(&h,10,bitstream_bytes()-4096U)&&!register_slot(&h,FRAME(10),frame_bytes()-4096U),
		"register short slots");
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,10,0,&user);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&(e=by_user(c,n,user))&&e->result==-EINVAL,"a short bitstream slot is refused");
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(10),1000,&user);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&(e=by_user(c,n,user))&&e->result==-EINVAL,"a short raw frame is refused");
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),10,0,1000,NULL,&user);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&(e=by_user(c,n,user))&&e->result==-EINVAL,"a frame paired with a short bitstream slot is refused");
	CHECK(vcodec_fakefw_live_maps(h.fw)==maps&&!vcodec_fakefw_get_stats(h.fw).bad_unmaps,
		"and none of them stays mapped");
	close_harness(&h);
}

/* Neither generation encodes from P010; the caps do not offer it. */
static void format_tests(void){
	harness h;
	media_caps rows[16];
	size_t rn;
	bool nv12_only=true,no_main10=true,features=true;
	if(!open_harness(&h,"P010")){CHECK(false,"open a P010 session");close_harness(&h);return;}
	CHECK(configure(&h)==ENOTSUP,"Configure refuses a P010 encoder");
	rn=vcodec_caps_export_core(h.core,rows,ARRAY_SIZE(rows));
	for(size_t i=0;i<rn;i++){
		if(strcmp(rows[i].direction,"encode"))continue;
		if(rows[i].nraw!=1||strcmp(rows[i].raw[0].fourcc,"NV12"))nv12_only=false;
		for(const char*const*p=rows[i].profiles;p&&*p;p++)if(!strcmp(*p,"main10"))no_main10=false;
		/* What dynamic_tests() shows each generation does, and no more (params.h names them). */
		if(!rows[i].features||strcmp(rows[i].features[0],"dynamic-bitrate")||strcmp(rows[i].features[1],"force-keyframe")||
		   strcmp(rows[i].features[2],"dynamic-framerate")||
		   strcmp(rows[i].features[3],g->soc->hfi==VCODEC_HFI_GEN1?"ltr":"qp-delta")||
		   (g->soc->hfi==VCODEC_HFI_GEN1?rows[i].features[4]!=NULL:strcmp(rows[i].features[4],"ltr")||rows[i].features[5]))
			features=false;
	}
	CHECK(nv12_only&&no_main10,"encode rows offer NV12 only, and no 10-bit profile");
	CHECK(features,"encode rows offer what the encoder takes: no QP range, no regions of interest");
	close_harness(&h);
}

/* Item 5: a dead owner's buffers stay mapped while the VPU may still write them. */
static void owner_death_tests(bool stuck){
	harness h;
	uint64_t user;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for owner death");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,(uint16_t)i,0,&user);
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(i),1000,&user);
	CHECK(wait_until(fw_has,&h,4)&&vcodec_fakefw_live_maps(h.fw)>=4,"the firmware holds four user buffers");
	if(stuck){
		h.core->hfi.timeout_ms=50;
		vcodec_fakefw_expect(h.fw,g->stop,VCODEC_FAKEFW_DROP,2);
		/* Hold the system error's teardown back, to look at the zombie before the halt. */
		mutex_lock(&h.core->lock);
	}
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
	uint64_t bs,frame,paired,drain;
	unsigned n;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for a system error");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1000,&frame);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(1),1,0,2000,NULL,&paired);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	CHECK(wait_until(fw_has,&h,5),"the firmware has the jobs and the DRAIN");
	mutex_lock(&h.core->lock);
	vcodec_fakefw_irq(h.fw,VCODEC_IRQ_WATCHDOG);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(event(c,n,AUX_MEDIA_EVENT_ERROR)&&h.session->state==MEDIA_SESSION_FAILED&&
		h.core->state==VCODEC_CORE_RECOVERING,"the session fails with the core");
	CHECK(by_user(c,n,drain)&&by_user(c,n,drain)->result==-ECANCELED,"a DRAIN in flight ends at once, cancelled");
	CHECK(!by_user(c,n,bs)&&!by_user(c,n,frame)&&!by_user(c,n,paired)&&vcodec_fakefw_live_maps(h.fw)>=4,
		"the held buffers are neither completed nor unmapped before the halt");
	mutex_unlock(&h.core->lock);
	flush_work(&h.core->fail_work);
	n=reap(&h,c,ARRAY_SIZE(c),3);
	CHECK(by_user(c,n,bs)&&by_user(c,n,bs)->result==-ESHUTDOWN&&by_user(c,n,frame)&&
		by_user(c,n,paired)&&by_user(c,n,paired)->result==-ESHUTDOWN,"after the halt they complete with ESHUTDOWN, once");
	CHECK(count_user(c,n,paired)==1&&!count_user(c,n,drain),"the pair completes once, the DRAIN not again");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0)&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"and everything is unmapped");
	close_harness(&h);
}

/* HEVC: its 32-pixel blocks set the crop; a frame codes to a key frame as H.264 does. */
static void hevc_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t bs,frame;
	const aux_media_cqe*e;
	unsigned n;
	want_codec="hevc";
	want_profile="main";
	want_level="5.1";
	if(!open_harness(&h,"NV12")){CHECK(false,"open an HEVC session");close_harness(&h);goto out;}
	CHECK(!configure(&h),"Configure opens an HEVC encoder");
	if(g->soc->hfi==VCODEC_HFI_GEN2){
		/* 720 lines in 32-line blocks: 16 lines cropped at the bottom. */
		bool crop=false;
		for(unsigned i=0;i<vcodec_fakefw_count(h.fw);i++){
			const vcodec_fakefw_cmd*cmd=vcodec_fakefw_cmd_at(h.fw,i);
			if(cmd->type==HFI2_PROP_CROP_OFFSETS&&!cmd->arg[0]&&cmd->arg[1]==(HEIGHT%32U?32U-HEIGHT%32U:0U))crop=true;
		}
		CHECK(crop,"the crop is to 32-line blocks");
	}
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1000,&frame);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,bs))&&!e->result&&(e->flags&AUX_CQE_KEYFRAME)&&e->aux32==CODED_BYTES,"and codes a key frame");
	close_harness(&h);
out:
	want_codec="h264";
	want_profile="high";
	want_level="4.1";
}

/* A coded frame that overflowed its slot is no stream: the job fails, the next frame codes as before. */
static void overflow_tests(void){
	harness h;
	aux_media_cqe c[8];
	uint64_t bs[2],frame[2];
	const aux_media_cqe*e;
	unsigned n;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for an overflow");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_encoder_overflow(h.fw);
	for(unsigned i=0;i<2;i++){
		submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,(uint16_t)i,0,&bs[i]);
		submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(i),1000U*(i+1U),&frame[i]);
	}
	n=reap(&h,c,ARRAY_SIZE(c),4);
	CHECK((e=by_user(c,n,bs[0]))&&e->result==-EIO&&!(e->flags&AUX_CQE_FRAME),"an overflowed frame fails its job");
	CHECK((e=by_user(c,n,bs[1]))&&!e->result&&(e->flags&AUX_CQE_FRAME)&&e->aux32==CODED_BYTES,
		"and the next one comes out whole");
	close_harness(&h);
}

/* Review M1: a session error ends a DRAIN in flight at once, once; the held buffers wait for the halt. */
static void session_error_tests(void){
	harness h;
	aux_media_cqe c[16];
	uint64_t bs,frame,drain;
	uint32_t msg[64];
	unsigned n;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for a session error");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1000,&frame);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	CHECK(wait_until(fw_has,&h,3),"the firmware has the jobs and the DRAIN");
	memset(msg,0,sizeof(msg));
	if(g->soc->hfi==VCODEC_HFI_GEN2){
		if(hfi2_begin(msg,sizeof(msg),h.core->hfi.sessions->session_id,77)||
		   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_ERROR_FATAL},NULL,0))CHECK(false,"build a session error");
	}else{
		msg[0]=24;msg[1]=HFI1_MSG_EVENT_NOTIFY;msg[2]=h.core->hfi.sessions->session_id;
		msg[3]=HFI1_EVENT_SESSION_ERROR;msg[4]=HFI1_ERR_SESSION_FATAL;
	}
	if(vcodec_fakefw_push(h.fw,msg,msg[0],true))CHECK(false,"push a session error");
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(event(c,n,AUX_MEDIA_EVENT_ERROR)&&h.session->state==MEDIA_SESSION_FAILED&&!h.core->sys_errors,
		"a session error fails the session, not the core");
	CHECK(by_user(c,n,drain)&&by_user(c,n,drain)->result==-ECANCELED&&count_user(c,n,drain)==1,
		"the DRAIN in flight ends at once, cancelled, once");
	CHECK(!by_user(c,n,bs)&&!by_user(c,n,frame)&&vcodec_fakefw_live_maps(h.fw)>=2,
		"the buffers the firmware holds are neither completed nor unmapped");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(h.core->zombies&&vcodec_fakefw_live_maps(h.fw)>=2,"closed, they wait for the halt");
	vcodec_core_stop(h.core);
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,
		"the halt unmaps them; the firmware never had an unmapped buffer");
	close_harness(&h);
}

/* One SET_PARAMS with block b of len bytes; its result. */
static int set_params_raw(harness*h,const uint8_t*b,size_t len){
	aux_media_cqe c[8];
	uint64_t user;
	unsigned n;
	submit_raw(h,AUX_MEDIA_OP_SET_PARAMS,AUX_MEDIA_SLOT_NONE,AUX_MEDIA_SLOT_NONE,0,0,b,len,&user);
	n=reap(h,c,ARRAY_SIZE(c),1);
	return n==1&&by_user(c,n,user)?by_user(c,n,user)->result:-EPIPE;
}

static int set_params(harness*h,const aux_media_enc_frame*p){
	uint8_t b[BLOCK_SIZE];
	block_of(b,AUX_MEDIA_PARAM_ENC_FRAME,sizeof(*p),AUX_MEDIA_PARAM_VERSION,p);
	return set_params_raw(h,b,sizeof(b));
}

#define ROI(_x,_y,_w,_h,_q) {.x=(_x),.y=(_y),.width=(_w),.height=(_h),.qp_offset=(_q)}

/* SET_PARAMS takes exactly one encoder frame block (media design §6.9.6, params.h); anything else is refused. */
static void param_tests(void){
	static const struct{uint16_t type,size,version;size_t len;const char*what;}bad_hdr[]={
		{AUX_MEDIA_PARAM_H264_SPS,sizeof(aux_media_enc_frame),AUX_MEDIA_PARAM_VERSION,BLOCK_SIZE,"a block of another type"},
		{AUX_MEDIA_PARAM_ENC_FRAME,8,AUX_MEDIA_PARAM_VERSION,BLOCK_SIZE,"a size that is not the payload's"},
		{AUX_MEDIA_PARAM_ENC_FRAME,sizeof(aux_media_enc_frame),2,BLOCK_SIZE,"another version"},
		{AUX_MEDIA_PARAM_ENC_FRAME,sizeof(aux_media_enc_frame),AUX_MEDIA_PARAM_VERSION,BLOCK_SIZE-4,"a block cut short"},
		{AUX_MEDIA_PARAM_ENC_FRAME,sizeof(aux_media_enc_frame),AUX_MEDIA_PARAM_VERSION,sizeof(aux_media_param)+8,
			"the old two-word block"},
	};
	static const struct{aux_media_enc_frame p;const char*what;}bad[]={
		{{.flags=0x100,.bitrate=1000000},"an unknown flag"},
		/* A field whose flag is clear is zero; 0 never means "keep". */
		{{.flags=AUX_MEDIA_ENC_KEYFRAME,.bitrate=1000000},"a bitrate without its flag"},
		{{.bitrate=1000000},"a bitrate with no flag at all"},
		{{.flags=AUX_MEDIA_ENC_BITRATE},"a zero bitrate with its flag"},
		{{.framerate_num=30,.framerate_den=1},"a frame rate without its flag"},
		{{.flags=AUX_MEDIA_ENC_FRAMERATE,.framerate_num=30},"a frame rate of zero denominator"},
		{{.flags=AUX_MEDIA_ENC_FRAMERATE},"a zero frame rate"},
		{{.flags=AUX_MEDIA_ENC_FRAMERATE,.framerate_num=481,.framerate_den=1},"a frame rate past 480"},
		{{.qp_delta=-2},"a QP delta without its flag"},
		{{.flags=AUX_MEDIA_ENC_QP_DELTA,.qp_delta=30},"a QP delta past QP 51"},
		{{.qp_min=10,.qp_max=40},"a QP range without its flag"},
		{{.flags=AUX_MEDIA_ENC_QP_RANGE,.qp_min=40,.qp_max=10},"a QP range upside down"},
		{{.flags=AUX_MEDIA_ENC_QP_RANGE,.qp_min=0,.qp_max=10},"a QP range from 0"},
		{{.ltr_mark=1},"an LTR mark without its flag"},
		{{.ltr_use=1},"an LTR use without its flag"},
		{{.flags=AUX_MEDIA_ENC_LTR_USE},"an LTR use of no reference"},
		{{.roi_count=1,.roi={ROI(0,0,16,16,-4)}},"a region count without its flag"},
		{{.flags=AUX_MEDIA_ENC_ROI,.roi_count=AUX_MEDIA_ENC_ROI_MAX+1},"more regions than the block holds"},
		{{.flags=AUX_MEDIA_ENC_ROI,.roi_count=1,.roi={ROI(WIDTH-8,0,16,16,-4)}},"a region past the frame"},
		{{.flags=AUX_MEDIA_ENC_ROI,.roi_count=1,.roi={ROI(0,0,0,16,-4)}},"an empty region"},
		{{.flags=AUX_MEDIA_ENC_ROI,.roi_count=1,.roi={ROI(0,0,16,16,52)}},"a region QP offset past 51"},
		{{.flags=AUX_MEDIA_ENC_ROI,.roi_count=1,.roi={ROI(0,0,16,16,-4),ROI(0,0,16,16,-4)}},"a region past the count"},
		{{.flags=AUX_MEDIA_ENC_ROI,.roi_count=1,.roi={{.width=16,.height=16,.reserved=1}}},"a region's reserved field"},
		{{.flags=AUX_MEDIA_ENC_KEYFRAME,.reserved={0,1}},"a reserved word"},
	};
	harness h;
	aux_media_cqe c[8];
	uint64_t user;
	unsigned n,sets;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for parameter blocks");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	sets=vcodec_fakefw_count(h.fw);
	for(size_t i=0;i<ARRAY_SIZE(bad_hdr);i++){
		uint8_t b[BLOCK_SIZE];
		const aux_media_enc_frame p={.flags=AUX_MEDIA_ENC_BITRATE,.bitrate=1000000};
		block_of(b,bad_hdr[i].type,bad_hdr[i].size,bad_hdr[i].version,&p);
		CHECK(set_params_raw(&h,b,bad_hdr[i].len)==-EINVAL,bad_hdr[i].what);
	}
	for(size_t i=0;i<ARRAY_SIZE(bad);i++)CHECK(set_params(&h,&bad[i].p)==-EINVAL,bad[i].what);
	CHECK(vcodec_fakefw_count(h.fw)==sets,"and none of them reaches the firmware");
	/* Well formed, but what this session or firmware cannot do; nothing of the block goes, the frame rate neither. */
	CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_FRAMERATE|AUX_MEDIA_ENC_ROI,.framerate_num=25,
		.framerate_den=1,.roi_count=1,.roi={ROI(0,0,64,64,-6)}})==-ENOTSUP,"regions of interest are not supported");
	CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_QP_RANGE,.qp_min=10,.qp_max=40})==-ENOTSUP,
		"a QP range after the start is not supported");
	CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_QP_DELTA,.qp_delta=-2})==-ENOTSUP,
		"a QP delta while rate control picks the QPs is not supported");
	CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_LTR_MARK})==-ENOTSUP,
		"a long-term reference the session did not ask for is not supported");
	CHECK(vcodec_fakefw_count(h.fw)==sets,"nor do they reach the firmware");
	/* The same block with an ENCODE: the frame is refused with it, never given. */
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),AUX_MEDIA_SLOT_NONE,0,1000,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_KEYFRAME,.bitrate=1000000},&user);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&by_user(c,n,user)&&by_user(c,n,user)->result==-EINVAL&&vcodec_fakefw_count(h.fw)==sets,
		"an ENCODE whose block has a bitrate without its flag is refused before the firmware sees it");
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),AUX_MEDIA_SLOT_NONE,0,1000,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_ROI},&user);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&by_user(c,n,user)&&by_user(c,n,user)->result==-ENOTSUP&&vcodec_fakefw_count(h.fw)==sets,
		"an ENCODE asking for what the encoder cannot do is refused before the firmware sees it");
	close_harness(&h);
}

/*
 * The dynamic parameters each generation takes, as the firmware gets them:
 * frame rate and bitrate on both; long-term references marked and used,
 * within the count Config asked for; gen2 moves constant QPs by a delta
 * from Config's, gen1 sets QPs before the start only.
 */
static void dynamic_tests(void){
	static const int qp[]={30,32,34,-1,-1};
	static const struct{const char*mode;bool gen2;}ltr_rc[]={{"cbr",true},{"cqp",true},{"vbr",false},{"cq",false}};
	bool gen1=g->soc->hfi==VCODEC_HFI_GEN1;
	harness h;
	aux_media_cqe c[8];
	uint64_t bs,frame;
	const aux_media_cqe*e;
	uint32_t v=0;
	unsigned n;
	/* CBR: gen2 keeps long-term references only there or without rate control. */
	want_ltr=2;
	want_rc="cbr";
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for dynamic parameters");close_harness(&h);goto out;}
	CHECK(!configure(&h),"configure two long-term references");
	CHECK(fw_sent(&h,gen1?HFI1_PROPERTY_PARAM_VENC_LTRMODE:HFI2_PROP_LTR_COUNT,&v)==1&&v==(gen1?HFI1_LTR_MODE_MANUAL:2U),
		"the long-term references are set up");
	CHECK(!set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_FRAMERATE,.framerate_num=25,.framerate_den=1})&&
		fw_sent(&h,gen1?HFI1_PROPERTY_CONFIG_FRAME_RATE:HFI2_PROP_FRAME_RATE,&v)==2&&v==(gen1?HFI1_BUFFER_OUTPUT:25U<<16),
		"SET_PARAMS moves the frame rate");
	CHECK(!set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_FRAMERATE,.framerate_num=30000,.framerate_den=1001})&&
		(gen1||(fw_sent(&h,HFI2_PROP_FRAME_RATE,&v)==3&&v==(uint32_t)((30000ULL<<16)/1001U))),"and to a fraction, in Q16");
	CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_LTR_MARK,.ltr_mark=2})==-EINVAL&&
		set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_LTR_USE,.ltr_use=4})==-EINVAL,
		"a long-term reference past the count is refused");
	/* Mark reference 1 with a frame, then code one that uses it only. */
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),AUX_MEDIA_SLOT_NONE,0,1000,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_LTR_MARK,.ltr_mark=1},&frame);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(by_user(c,n,frame)&&!by_user(c,n,frame)->result&&(e=by_user(c,n,bs))&&(e->flags&AUX_CQE_FRAME),
		"a frame marked as a long-term reference codes");
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,1,0,&bs);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(1),AUX_MEDIA_SLOT_NONE,0,2000,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_LTR_USE|AUX_MEDIA_ENC_BITRATE,.ltr_use=2,.bitrate=3000000},&frame);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(by_user(c,n,frame)&&!by_user(c,n,frame)->result&&by_user(c,n,bs),"and one using only it");
	CHECK(vcodec_fakefw_get_stats(h.fw).ltr_marks==1&&vcodec_fakefw_get_stats(h.fw).ltr_uses==1&&
		!vcodec_fakefw_get_stats(h.fw).bad_ltr&&
		fw_sent(&h,gen1?HFI1_PROPERTY_CONFIG_VENC_MARKLTRFRAME:HFI2_PROP_LTR_MARK,&v)==1&&v==1&&
		fw_sent(&h,gen1?HFI1_PROPERTY_CONFIG_VENC_USELTRFRAME:HFI2_PROP_LTR_USE,&v)==1&&v==2&&
		fw_sent(&h,g->bitrate,&v)==2&&v==3000000,"the firmware got the mark, the use and the bitrate, each once");
	close_harness(&h);
	/* Constant QP: the delta moves Config's QPs, 0 back to them; gen1 cannot. */
	want_ltr=-1;
	want_rc="cqp";
	want_qp=qp;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a constant-QP session");close_harness(&h);goto out;}
	CHECK(!configure(&h),"configure constant QPs");
	if(gen1){
		CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_QP_DELTA,.qp_delta=-4})==-ENOTSUP&&
			fw_sent(&h,HFI1_PROPERTY_PARAM_VENC_INITIAL_QP,NULL)==1,"HFI 4xx moves no QP after the start");
	}else{
		CHECK(!set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_QP_DELTA,.qp_delta=-4})&&
			fw_sent(&h,HFI2_PROP_QP_PACKED,&v)==2&&v==(PACK3(26,28,30)|7U<<24),"a QP delta moves every frame QP");
		CHECK(!set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_QP_DELTA})&&
			fw_sent(&h,HFI2_PROP_QP_PACKED,&v)==3&&v==(PACK3(30,32,34)|7U<<24),"a delta of 0 is back to Config's QPs");
		CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_QP_DELTA,.qp_delta=-30})==-EINVAL,
			"a delta below QP 1 is refused");
	}
	CHECK(set_params(&h,&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_BITRATE,.bitrate=1000000})==-ENOTSUP,
		"no bitrate to move without rate control");
	close_harness(&h);
	/* Config: more long-term references than the generation keeps. */
	want_qp=NULL;
	want_rc="cbr";
	want_ltr=(int)(gen1?VCODEC_LTR_MAX_GEN1:VCODEC_LTR_MAX_GEN2)+1;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session with too many references");close_harness(&h);goto out;}
	CHECK(configure(&h)==ENOTSUP,"more long-term references than the firmware keeps are not supported");
	close_harness(&h);
	/* Iris keeps them under CBR and constant QP only (iris_set_ltr_count_gen2); HFI 4xx under any. */
	want_ltr=1;
	for(size_t i=0;i<ARRAY_SIZE(ltr_rc);i++){
		char what[96];
		bool ok=gen1||ltr_rc[i].gen2;
		want_rc=ltr_rc[i].mode;
		snprintf(what,sizeof(what),"a long-term reference under %s is %s",ltr_rc[i].mode,ok?"taken":"not supported");
		if(!open_harness(&h,"NV12")){CHECK(false,"open a session with a reference");close_harness(&h);goto out;}
		CHECK(ok?!configure(&h)&&fw_sent(&h,gen1?HFI1_PROPERTY_PARAM_VENC_LTRMODE:HFI2_PROP_LTR_COUNT,NULL)==1:
			configure(&h)==ENOTSUP&&!fw_sent(&h,HFI2_PROP_LTR_COUNT,NULL),what);
		close_harness(&h);
	}
out:
	want_ltr=-1;
	want_rc="vbr";
	want_qp=NULL;
}

/* Profile and level as the capability row offers them: gen2 H.264 to 6.0, gen1 to 5.2; "5.0" is "5". */
static void level_tests(void){
	static const struct{const char*profile,*level;bool gen2,gen1;}cases[]={
		{"high","5.0",true,true},{"main","6",true,false},{"high","6.0",true,false},{"high","6.1",false,false},
		{"high","5.2",true,true},{"high","7",false,false},{"main10","4",false,false},{NULL,NULL,true,true},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		harness h;
		char what[96];
		bool want=g->soc->hfi==VCODEC_HFI_GEN2?cases[i].gen2:cases[i].gen1;
		int r;
		want_profile=cases[i].profile;
		want_level=cases[i].level;
		snprintf(what,sizeof(what),"profile %s level %s is %s",cases[i].profile?:"(default)",cases[i].level?:"(default)",
			want?"taken":"refused");
		if(!open_harness(&h,"NV12")){CHECK(false,"open a session for a level");close_harness(&h);continue;}
		r=configure(&h);
		CHECK(want?!r:r==ENOTSUP,what);
		close_harness(&h);
	}
	want_profile="high";
	want_level="4.1";
}

/* Review M5: a buffer that is not the one queued, or an event no encoder gets, is a system error. */
static void bad_event_tests(bool settings){
	harness h;
	aux_media_cqe c[8];
	uint64_t bs;
	uint32_t msg[64];
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for a bad event");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	CHECK(wait_until(fw_has,&h,1),"the firmware has the bitstream slot");
	mutex_lock(&h.core->lock);
	memset(msg,0,sizeof(msg));
	if(g->soc->hfi==VCODEC_HFI_GEN2&&settings){
		const uint32_t res=WIDTH<<16|HEIGHT;
		if(hfi2_begin(msg,sizeof(msg),h.core->hfi.sessions->session_id,77)||
		   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_BITSTREAM_RESOLUTION,.payload_info=HFI2_PAYLOAD_U32,
			.port=HFI2_PORT_BITSTREAM},&res,4)||
		   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_SETTINGS_CHANGE,.port=HFI2_PORT_BITSTREAM,
			.flags=HFI2_FW_SUCCESS},NULL,0))CHECK(false,"build a settings change");
	}else if(g->soc->hfi==VCODEC_HFI_GEN2){
		hfi2_buffer b={.type=HFI2_BUFFER_BITSTREAM,.index=1,.base_address=0x7fff0000U,.data_size=CODED_BYTES};
		if(hfi2_begin(msg,sizeof(msg),h.core->hfi.sessions->session_id,77)||
		   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_BUFFER,.payload_info=HFI2_PAYLOAD_STRUCTURE,
			.port=HFI2_PORT_BITSTREAM,.flags=HFI2_FW_SUCCESS},&b,sizeof(b)))CHECK(false,"build a stray bitstream");
	}else if(settings){
		msg[0]=40;msg[1]=HFI1_MSG_EVENT_NOTIFY;msg[2]=h.core->hfi.sessions->session_id;
		msg[3]=HFI1_EVENT_SEQUENCE_CHANGED;msg[4]=HFI1_EVENT_DATA_SEQUENCE_CHANGED_SUFFICIENT;msg[5]=1;
		msg[6]=HFI1_PROPERTY_PARAM_FRAME_SIZE;msg[7]=HFI1_BUFFER_OUTPUT2;msg[8]=WIDTH;msg[9]=HEIGHT;
	}else{
		msg[0]=72;msg[1]=HFI1_MSG_SESSION_FILL_BUFFER;msg[2]=h.core->hfi.sessions->session_id;
		msg[12]=CODED_BYTES;msg[14]=1;msg[16]=0x7fff0000U;
	}
	if(vcodec_fakefw_push(h.fw,msg,msg[0],true))CHECK(false,"push a bad event");
	/* The push queued the HFI worker: once it has run, the whole system error has. */
	flush_work(&h.core->hfi.work);
	CHECK(h.core->sys_errors==1&&h.core->hfi.error==EPROTO&&!cq_has(&h,2),
		settings?"a settings change sent to an encoder is a system error":
		"a known tag with another buffer's address is a system error; the job is not completed");
	CHECK(vcodec_fakefw_live_maps(h.fw)>=1,"the slot stays mapped until the halt");
	mutex_unlock(&h.core->lock);
	flush_work(&h.core->fail_work);
	reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"nothing was unmapped while the firmware had it");
	close_harness(&h);
}

/* A start that never answers fails Configure, and every later one; close still ends the session. */
static void start_fail_tests(void){
	harness h;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session for a failed start");close_harness(&h);return;}
	h.core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(h.fw,g->start,VCODEC_FAKEFW_DROP,1);
	CHECK(configure(&h)==ETIMEDOUT,"a start that times out fails Configure");
	CHECK(configure(&h)==EIO,"and Configure again does not pretend the encoder runs");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies,"the close ends the half-started session and frees its buffers");
	close_harness(&h);
}

/* The largest size the table publishes: the host's own buffers are larger than any bound on the firmware's. */
static void largest_size_tests(void){
	harness h;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session of the largest size");close_harness(&h);return;}
	const char*level=want_level;
	want_width=want_height=8192,want_level=NULL;
	CHECK(!configure(&h),"Configure takes the largest published size");
	want_width=WIDTH,want_height=HEIGHT,want_level=level;
	close_harness(&h);
}

/*
 * The worker takes SQEs in order, so a parameter job's completion says every submit before it has returned;
 * it is the only completion, or one of those ran out of turn.
 */
static bool only_barrier(harness*h){
	aux_media_cqe c[8];
	uint64_t user;
	submit(h,AUX_MEDIA_OP_SET_PARAMS,AUX_MEDIA_SLOT_NONE,0,&user);
	return reap(h,c,ARRAY_SIZE(c),1)==1&&c[0].user_data==user&&!(c[0].flags&AUX_CQE_EVENT)&&!c[0].result;
}

/* Where in the firmware's log a command of type (on port, with first word arg) is, from at on; -1 for nowhere. */
static int fw_find(harness*h,int at,uint32_t type,uint32_t port,uint32_t arg){
	for(unsigned i=(unsigned)at;i<vcodec_fakefw_count(h->fw);i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(h->fw,i);
		if(c&&c->type==type&&c->port==port&&c->arg[0]==arg)return (int)i;
	}
	return -1;
}

/*
 * Gen2: ENCODEs queued while a drain runs wait in the host, their parameter
 * blocks with them, and go after it in order, behind the RESUME of the
 * bitstream port the drain paused (Linux iris); a flush and a halt end one
 * still waiting, once. Gen1 drains with an EOS buffer and takes input on.
 */
static void drain_defer_tests(void){
	harness h;
	aux_media_cqe c[16];
	uint64_t bs[4],frame[6],drain;
	const aux_media_cqe*e;
	vcodec_fakefw_stats st;
	int d_at,r_at,f_at,b_at;
	unsigned n;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session to drain");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_reset_log(h.fw);
	/* A frame in, no bitstream slot: the DRAIN waits for one. */
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1000,&frame[0]);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK(n==1&&by_user(c,n,frame[0]),"the frame is taken");
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(1),AUX_MEDIA_SLOT_NONE,0,2000,
		&(aux_media_enc_frame){.flags=AUX_MEDIA_ENC_FRAMERATE,.framerate_num=25,.framerate_den=1},&frame[1]);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(2),3000,&frame[2]);
	CHECK(only_barrier(&h),"the DRAIN and the ENCODEs are submitted, none is complete");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(!st.input_mid_drain&&!fw_sent(&h,HFI2_PROP_FRAME_RATE,NULL),
		"ENCODEs during a drain wait in the host, their frame rate too");
	for(unsigned i=0;i<2;i++)submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,(uint16_t)i,0,&bs[i]);
	n=reap(&h,c,ARRAY_SIZE(c),5);
	CHECK((e=by_user(c,n,bs[0]))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==1000&&(e=by_user(c,n,bs[1]))&&
		(e->flags&AUX_CQE_EOS)&&!(e->flags&AUX_CQE_FRAME)&&(e=by_user(c,n,drain))&&!e->result,
		"the drain ends with what came before it");
	CHECK(by_user(c,n,frame[1])&&!by_user(c,n,frame[1])->result&&by_user(c,n,frame[2])&&!by_user(c,n,frame[2])->result,
		"then the waiting frames go");
	for(unsigned i=2;i<4;i++)submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,(uint16_t)i,0,&bs[i]);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,bs[2]))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==2000&&(e=by_user(c,n,bs[3]))&&
		(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==3000,"and code in the order they came");
	d_at=fw_find(&h,0,HFI2_CMD_DRAIN,HFI2_PORT_RAW,0);
	r_at=fw_find(&h,0,HFI2_CMD_RESUME,HFI2_PORT_BITSTREAM,HFI2_CMD_DRAIN);
	f_at=fw_find(&h,0,HFI2_PROP_FRAME_RATE,HFI2_PORT_BITSTREAM,25U<<16);
	b_at=fw_find(&h,d_at<0?0:d_at,HFI2_CMD_BUFFER,HFI2_PORT_RAW,HFI2_BUFFER_RAW);
	CHECK(d_at>=0&&r_at>d_at&&f_at>r_at&&b_at>f_at&&fw_find(&h,r_at+1,HFI2_CMD_RESUME,HFI2_PORT_BITSTREAM,HFI2_CMD_DRAIN)<0&&
		fw_find(&h,0,HFI2_CMD_RESUME,HFI2_PORT_RAW,HFI2_CMD_DRAIN)<0,
		"after the drain: one RESUME of the bitstream port, the frame rate, then the frame");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(!st.input_mid_drain&&!st.bad_resume&&!st.bad_commands,"no input reached a draining firmware, no stray RESUME");
	/* A pair waiting for a drain, then a flush: it ends once, cancelled; encoding goes on. */
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(3),4000,&frame[3]);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(4),0,0,5000,NULL,&frame[4]);
	CHECK(only_barrier(&h)&&vcodec_fakefw_live_maps(h.fw)>=2,"a pair waits for the drain, mapped");
	CHECK(!flush(&h),"Flush");
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,frame[4]))&&e->result==-ECANCELED&&count_user(c,n,frame[4])==1&&
		(e=by_user(c,n,drain))&&e->result==-ECANCELED,"the flush ends the waiting pair and the DRAIN, once");
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,1,0,&bs[1]);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(5),6000,&frame[5]);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,bs[1]))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==6000&&!vcodec_fakefw_get_stats(h.fw).bad_resume,
		"frames code after the flush, nothing resumed that the flush had stopped");
	/* One waiting when the VPU fails: neither completed nor unmapped before the halt, then ended once. */
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),7000,&frame[0]);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(1),8000,&frame[1]);
	CHECK(only_barrier(&h),"the frame waits for the drain");
	mutex_lock(&h.core->lock);
	vcodec_fakefw_irq(h.fw,VCODEC_IRQ_WATCHDOG);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(event(c,n,AUX_MEDIA_EVENT_ERROR)&&by_user(c,n,drain)&&by_user(c,n,drain)->result==-ECANCELED&&
		!by_user(c,n,frame[1]),"a system error cancels the DRAIN; the waiting frame waits for the halt");
	mutex_unlock(&h.core->lock);
	flush_work(&h.core->fail_work);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	CHECK((e=by_user(c,n,frame[1]))&&e->result==-ESHUTDOWN&&count_user(c,n,frame[1])==1,"after the halt it ends, once");
	media_session_close(h.session);
	h.session=NULL;
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(wait_until(maps_at,&h,0)&&!st.dma_after_unmap&&!st.bad_unmaps,"everything is unmapped once");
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

/* In an ENCODE, its raw frame mapped and not given (its bitstream half given): a watchdog, the halt, the completions. */
static void halt_in_encode(vcodec_inst*inst){
	vcodec_test_submit_hook=NULL;
	vcodec_hfi_sys_error(inst->core,ETIMEDOUT);
	flush_work(&inst->core->fail_work);
	/* The work itself waits for the control lock the submit holds; another CPU's would not. */
	vcodec_test_complete_done(inst);
	hook_ran=true;
	CHECK(!cq_count(hook_harness,hook_user),"the halt and the work leave an ENCODE its submit owns alone");
}

/* Review M2: a halt never ends an encoder entry its submit owns; the job completes once, its slots unmapped once. */
static void owned_halt_tests(bool paired){
	harness h;
	aux_media_cqe c[8];
	unsigned n;
	vcodec_fakefw_stats st;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session to halt in an ENCODE");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	hook_harness=&h;
	hook_ran=false;
	vcodec_test_submit_hook=halt_in_encode;
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),paired?0:AUX_MEDIA_SLOT_NONE,0,1000,NULL,&hook_user);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	vcodec_test_submit_hook=NULL;
	CHECK(hook_ran,paired?"the halt came while the submit owned the raw half of a pair":
		"the halt came while the submit owned its raw frame");
	CHECK(count_user(c,n,hook_user)==1&&by_user(c,n,hook_user)->result<0,"the submit ends it, completed once with an error");
	media_session_close(h.session);
	h.session=NULL;
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(wait_until(maps_at,&h,0)&&!st.dma_after_unmap&&!st.bad_unmaps,"its slots are unmapped once");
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

/* Review r3 M1: a halt between an encoder close's detach and its zombie still ends what the firmware held. */
static void close_halt_tests(void){
	harness h;
	uint64_t user;
	vcodec_fakefw_stats st;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session to halt in its close");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&user);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1,0,1000,NULL,&user);
	CHECK(wait_until(fw_has,&h,3)&&vcodec_fakefw_live_maps(h.fw)>=3,"the firmware holds a bitstream slot and a paired frame");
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

extern void(*vcodec_test_halt_hook)(vcodec_core*core);
static harness*halt_hook_harness;
static bool halt_hook_ran;

/* In the halt, the zombies taken and the sessions not yet walked: the encoder's owner dies now. */
static void close_in_halt(vcodec_core*core){
	(void)core;
	vcodec_test_halt_hook=NULL;
	halt_hook_ran=true;
	media_session_close(halt_hook_harness->session);
	halt_hook_harness->session=NULL;
}

/* Review r4 M1: an encoder close that starts while a halt runs, and leaves the sessions before its walk, ends its jobs. */
static void halt_close_tests(void){
	harness h;
	uint64_t user;
	vcodec_fakefw_stats st;
	if(!open_harness(&h,"NV12")){CHECK(false,"open an encode session to close in a halt");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	vcodec_fakefw_reset_log(h.fw);
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&user);
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1,0,1000,NULL,&user);
	CHECK(wait_until(fw_has,&h,3)&&vcodec_fakefw_live_maps(h.fw)>=3,
		"the firmware holds a bitstream slot and a paired frame to close in a halt");
	halt_hook_harness=&h;
	halt_hook_ran=false;
	vcodec_test_halt_hook=close_in_halt;
	vcodec_hfi_sys_error(h.core,ETIMEDOUT);
	flush_work(&h.core->fail_work);
	vcodec_test_halt_hook=NULL;
	CHECK(halt_hook_ran,"the encoder close came in the halt, between the zombies and the walk");
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies,
		"an encoder close inside a running halt ends its held jobs itself, waiting for no later halt");
	st=vcodec_fakefw_get_stats(h.fw);
	CHECK(!st.dma_after_unmap&&!st.bad_unmaps,"nothing the closed encoder gave was unmapped while the firmware had it");
	close_harness(&h);
}

/* The whole system error and its recovery run while the submit owns the raw frame. */
static void recover_in_encode(vcodec_inst*inst){
	vcodec_test_submit_hook=NULL;
	vcodec_hfi_sys_error(inst->core,ETIMEDOUT);
	flush_work(&inst->core->fail_work);
	flush_delayed_work(&inst->core->recover_work);
	vcodec_fakefw_reset_log(hook_harness->fw);
	hook_ran=true;
}

/* Another session of the same core, in the failed one's place. */
static bool reopen(harness*h){
	if(h->session)media_session_close(h->session);
	h->session=NULL;
	file_unref(h->ring);
	h->ring=NULL;
	for(unsigned i=0;i<AUX_MEDIA_SLOT_MAX;i++)if(h->slot[i]){
		file_unref(h->slot[i]);
		h->slot[i]=NULL;
	}
	if(!create_session(h,"NV12"))return false;
	for(uint16_t i=0;i<BITSTREAM_SLOTS;i++)if(register_slot(h,i,bitstream_bytes()))return false;
	for(uint16_t i=0;i<FRAME_SLOTS;i++)if(register_slot(h,FRAME(i),frame_bytes()))return false;
	return !configure(h);
}

/* An ENCODE that spans the recovery gives the new firmware nothing of its dead session; a new session encodes. */
static void stale_submit_tests(bool paired){
	harness h;
	aux_media_cqe c[8];
	const aux_media_cqe*e;
	uint64_t bs,frame;
	unsigned n;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session to recover in an ENCODE");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_fakefw_hold(h.fw,true);
	hook_harness=&h;
	hook_ran=false;
	vcodec_test_submit_hook=recover_in_encode;
	submit_ex(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),paired?0:AUX_MEDIA_SLOT_NONE,0,1000,NULL,&hook_user);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	vcodec_test_submit_hook=NULL;
	CHECK(hook_ran&&h.core->state==VCODEC_CORE_ON,"the core recovered while the ENCODE ran");
	CHECK(count_user(c,n,hook_user)==1&&(e=by_user(c,n,hook_user))&&e->result==-ESHUTDOWN,"its job ends with ESHUTDOWN, once");
	CHECK(!vcodec_fakefw_count(h.fw),"the recovered firmware hears nothing of the dead session");
	vcodec_fakefw_hold(h.fw,false);
	if(!reopen(&h)){CHECK(false,"open a session after the recovery");close_harness(&h);return;}
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),2000,&frame);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,bs))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==2000&&(e=by_user(c,n,frame))&&!e->result,
		"the new session encodes on the recovered firmware");
	close_harness(&h);
}

/* A stop and a start with no system error: the old session sends nothing more, a new one encodes. */
static void restart_tests(void){
	harness h;
	aux_media_cqe c[8];
	const aux_media_cqe*e;
	uint64_t bs,frame;
	unsigned n;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session to restart under");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	vcodec_core_stop(h.core);
	CHECK(!vcodec_core_start(h.core)&&h.core->state==VCODEC_CORE_ON,"the core starts again");
	vcodec_fakefw_reset_log(h.fw);
	media_session_close(h.session);
	h.session=NULL;
	CHECK(!vcodec_fakefw_count(h.fw),"the restarted firmware hears nothing of the old session");
	if(!reopen(&h)){CHECK(false,"open a session after the restart");close_harness(&h);return;}
	CHECK(vcodec_fakefw_count(h.fw),"the new session's commands go out");
	submit(&h,AUX_MEDIA_OP_GIVE_BITSTREAM,0,0,&bs);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),3000,&frame);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK(count_user(c,n,bs)==1&&(e=by_user(c,n,bs))&&(e->flags&AUX_CQE_FRAME)&&e->pts_or_event==3000&&
		count_user(c,n,frame)==1&&(e=by_user(c,n,frame))&&!e->result,"the new session encodes after the restart");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0)&&!h.core->zombies&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap&&
		!vcodec_fakefw_get_stats(h.fw).bad_unmaps,"every buffer is unmapped once");
	close_harness(&h);
}

/* Gen2: a core stopped with no system error ends an ENCODE waiting for a drain with ESHUTDOWN too. */
static void stop_deferred_tests(void){
	harness h;
	aux_media_cqe c[8];
	const aux_media_cqe*e;
	uint64_t first,frame,drain;
	unsigned n;
	if(g->soc->hfi!=VCODEC_HFI_GEN2)return;
	if(!open_harness(&h,"NV12")){CHECK(false,"open a session to stop with input waiting");close_harness(&h);return;}
	CHECK(!configure(&h),"configure");
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(0),1000,&first);
	n=reap(&h,c,ARRAY_SIZE(c),1);
	submit(&h,AUX_MEDIA_OP_DRAIN,AUX_MEDIA_SLOT_NONE,0,&drain);
	submit(&h,AUX_MEDIA_OP_ENCODE,FRAME(1),2000,&frame);
	CHECK(only_barrier(&h),"the frame waits for the drain");
	vcodec_core_stop(h.core);
	n=reap(&h,c,ARRAY_SIZE(c),2);
	CHECK((e=by_user(c,n,frame))&&e->result==-ESHUTDOWN&&count_user(c,n,frame)==1,"the stop ends the waiting frame, once");
	media_session_close(h.session);
	h.session=NULL;
	CHECK(wait_until(maps_at,&h,0)&&!vcodec_fakefw_get_stats(h.fw).dma_after_unmap,"everything is unmapped");
	close_harness(&h);
}

static int vcodec_enc_selftest(void){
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
		setup_tests();
		param_tests();
		dynamic_tests();
		drain_defer_tests();
		level_tests();
		bad_event_tests(false);
		bad_event_tests(true);
		start_fail_tests();
		largest_size_tests();
		small_tests();
		format_tests();
		owner_death_tests(false);
		owner_death_tests(true);
		sys_error_tests();
		session_error_tests();
		overflow_tests();
		hevc_tests();
		owned_halt_tests(false);
		owned_halt_tests(true);
		close_halt_tests();
		halt_close_tests();
		stale_submit_tests(false);
		stale_submit_tests(true);
		stop_deferred_tests();
		restart_tests();
		CHECK(!vcodec_test_jobs_unlocked,"every job entry was read and written under jobs_lock");
	}
	task_current()->files=old;
	fdtable_unref(files);
	log_info("vcodec encode: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_enc,"qcom-vcodec-enc","Qualcomm video codec encode sessions on the fake firmware",
	vcodec_enc_selftest,SELFTEST_DEFAULT);
