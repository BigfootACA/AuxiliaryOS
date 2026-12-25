// SPDX-License-Identifier: GPL-2.0-only
/*
 * Decode and encode sessions on the media core (design §1, §7.2). One HFI
 * session per media session: Configure opens it and starts it, DECODE and
 * GIVE_FRAME (or ENCODE and GIVE_BITSTREAM) hand slots to the firmware,
 * DRAIN empties the pipeline, and the firmware's messages complete the
 * jobs. A job's slot stays mapped for the VPU until the firmware gave the
 * buffer back, or the VPU is halted (review item 5); until then the job is
 * not completed, so the media core keeps the slot's pages. Recovery is F.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/media/core.h>
#include<kernel/media/params.h>
#include"bufsize.h"

#define JOBS 64U
#define DRAIN_ADDR_NONE 0
/* What the stream settings may be before the firmware said, when Config does not. */
#define DEFAULT_WIDTH 1920U
#define DEFAULT_HEIGHT 1080U

typedef struct dec_job{
	media_job*job;
	vcodec_slot_map map;
	vcodec_buf_kind kind;
	uint16_t slot;
	bool held;			/* the firmware has it */
	bool parked;			/* a frame waiting for the output port, or deferred input */
	bool deferred;			/* gen2 input queued during a drain: sent once it ended */
	uint32_t seq;			/* the order deferred input came in */
	bool done;			/* ended: complete_done() completes it */
	int result;
	uint32_t flags,aux32;
	uint64_t pts;
	uint16_t cqe_slot;
	uint8_t pair;			/* ENCODE with a bitstream slot: the other half's tag */
}dec_job;

/*
 * Locking (review M2). Order: lock, then core->inst_lock, then
 * hfi.session_lock, then jobs_lock (core->lock, when taken, comes between
 * lock and inst_lock); jobs_lock is innermost, nothing is taken or waited
 * for under it, and nothing takes lock under inst_lock.
 *
 * lock, a mutex, orders the control operations: configure, submit, drain,
 * flush, close and the deferred work hold it for the control state, ibuf[]
 * and the commands they send. The HFI worker and the halt never take it,
 * and nothing that holds it waits for the work (close cancels the work
 * before it takes lock), so a command sent under lock is always answered.
 *
 * jobs_lock protects jobs[] and every field of an entry, the drain, the
 * failure, dpb_back, drained and halted. An entry is touched only through
 * job_at() with jobs_lock held; past the unlock only a copy is used. Its
 * life, each step under jobs_lock:
 *   free -> owned      take_tag(), by the control path under lock
 *   owned -> held      queue_job(), before the send; a failed send makes it
 *                      owned again, unless a halt ended it meanwhile
 *   owned <-> parked   queue_frame_locked(), unpark_locked(), under lock; and
 *                      gen2 input (ENCODE, DECODE) submitted while a drain
 *                      runs: defer_locked(), then undefer_locked() once the
 *                      drain ended, before any later input, under lock
 *   held -> held       the worker sends back a frame not to be shown
 *   held -> done       the worker when the firmware gives it back; the halt
 *   parked -> done     cancel_parked(); the halt, after which none is parked
 *   owned -> done      its owner, when it cannot give it (unpark, or an
 *                      ENCODE whose bitstream half the firmware has)
 *   owned -> free      drop_tag(), its owner; the media core completes it
 *   done -> free       complete_done() alone, which completes the job; an
 *                      ENCODE's pair of entries once both are done
 * Only its owner ends an owned entry, so every job is completed once.
 *
 * Close and the halt: core->halts, under inst_lock, is odd while a halt
 * runs. The halt takes core->zombies and makes halts odd in one inst_lock
 * section, walks hfi.sessions, then makes it even under inst_lock. Close
 * reads halts under inst_lock before it stops the session, detaches, and
 * becomes a zombie under inst_lock only if halts was even then and is
 * unchanged; otherwise a halt ran or was running since, may have found it
 * in neither list, and the VPU holds nothing of it any more: close ends
 * its jobs itself.
 */
typedef struct vcodec_dec{
	vcodec_inst inst;
	struct media_session*session;
	mutex lock;			/* control operations: never taken by the HFI worker or the halt */
	spinlock jobs_lock;		/* jobs[] and their fields, drain, failure, dpb_back, drained, halted */
	dec_job jobs[JOBS];		/* a tag is the index plus one */
	media_job*drain;
	int drain_result;
	bool drain_done;
	work_struct work;
	/* Settings the firmware sent, for the deferred work. */
	vcodec_event settings;
	bool settings_pending;
	int fail_error;			/* to report from the work */
	bool hw_failed;			/* the firmware or the core failed the session (jobs_lock) */
	bool halted;			/* the VPU is halted: nothing internal is the firmware's (jobs_lock) */
	uint32_t dpb_back;		/* gen1: DPB entries the firmware gave back, by ibuf index (jobs_lock) */
	uint64_t dpb_back_iova[VCODEC_MAX_IBUFS];
	bool opened,input_started,output_started,output_configured;
	bool reconfig;			/* a source change is out; frames wait for Configure */
	bool drained;			/* gen2: a drain ended, RESUME before more input */
	bool failed;
	bool hold_dpb;			/* gen1: a returned DPB stays out until the settings or a stop settle */
	bool zombie;			/* closed, buffers wait for the VPU halt */
	bool closing;			/* close took over the internal buffers (lock) */
	bool core_held;			/* holds the core up, from Configure to close (design §11) */
	uint32_t width,height,color;	/* the output the client configured */
	uint32_t dpb_count;
	/* Encoder: the stream Config asked for, and what a slot must hold. */
	uint32_t rc,bitrate,gop,fps_q16,profile,level;
	uint32_t qp[3],qp_min,qp_max;	/* I, P, B; the range for every type */
	bool qp_set,qp_range_set;	/* Config named them */
	uint32_t ltr_count;		/* long-term references Config asked for */
	uint32_t core_id;		/* gen1: the video core it runs on, 0 before */
	uint64_t core_mbps;		/* and the load it put there */
	uint32_t raw_need,bs_need;
	bool enc_ready;			/* set up and started: a failed start stays failed */
	/* Raw frames queued, and their count when the pipeline was last empty (jobs_lock). */
	uint32_t enc_frames,enc_idle_at,enc_drain_at;
	uint32_t defer_seq;		/* the last deferred input's order (jobs_lock) */
	struct vcodec_dec*next_zombie;
}vcodec_dec;

static vcodec_dec*dec_of(vcodec_inst*inst){
	return container_of(inst,vcodec_dec,inst);
}

static bool gen1(const vcodec_dec*d){
	return d->inst.core->soc->hfi==VCODEC_HFI_GEN1;
}

/* The format the frames are written in, at least as large as gen1's OUTPUT2 requirement (review M7). */
static uint32_t frame_size(const vcodec_dec*d){
	uint32_t size=vcodec_frame_layout_of(d->inst.core->soc->hfi,d->color,d->width,d->height).size;
	for(unsigned i=0;gen1(d)&&i<d->inst.nreq;i++)
		if(d->inst.req[i].kind==VCODEC_BUF_RAW_SECONDARY)size=MAX(size,d->inst.req[i].size);
	return size;
}

/* The smallest bitstream slot the firmware is told about (iris and venus sizeimage). */
static uint32_t bitstream_size(const vcodec_dec*d){
	if(gen1(d))return vcodec_gen1_bitstream_size(d->width,d->height);
	return vcodec_gen2_bitstream_size(&d->inst.geom,d->inst.core->soc->max_mbpf);
}

static int queue_frame_locked(vcodec_dec*d,unsigned index);
static void undefer_locked(vcodec_dec*d);

/* Failed, as the control side sees it: by its own hand, or recorded by the worker or the core. */
static bool failed(vcodec_dec*d){
	bool hw;
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	hw=d->hw_failed;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return d->failed||hw;
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Selftests: entries touched without jobs_lock (review M2); stays 0. */
unsigned vcodec_test_jobs_unlocked;
/* Selftests: runs while a submit owns a mapped entry it has not given yet. */
void(*vcodec_test_submit_hook)(vcodec_inst*inst);
/* Selftests: runs while a close is detached and not yet a zombie. */
void(*vcodec_test_close_hook)(vcodec_inst*inst);
/* Selftests: runs in a halt with the zombies taken, before it walks the sessions. */
void(*vcodec_test_halt_hook)(vcodec_core*core);
/* Selftests: runs in the deferred work before and after it completes jobs, with the session it will use. */
void(*vcodec_test_work_hook)(struct media_session*session,bool completed);
#endif

/* The one way to an entry: with jobs_lock held, checked in selftest builds. */
static dec_job*job_at(vcodec_dec*d,unsigned index){
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(!spinlock_locked(&d->jobs_lock))__atomic_add_fetch(&vcodec_test_jobs_unlocked,1,__ATOMIC_RELAXED);
#endif
	return &d->jobs[index];
}

/* finish: the pts of the job's own SQE, the job's own slot. */
#define JOB_PTS UINT64_MAX
#define JOB_SLOT 0xfffeU

/* Mark an entry done, jobs_lock held; complete_done() completes it from the work. */
static void finish_locked(vcodec_dec*d,unsigned index,int result,uint32_t flags,uint64_t pts,uint16_t slot,uint32_t aux32){
	dec_job*j=job_at(d,index);
	if(!j->job||j->done)return;
	j->done=true;
	j->held=j->parked=false;
	j->result=result;
	j->flags=flags;
	j->pts=pts==JOB_PTS?media_job_sqe(j->job)->pts:pts;
	j->cqe_slot=slot==JOB_SLOT?j->slot:slot;
	j->aux32=aux32;
}

/*
 * Jobs are completed by complete_done(), never under the control lock nor in
 * the HFI worker: the media core calls configure with its session lock held,
 * and completing takes that lock.
 */
static void finish(vcodec_dec*d,unsigned index,int result,uint32_t flags,uint64_t pts,uint16_t slot,uint32_t aux32){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	finish_locked(d,index,result,flags,pts,slot,aux32);
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	queue_work(system_wq,&d->work);
}

/* Take an entry back before the firmware had it: cleared, then unmapped from the copy. */
static void drop_tag(vcodec_dec*d,unsigned index){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	dec_job j=*job_at(d,index);
	*job_at(d,index)=(dec_job){0};
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	vcodec_buffers_unmap_slot(&d->inst,&j.map);
}

/* Map a job's slot for the VPU; the mapping goes into the entry under the lock. */
static int map_tag(vcodec_dec*d,media_job*job,unsigned index,uint16_t slot,bool device_writes,uint64_t need){
	vcodec_slot_map m={0};
	uintn_t f;
	int r=vcodec_buffers_map_slot(&d->inst,job,slot,device_writes,need,&m);
	if(r)return r;
	f=spinlock_lock_irqsave(&d->jobs_lock);
	job_at(d,index)->map=m;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return 0;
}

static void complete_done(vcodec_dec*d){
	media_job*drain=NULL;
	int drain_result=0;
	uintn_t f;
	for(unsigned i=0;i<JOBS;i++){
		dec_job j,p={0};
		const dec_job*out;
		f=spinlock_lock_irqsave(&d->jobs_lock);
		j=*job_at(d,i);
		/* A pair completes once, when both halves are done. */
		if(j.job&&j.done&&j.pair&&!job_at(d,j.pair-1U)->done)j.done=false;
		if(j.job&&j.done){
			if(j.pair){
				p=*job_at(d,j.pair-1U);
				*job_at(d,j.pair-1U)=(dec_job){0};
			}
			*job_at(d,i)=(dec_job){0};
		}
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		if(!j.job||!j.done)continue;
		/* The firmware gave it back, or the VPU is halted: unmap, then let the core unpin. */
		vcodec_buffers_unmap_slot(&d->inst,&j.map);
		if(p.job)vcodec_buffers_unmap_slot(&d->inst,&p.map);
		out=p.job&&p.kind==VCODEC_BUF_BITSTREAM?&p:&j;
		media_job_complete(j.job,j.result<0?j.result:p.result<0?p.result:out->result,out->flags,out->pts,
			out->cqe_slot,0,out->aux32);
	}
	f=spinlock_lock_irqsave(&d->jobs_lock);
	if(d->drain_done){
		drain=d->drain;
		drain_result=d->drain_result;
		d->drain=NULL;
		d->drain_done=false;
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(drain)media_job_complete(drain,drain_result,drain_result?0:AUX_CQE_EOS,media_job_sqe(drain)->pts,AUX_MEDIA_SLOT_NONE,0,0);
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Selftests: the work's completions, run from a hook as another CPU would run them. */
void vcodec_test_complete_done(vcodec_inst*inst){
	complete_done(dec_of(inst));
}
#endif

static int take_tag(vcodec_dec*d,media_job*job,vcodec_buf_kind kind,uint16_t slot,unsigned*index){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	for(unsigned i=0;i<JOBS;i++)if(!job_at(d,i)->job){
		*job_at(d,i)=(dec_job){.job=job,.kind=kind,.slot=slot};
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		*index=i;
		return 0;
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return EBUSY;
}

/* What the firmware is given for an entry, jobs_lock held. */
static vcodec_hfi_buf job_buf_locked(vcodec_dec*d,unsigned index,uint32_t data_size,uint64_t pts){
	const dec_job*j=job_at(d,index);
	/* The firmware reads 256-byte units of a bitstream: round the size, inside the mapped pages. */
	return (vcodec_hfi_buf){
		.type=j->kind,.index=index+1U,.iova=j->map.iova,.size=(uint32_t)MIN(round_up(j->map.size,256U),(uint64_t)j->map.span),
		.data_size=data_size,.timestamp=pts,
	};
}

/*
 * Give an owned entry to the firmware, under lock. On an error it is the
 * caller's again, to drop or end; 0 when the firmware has it, or when a halt
 * ended it while the send failed (complete_done() completes it then).
 */
static int queue_job(vcodec_dec*d,unsigned index,uint32_t data_size,uint64_t pts){
	vcodec_hfi_buf b;
	media_job*job;
	uintn_t f;
	dec_job*j;
	int r;
	f=spinlock_lock_irqsave(&d->jobs_lock);
	j=job_at(d,index);
	if(!j->job||j->held||j->parked||j->done){
		/* Not owned: not the caller's to give. */
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		return EINVAL;
	}
	job=j->job;
	b=job_buf_locked(d,index,data_size,pts);
	j->held=true;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(!(r=d->inst.core->hfi_ops->session_queue(&d->inst,&b)))return 0;
	f=spinlock_lock_irqsave(&d->jobs_lock);
	j=job_at(d,index);
	if(j->job==job&&j->held)j->held=false;
	else r=0;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return r;
}

static int queue_internal(vcodec_dec*d,vcodec_buf_kind kind){
	for(unsigned i=0;i<d->inst.nibuf;i++){
		vcodec_ibuf*ib=&d->inst.ibuf[i];
		vcodec_hfi_buf b={.type=ib->kind,.index=i,.iova=ib->iova,.size=ib->size};
		int r;
		if((int)kind>=0&&ib->kind!=kind)continue;
		if(ib->queued)continue;
		if((r=d->inst.core->hfi_ops->session_queue(&d->inst,&b)))return r;
		ib->queued=true;
	}
	return 0;
}

/*
 * Gen2: a drain the firmware has not finished (jobs_lock). Input queued now
 * would reach a pipeline being emptied; it waits in the host instead.
 */
static bool draining_locked(vcodec_dec*d){
	return !gen1(d)&&d->drain&&!d->drain_done;
}

/* Owned -> parked until the drain ends, after every input deferred before it (jobs_lock). */
static void defer_locked(vcodec_dec*d,unsigned index){
	dec_job*j=job_at(d,index);
	j->parked=j->deferred=true;
	j->seq=++d->defer_seq;
}

/*
 * After a gen2 drain the firmware's output port waits for RESUME with
 * CMD_DRAIN (Linux iris_venc_start_cmd and iris_vdec_start_cmd resume
 * the port DRAIN_LAST paused): sent before the next input, under lock.
 */
static int resume_drained_locked(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	bool drained=d->drained;
	int r;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(!drained)return 0;
	r=ops->session_continue?ops->session_continue(&d->inst):0;
	f=spinlock_lock_irqsave(&d->jobs_lock);
	if(!r)d->drained=false;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return r;
}

static void update_geom(vcodec_dec*d){
	vcodec_core*core=d->inst.core;
	d->inst.geom.width=d->width;
	d->inst.geom.height=d->height;
	d->inst.geom.ten_bit=d->color==VCODEC_COLOR_P010;
	d->inst.geom.split=true;
	d->inst.geom.num_vpp=core->soc->num_vpp;
}

static uint32_t output_min(vcodec_dec*d){
	if(gen1(d)){
		for(unsigned i=0;i<d->inst.nreq;i++)
			if(d->inst.req[i].kind==VCODEC_BUF_RAW_SECONDARY&&d->inst.req[i].count_min)return d->inst.req[i].count_min;
		return 4;
	}
	return vcodec_gen2_output_min(&d->inst.geom);
}

/* Gen2 input side: properties, settings-change subscription, internal buffers, START (Linux iris_vdec). */
static int start_input_gen2(vcodec_dec*d){
	static const vcodec_prop change[]={
		VCODEC_PROP_RESOLUTION,VCODEC_PROP_CROP,VCODEC_PROP_BIT_DEPTH,VCODEC_PROP_CODED_FRAMES,
		VCODEC_PROP_MIN_OUTPUT_COUNT,VCODEC_PROP_POC,VCODEC_PROP_PROFILE,VCODEC_PROP_LEVEL,VCODEC_PROP_COLOR_INFO,
	};
	static const vcodec_prop info[]={VCODEC_PROP_PICTURE_TYPE,VCODEC_PROP_NO_OUTPUT};
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	uint32_t res=d->width<<16|d->height,stage=2,pipes=inst->core->soc->num_vpp?:1U;
	int r;
	if((r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RESOLUTION,&res,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_NONE,VCODEC_PROP_STAGE,&stage,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_NONE,VCODEC_PROP_PIPE,&pipes,1))||
	   (r=ops->session_subscribe(inst,VCODEC_PORT_BITSTREAM,true,change,ARRAY_SIZE(change)))||
	   (r=ops->session_subscribe(inst,VCODEC_PORT_RAW,false,info,ARRAY_SIZE(info))))return r;
	if(!inst->nibuf&&(r=vcodec_buffers_alloc_internal(inst)))return r;
	if((r=queue_internal(d,(vcodec_buf_kind)-1)))return r;
	return ops->session_start(inst,VCODEC_PORT_BITSTREAM);
}

/*
 * A new stream size: the firmware gives back what was sized for the old one and gets buffers for the new, the
 * persistent ones apart (Linux venus_helper_intbufs_realloc, iris_alloc_and_queue_input_int_bufs).
 */
static int realloc_internal(vcodec_dec*d){
	static const vcodec_buf_kind sized[]={
		VCODEC_BUF_SCRATCH,VCODEC_BUF_SCRATCH_1,VCODEC_BUF_SCRATCH_2,VCODEC_BUF_BIN,VCODEC_BUF_COMV,
		VCODEC_BUF_NON_COMV,VCODEC_BUF_LINE,
	};
	vcodec_inst*inst=&d->inst;
	int r;
	for(size_t k=0;k<ARRAY_SIZE(sized);k++){
		for(unsigned i=0;i<inst->nibuf;i++){
			vcodec_ibuf*ib=&inst->ibuf[i];
			vcodec_hfi_buf b={.type=ib->kind,.index=i,.iova=ib->iova,.size=ib->size,.flags=VCODEC_BUF_F_RELEASE};
			if(ib->kind!=sized[k]||!ib->queued)continue;
			if((r=inst->core->hfi_ops->session_queue(inst,&b)))return r;
			ib->queued=false;
		}
		vcodec_buffers_free_kind(inst,sized[k]);
	}
	if((r=vcodec_buffers_alloc_internal(inst)))return r;
	return queue_internal(d,(vcodec_buf_kind)-1);
}

/* Gen2 output side: the frame layout, OPB on, the DPB, then START or RESUME. */
static int start_output_gen2(vcodec_dec*d,bool resume){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	vcodec_frame_layout l=vcodec_frame_layout_of(VCODEC_HFI_GEN2,d->color,d->width,d->height);
	/* The byte stride of both planes and their scanlines, the chroma half as tall (review M4). */
	uint32_t color=d->color,on=1;
	uint32_t stride[2]={l.stride<<16|l.scanlines,l.stride<<16|(l.scanlines/2U)};
	uint32_t count=vcodec_gen2_dec_count(&inst->geom,VCODEC_BUF_DPB),size=vcodec_gen2_dec_size(&inst->geom,VCODEC_BUF_DPB);
	int r;
	if((r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_COLOR_FORMAT,&color,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_STRIDE_SCANLINE,stride,2))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_OPB_ENABLE,&on,1)))return r;
	/* The old DPB is the firmware's until it answers its release. */
	for(unsigned i=0;i<inst->nibuf;i++){
		vcodec_ibuf*ib=&inst->ibuf[i];
		vcodec_hfi_buf b={.type=ib->kind,.index=i,.iova=ib->iova,.size=ib->size,.flags=VCODEC_BUF_F_RELEASE};
		if(ib->kind!=VCODEC_BUF_DPB||!ib->queued)continue;
		if((r=ops->session_queue(inst,&b)))return r;
		ib->queued=false;
	}
	vcodec_buffers_free_kind(inst,VCODEC_BUF_DPB);
	if(d->reconfig&&(r=realloc_internal(d)))return r;
	if((r=vcodec_buffers_alloc_dpb(inst,count,size))||(r=queue_internal(d,VCODEC_BUF_DPB)))return r;
	return resume?ops->session_resume(inst,VCODEC_PORT_RAW):ops->session_start(inst,VCODEC_PORT_RAW);
}

/* Gen1 (venus vdec_output_conf): OPB on OUTPUT2, a UBWC DPB on OUTPUT, internal buffers, then the session starts. */
static int start_gen1(vcodec_dec*d,bool resume){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	uint32_t res=d->width<<16|d->height,color=d->color,dpb=d->color==VCODEC_COLOR_P010?VCODEC_COLOR_TP10_UBWC:VCODEC_COLOR_NV12_UBWC;
	uint32_t off[2]={0,0},on[2]={1,1},dpb_count=0,dpb_size=vcodec_gen1_dpb_size(color==VCODEC_COLOR_P010,d->width,d->height);
	int r;
	if((r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RESOLUTION,&res,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_STREAM_ENABLE,off,2))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW_SECONDARY,VCODEC_PROP_STREAM_ENABLE,on,2))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW_SECONDARY,VCODEC_PROP_COLOR_FORMAT,&color,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_COLOR_FORMAT,&dpb,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW_SECONDARY,VCODEC_PROP_RESOLUTION,&res,1)))return r;
	if(!resume&&(r=ops->session_subscribe(inst,VCODEC_PORT_BITSTREAM,true,NULL,0)))return r;
	if((r=ops->session_requirements(inst,inst->req,ARRAY_SIZE(inst->req),&inst->nreq)))return r;
	/* Without the frames' requirement no slot can be checked against it: the answer is incomplete. */
	r=EPROTO;
	for(unsigned i=0;i<inst->nreq;i++)if(inst->req[i].kind==VCODEC_BUF_RAW_SECONDARY)r=0;
	if(r)return r;
	/* OUTPUT carries the DPB in split mode: as many as the firmware asks, at least as large. */
	for(unsigned i=0;i<inst->nreq;i++)if(inst->req[i].kind==VCODEC_BUF_DPB){
		dpb_count=inst->req[i].count_actual?:inst->req[i].count_min;
		dpb_size=MAX(dpb_size,inst->req[i].size);
	}
	if(!resume){
		if((r=vcodec_buffers_alloc_internal(inst))||(r=queue_internal(d,(vcodec_buf_kind)-1)))return r;
		if((r=ops->session_start(inst,VCODEC_PORT_BITSTREAM)))return r;
	}
	for(unsigned i=0;i<inst->nibuf;i++)if(inst->ibuf[i].kind==VCODEC_BUF_DPB&&inst->ibuf[i].queued)return EBUSY;
	vcodec_buffers_free_kind(inst,VCODEC_BUF_DPB);
	if(d->reconfig&&(r=realloc_internal(d)))return r;
	if((r=vcodec_buffers_alloc_dpb(inst,dpb_count,dpb_size))||
	   (r=queue_internal(d,VCODEC_BUF_DPB)))return r;
	__atomic_store_n(&d->hold_dpb,false,__ATOMIC_RELEASE);
	return resume?ops->session_resume(inst,VCODEC_PORT_RAW):0;
}

/* Frames parked while the output port was not running go to the firmware now. */
static void unpark_locked(vcodec_dec*d){
	uint64_t parked=0;
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	for(unsigned i=0;i<JOBS;i++){
		dec_job*j=job_at(d,i);
		if(j->job&&j->parked&&!j->deferred&&!j->done)j->parked=false,parked|=1ULL<<i;
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	for(unsigned i=0;i<JOBS;i++){
		int r;
		if(parked&(1ULL<<i)&&(r=queue_frame_locked(d,i)))finish(d,i,-r,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
	}
}

static int queue_frame_locked(vcodec_dec*d,unsigned index){
	if(!d->output_started||d->reconfig){
		bool halted;
		uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
		/* A halt's walk has passed: nothing would end a frame parked now. */
		if(!(halted=d->halted))job_at(d,index)->parked=true;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		return halted?ESHUTDOWN:0;
	}
	return queue_job(d,index,0,0);
}

/*
 * The stream's settings arrived (worker context, deferred here): the first
 * time they start the output side when they match what was configured,
 * otherwise, as later changes do, they become a source change and wait for
 * Configure. Gen1 calls a change that still fits sufficient and goes on.
 */
static int settings_locked(vcodec_dec*d,const vcodec_event*ev,bool*change,uint32_t*min){
	vcodec_inst*inst=&d->inst;
	bool same=ev->width==d->width&&ev->height==d->height;
	int r=0;
	if(ev->min_buffers)inst->geom.fw_min_count=ev->min_buffers;
	if(ev->bit_depth)inst->geom.ten_bit=ev->bit_depth>8;
	if(same&&(!d->output_started||!gen1(d)||ev->sufficient)){
		if(gen1(d)){
			__atomic_store_n(&d->hold_dpb,false,__ATOMIC_RELEASE);
			r=queue_internal(d,VCODEC_BUF_DPB);
			if(!r&&d->output_started)r=inst->core->hfi_ops->session_resume(inst,VCODEC_PORT_RAW);
		}
		else r=start_output_gen2(d,d->output_started);
		if(!r){
			d->output_started=true;
			unpark_locked(d);
		}
	}else{
		d->reconfig=true;
		d->width=ev->width;
		d->height=ev->height;
		update_geom(d);
		*change=true;
		*min=MAX(output_min(d),ev->min_buffers);
	}
	return r;
}

static void dec_work(work_struct*work){
	vcodec_dec*d=container_of(work,vcodec_dec,work);
	vcodec_event ev;
	bool pending,change=false;
	uint32_t min=0;
	int r=0,fail;
	uintn_t f;
	uint32_t back;
	bool halted,hw;
	struct media_session*s;
	/*
	 * A reference of the work's own, taken while the close has not dropped the pointer: complete_done() may
	 * end the last job that kept the session, and a zombie's close returns with this work still queued.
	 */
	f=spinlock_lock_irqsave(&d->jobs_lock);
	if((s=d->session))media_session_get(s);
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_work_hook)vcodec_test_work_hook(s,false);
#endif
	complete_done(d);
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_work_hook)vcodec_test_work_hook(s,true);
#endif
	f=spinlock_lock_irqsave(&d->jobs_lock);
	fail=d->fail_error;
	d->fail_error=0;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(fail&&s)media_session_fail(s,fail);
	mutex_lock_uninterruptible(&d->lock);
	f=spinlock_lock_irqsave(&d->jobs_lock);
	pending=d->settings_pending;
	ev=d->settings;
	d->settings_pending=false;
	back=d->dpb_back;
	d->dpb_back=0;
	halted=d->halted;
	hw=d->hw_failed;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(hw)d->failed=true;
	/* Halted: nothing internal is the firmware's any more. */
	for(unsigned i=0;halted&&i<d->inst.nibuf;i++)d->inst.ibuf[i].queued=false;
	/* Gen1: the DPB the firmware gave back goes straight back, unless a change holds it or close took it. */
	for(unsigned i=0;!halted&&!d->closing&&back&&i<d->inst.nibuf;i++){
		vcodec_ibuf*ib=&d->inst.ibuf[i];
		vcodec_hfi_buf b={.type=ib->kind,.index=i,.iova=ib->iova,.size=ib->size};
		if(!(back&BIT(i)))continue;
		if(ib->kind!=VCODEC_BUF_DPB||!ib->queued||(uint32_t)ib->iova!=(uint32_t)d->dpb_back_iova[i]){
			/* Not a buffer the firmware had: it is confused. */
			vcodec_hfi_sys_error(d->inst.core,EPROTO);
			continue;
		}
		ib->queued=false;
		if(!d->failed&&!__atomic_load_n(&d->hold_dpb,__ATOMIC_ACQUIRE)&&!d->inst.core->hfi_ops->session_queue(&d->inst,&b))
			ib->queued=true;
	}
	if(pending&&!d->failed&&d->opened)r=settings_locked(d,&ev,&change,&min);
	if(r)d->failed=true;
	/* A drain ended: the input deferred meanwhile goes now. */
	undefer_locked(d);
	mutex_unlock(&d->lock);
	/* Media core calls take its session lock: never under ours. */
	if(change&&s)r=media_session_source_change(s,ev.width,ev.height,min);
	if(r&&s)media_session_fail(s,r);
	complete_done(d);
	media_session_put(s);
}

static int find_tag(vcodec_dec*d,uint32_t tag){
	if(!tag||tag>JOBS||!job_at(d,tag-1U)->job)return -1;
	return (int)(tag-1U);
}

static void finish_drain(vcodec_dec*d,int result){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	if(d->drain&&!d->drain_done){
		d->drain_done=true;
		d->drain_result=result;
		if(!result&&!gen1(d))d->drained=true;
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
}

/* One translated firmware message, from the HFI worker: never waits for the control lock. */
static void enc_on_event(vcodec_dec*d,const vcodec_event*ev);

static void on_event(vcodec_inst*inst,const vcodec_event*ev){
	vcodec_dec*d=dec_of(inst);
	uintn_t f;
	int i;
	if(inst->direction==VCODEC_ENCODE){
		enc_on_event(d,ev);
		return;
	}
	switch(ev->kind){
		case VCODEC_EV_BUFFER:{
			uint32_t flags=0;
			int result=0;
			if(ev->buf!=VCODEC_BUF_BITSTREAM&&ev->buf!=VCODEC_BUF_RAW&&ev->buf!=VCODEC_BUF_RAW_SECONDARY){
				/* An internal buffer: the gen1 DPB comes back; the work requeues it, under lock. */
				if(ev->buf==VCODEC_BUF_DPB&&!(ev->flags&VCODEC_EVF_RELEASED)){
					if(ev->index>=VCODEC_MAX_IBUFS){
						vcodec_hfi_session_fault(inst->core,EPROTO);
						break;
					}
					f=spinlock_lock_irqsave(&d->jobs_lock);
					d->dpb_back|=BIT(ev->index);
					d->dpb_back_iova[ev->index]=ev->iova;
					spinlock_unlock_irqrestore(&d->jobs_lock,f);
					queue_work(system_wq,&d->work);
				}
				break;
			}
			bool frame=ev->buf!=VCODEC_BUF_BITSTREAM,eos=frame&&ev->flags&VCODEC_EVF_EOS;
			/* Not to be shown: the frame goes straight back to the firmware (design §9.3). */
			bool again=frame&&ev->flags&VCODEC_EVF_NOSHOW&&!eos;
			uint16_t slot=frame?JOB_SLOT:AUX_MEDIA_SLOT_NONE;
			vcodec_hfi_buf b={0};
			media_job*job=NULL;
			/* Gen1's drain marker carries no buffer of a job. */
			if(ev->index==UINT32_MAX&&!frame)break;
			if(frame){
				if(ev->flags&VCODEC_EVF_KEY)flags|=AUX_CQE_KEYFRAME;
				if(ev->flags&VCODEC_EVF_CORRUPT)flags|=AUX_CQE_ERROR_CONCEALED;
				if(ev->data_size)flags|=AUX_CQE_FRAME;
				else result=-ECANCELED;
				if(eos){
					flags|=AUX_CQE_EOS;
					result=0;
				}
			}
			f=spinlock_lock_irqsave(&d->jobs_lock);
			i=find_tag(d,ev->index);
			/* Review M5: the buffer must be the one queued under that tag, its data inside it. */
			if(i>=0){
				dec_job*j=job_at(d,(unsigned)i);
				if(!j->held||j->kind!=ev->buf||(uint32_t)j->map.iova!=(uint32_t)ev->iova||
				   (uint64_t)ev->data_offset+ev->data_size>j->map.size)i=-2;
				else if(again){
					/* Held -> held: the firmware takes it again. */
					job=j->job;
					b=job_buf_locked(d,(unsigned)i,0,0);
				}else finish_locked(d,(unsigned)i,result,flags,ev->timestamp,slot,ev->data_size);
			}
			spinlock_unlock_irqrestore(&d->jobs_lock,f);
			if(i<0){
				vcodec_hfi_session_fault(inst->core,EPROTO);
				break;
			}
			if(again){
				if(!inst->core->hfi_ops->session_queue(inst,&b))break;
				/* Not taken again: it ends here, unless a halt ended it meanwhile. */
				f=spinlock_lock_irqsave(&d->jobs_lock);
				if(job_at(d,(unsigned)i)->job==job&&job_at(d,(unsigned)i)->held)
					finish_locked(d,(unsigned)i,result,flags,ev->timestamp,slot,ev->data_size);
				spinlock_unlock_irqrestore(&d->jobs_lock,f);
			}
			if(eos)finish_drain(d,0);
			queue_work(system_wq,&d->work);
			break;
		}
		case VCODEC_EV_DRAIN_DONE:
			finish_drain(d,0);
			queue_work(system_wq,&d->work);
			break;
		case VCODEC_EV_SETTINGS:
			/* The DPB the firmware returns from here on waits for the new settings. */
			if(gen1(d))__atomic_store_n(&d->hold_dpb,true,__ATOMIC_RELEASE);
			f=spinlock_lock_irqsave(&d->jobs_lock);
			d->settings=*ev;
			d->settings_pending=true;
			spinlock_unlock_irqrestore(&d->jobs_lock,f);
			queue_work(system_wq,&d->work);
			break;
		case VCODEC_EV_ERROR:
			/* The firmware gave up on this session; its buffers come back before the close answers. */
			f=spinlock_lock_irqsave(&d->jobs_lock);
			d->hw_failed=true;
			if(!d->fail_error)d->fail_error=ev->error?:EIO;
			spinlock_unlock_irqrestore(&d->jobs_lock,f);
			/* Review M1: a DRAIN in flight ends now, once. */
			finish_drain(d,-ECANCELED);
			queue_work(system_wq,&d->work);
			break;
		default:
			break;
	}
}

static void hfi_msg(vcodec_inst*inst,const void*msg,size_t size){
	if(inst->core->hfi_ops->session_events)inst->core->hfi_ops->session_events(inst,msg,size,on_event);
}

static uint32_t next_session_id(vcodec_core*core){
	uint32_t id;
	do id=__atomic_add_fetch(&core->next_session,1,__ATOMIC_RELAXED);while(!id);
	return id;
}

static bool in_range(int64_t v,const media_range*r){
	return v>=r->min&&v<=r->max&&(!r->step||!((v-r->min)%r->step));
}

/* Review M6: what Configure accepts is what the session's capability row offers. */
static int parse_config(vcodec_dec*d,ipcbus_view config,const media_caps*row){
	int64_t w=d->width?:DEFAULT_WIDTH,h=d->height?:DEFAULT_HEIGHT;
	ipcbus_view v;
	const char*fourcc;
	if((v=ipcbus_view_get(config,"width")).at&&!ipcbus_view_int(v,&w))return EINVAL;
	if((v=ipcbus_view_get(config,"height")).at&&!ipcbus_view_int(v,&h))return EINVAL;
	if(!in_range(w,&row->width)||!in_range(h,&row->height))return EINVAL;
	fourcc=ipcbus_view_string(ipcbus_view_get(config,"raw_fourcc"),NULL);
	if(!fourcc||!strcmp(fourcc,"NV12"))d->color=VCODEC_COLOR_NV12;
	else if(!strcmp(fourcc,"P010"))d->color=VCODEC_COLOR_P010;
	else return ENOTSUP;
	if(!d->reconfig){
		d->width=(uint32_t)w;
		d->height=(uint32_t)h;
	}
	return 0;
}

/* The capability row the session is held to, as published; false when there is none. */
static bool codec_row(vcodec_core*core,const char*codec,const char*direction,media_caps*out){
	media_caps rows[16];
	size_t n=vcodec_caps_export_core(core,rows,ARRAY_SIZE(rows));
	for(size_t i=0;i<n;i++)if(!strcmp(rows[i].codec,codec)&&!strcmp(rows[i].direction,direction)){
		*out=rows[i];
		return true;
	}
	return false;
}

/*
 * A session which could not be started is never taken as configured again. The firmware's session goes back with
 * its buffers unless it holds one of them, which only Close or a halt can end.
 */
static void abandon_session(vcodec_dec*d){
	vcodec_inst*inst=&d->inst;
	d->failed=true;
	for(unsigned i=0;i<inst->nibuf;i++)if(inst->ibuf[i].queued)return;
	if(inst->core->hfi_ops->session_close(inst))return;
	vcodec_hfi_detach(inst->core,inst);
	vcodec_buffers_free_internal(inst);
	d->opened=false;
}

static int open_session(vcodec_dec*d){
	vcodec_inst*inst=&d->inst;
	int r;
	inst->session_id=next_session_id(inst->core);
	inst->hfi_msg=hfi_msg;
	vcodec_hfi_attach(inst->core,inst);
	if((r=inst->core->hfi_ops->session_open(inst))){
		vcodec_hfi_detach(inst->core,inst);
		return r;
	}
	d->opened=true;
	update_geom(d);
	if((r=gen1(d)?start_gen1(d,false):start_input_gen2(d))){
		abandon_session(d);
		return r;
	}
	d->input_started=true;
	if(gen1(d))d->output_started=true;
	return 0;
}

/*
 * Encode sessions (design §1): Configure opens the HFI session, sets the
 * stream up and starts both ports; ENCODE gives a raw frame (and, when it
 * names one, a bitstream slot it completes with), GIVE_BITSTREAM an empty
 * bitstream slot, SET_PARAMS and an ENCODE's parameter block change the
 * bitrate or ask for a key frame. Raw frames are mapped read-only for the
 * VPU, bitstream slots writable; both as large as the firmware needs.
 */

static const struct{const char*codec,*name;uint32_t gen2,gen1;}enc_profiles[]={
	{"h264","baseline",0,0x1},{"h264","constrained-baseline",1,0x20},
	{"h264","main",2,0x2},{"h264","high",4,0x4},{"hevc","main",0,0x1},
};
/*
 * In V4L2 order: gen2 takes the index, gen1 one bit per level (HFI 4xx
 * stops at 5.2 for H.264). "5" and "5.0" are the same level.
 */
static const char*const h264_levels[]={
	"1","1b","1.1","1.2","1.3","2","2.1","2.2","3","3.1","3.2","4","4.1","4.2","5","5.1","5.2","6","6.1","6.2",NULL,
};
static const char*const hevc_levels[]={"1","2","2.1","3","3.1","4","4.1","5","5.1","5.2","6","6.1","6.2",NULL};
#define GEN1_H264_LEVELS 17U

bool vcodec_enc_profile_supported(const char*codec,const char*profile){
	for(size_t i=0;i<ARRAY_SIZE(enc_profiles);i++)
		if(!strcmp(enc_profiles[i].codec,codec)&&!strcmp(enc_profiles[i].name,profile))return true;
	return false;
}

/* A level's place in the table, -1 when it is none. */
static int level_index(const char*const*levels,const char*level){
	size_t n=strlen(level);
	for(int i=0;levels[i];i++){
		size_t m=strlen(levels[i]);
		if(!strcmp(levels[i],level)||(n==m+2&&!strncmp(level,levels[i],m)&&!strcmp(level+m,".0")))return i;
	}
	return -1;
}

/* Profile and level: offered by the capability row, and no higher than its level (review M6). */
static int enc_profile_level(vcodec_dec*d,const char*profile,const char*level,const media_caps*row){
	const char*const*levels=d->inst.enc.codec==VCODEC_CODEC_HEVC?hevc_levels:h264_levels;
	const vcodec_soc*soc=d->inst.core->soc;
	bool g1=gen1(d),offered=false;
	int max=-1,at;
	size_t i;
	/* Linux iris defaults: high 5.0 for H.264, main 5 for HEVC. */
	if(!profile)profile=d->inst.enc.codec==VCODEC_CODEC_HEVC?"main":"high";
	if(!level)level="5";
	for(const char*const*p=row->profiles;p&&*p;p++)if(!strcmp(*p,profile))offered=true;
	for(i=0;i<ARRAY_SIZE(enc_profiles);i++)
		if(!strcmp(enc_profiles[i].codec,d->inst.codec)&&!strcmp(enc_profiles[i].name,profile))break;
	if(!offered||i==ARRAY_SIZE(enc_profiles))return ENOTSUP;
	d->profile=g1?enc_profiles[i].gen1:enc_profiles[i].gen2;
	for(i=0;levels[i];i++)max=(int)i;
	if(g1&&levels==h264_levels)max=GEN1_H264_LEVELS-1;
	for(i=0;i<soc->ncaps;i++)
		if(soc->caps[i].direction==VCODEC_ENCODE&&!strcmp(soc->caps[i].codec,d->inst.codec)&&soc->caps[i].max_level&&
		   (at=level_index(levels,soc->caps[i].max_level))>=0&&at<max)max=at;
	if((at=level_index(levels,level))<0||at>max)return ENOTSUP;
	d->level=g1?1U<<at:(uint32_t)at;
	return 0;
}

static int view_u32(ipcbus_view m,const char*key,uint32_t min,uint32_t max,uint32_t*out){
	ipcbus_view v=ipcbus_view_get(m,key);
	int64_t x;
	if(!v.at)return 0;
	if(!ipcbus_view_int(v,&x)||x<(int64_t)min||x>(int64_t)max)return EINVAL;
	*out=(uint32_t)x;
	return 0;
}

/*
 * rc {qp {i,p,b,min,max}}: the I, P and B QPs (constant with "cqp", the
 * first ones otherwise) and the range rate control keeps every frame in;
 * defaults as Linux venus sets them (26, 28, 30; 1 to 51).
 */
static int enc_parse_qp(vcodec_dec*d,ipcbus_view m){
	static const char*const keys[]={"i","p","b"};
	int r;
	d->qp[0]=26;
	d->qp[1]=28;
	d->qp[2]=30;
	d->qp_min=VCODEC_QP_MIN;
	d->qp_max=VCODEC_QP_MAX;
	d->qp_set=d->qp_range_set=false;
	if(!m.at)return 0;
	for(unsigned i=0;i<ARRAY_SIZE(keys);i++){
		if(ipcbus_view_get(m,keys[i]).at)d->qp_set=true;
		if((r=view_u32(m,keys[i],VCODEC_QP_MIN,VCODEC_QP_MAX,&d->qp[i])))return r;
	}
	d->qp_range_set=ipcbus_view_get(m,"min").at||ipcbus_view_get(m,"max").at;
	if((r=view_u32(m,"min",VCODEC_QP_MIN,VCODEC_QP_MAX,&d->qp_min))||
	   (r=view_u32(m,"max",VCODEC_QP_MIN,VCODEC_QP_MAX,&d->qp_max)))return r;
	return d->qp_min>d->qp_max?EINVAL:0;
}

/* A frame rate both Config and the parameter block take: num / den, 1 to 480 frames a second. */
static bool fps_ok(uint32_t num,uint32_t den){
	return den&&num>=den&&num<=480ULL*den;
}

/* Config (media design §6.9.7): framerate {num,den}, gop {length}, rc {mode,bitrate,qp}, ltr {count}, profile, level. */
static int enc_parse_config(vcodec_dec*d,ipcbus_view config,const media_caps*row){
	static const char*const modes[]={[VCODEC_RC_VBR]="vbr",[VCODEC_RC_CBR]="cbr",[VCODEC_RC_CQ]="cq",[VCODEC_RC_OFF]="cqp"};
	uint32_t num=30,den=1;
	ipcbus_view m;
	const char*mode;
	int r;
	if((r=parse_config(d,config,row)))return r;
	if(d->color!=VCODEC_COLOR_NV12)return ENOTSUP;	/* neither generation encodes from P010 */
	d->bitrate=20000000;
	d->rc=VCODEC_RC_VBR;
	enc_parse_qp(d,(ipcbus_view){0});
	if((m=ipcbus_view_get(config,"framerate")).at){
		if((r=view_u32(m,"num",1,UINT32_MAX,&num))||(r=view_u32(m,"den",1,UINT32_MAX,&den)))return r;
	}
	if(!fps_ok(num,den))return EINVAL;
	d->fps_q16=(uint32_t)(((uint64_t)num<<16)/den);
	d->gop=2U*(num/den)-1U;
	if((m=ipcbus_view_get(config,"gop")).at&&(r=view_u32(m,"length",1,UINT16_MAX,&d->gop)))return r;
	if((m=ipcbus_view_get(config,"rc")).at){
		if((r=view_u32(m,"bitrate",1,UINT32_MAX,&d->bitrate)))return r;
		if((mode=ipcbus_view_string(ipcbus_view_get(m,"mode"),NULL))){
			uint32_t i;
			for(i=0;i<ARRAY_SIZE(modes)&&strcmp(modes[i],mode);i++);
			if(i==ARRAY_SIZE(modes))return ENOTSUP;
			d->rc=i;
		}
		if((r=enc_parse_qp(d,ipcbus_view_get(m,"qp"))))return r;
	}
	/* ltr {count}: references marked by hand, at most what the generation keeps (Linux iris, venus). */
	d->ltr_count=0;
	if((m=ipcbus_view_get(config,"ltr")).at&&(r=view_u32(m,"count",0,UINT16_MAX,&d->ltr_count)))return r;
	if(d->ltr_count>(gen1(d)?VCODEC_LTR_MAX_GEN1:VCODEC_LTR_MAX_GEN2))return ENOTSUP;
	/* Iris keeps them only under CBR or without rate control (iris_set_ltr_count_gen2, fixed in e7d68d33b975). */
	if(d->ltr_count&&!gen1(d)&&d->rc!=VCODEC_RC_CBR&&d->rc!=VCODEC_RC_OFF)return ENOTSUP;
	d->inst.enc=(vcodec_enc_geom){
		.codec=vcodec_codec_of(d->inst.codec),.width=d->width,.height=d->height,
		.num_vpp=d->inst.core->soc->num_vpp,.rc=d->rc,.ltr_count=d->ltr_count,
		.vpu33=d->inst.core->soc->quirks&VCODEC_Q_VPU33_BUFFERS,
	};
	return enc_profile_level(d,ipcbus_view_string(ipcbus_view_get(config,"profile"),NULL),
		ipcbus_view_string(ipcbus_view_get(config,"level"),NULL),row);
}

/* What a raw frame and a bitstream slot must hold: the host's size, or more when the firmware asks. */
static void enc_sizes(vcodec_dec*d){
	vcodec_inst*inst=&d->inst;
	/* The frame as its stride and scanlines lay it out, as the decoder's frames (frame_size). */
	d->raw_need=vcodec_frame_layout_of(inst->core->soc->hfi,d->color,d->width,d->height).size;
	d->bs_need=gen1(d)?vcodec_gen1_bitstream_size(d->width,d->height):vcodec_gen2_enc_bitstream_size(&inst->enc);
	for(unsigned i=0;i<inst->nreq;i++){
		if(inst->req[i].kind==VCODEC_BUF_RAW)d->raw_need=MAX(d->raw_need,inst->req[i].size);
		if(inst->req[i].kind==VCODEC_BUF_BITSTREAM)d->bs_need=MAX(d->bs_need,inst->req[i].size);
	}
}

/*
 * QPs: the range when Config named one, gen1 always (venus sets it with
 * its defaults); the frame QPs when Config named them or there is no rate
 * control to pick them (Linux iris_set_frame_qp). Iris takes the frame
 * QPs on the raw port, the range on the bitstream port.
 */
static int enc_set_qp(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	uint32_t range[2]={d->qp_min,d->qp_max};
	int r;
	if((d->qp_range_set||gen1(d))&&
	   (r=ops->session_set_prop(&d->inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_QP_RANGE,range,2)))return r;
	if(d->qp_set||d->rc==VCODEC_RC_OFF)return ops->session_set_prop(&d->inst,VCODEC_PORT_RAW,VCODEC_PROP_FRAME_QP,d->qp,3);
	return 0;
}

/* The stream: the same properties on both generations, each in its own words. */
static int enc_set_stream(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	uint32_t res=d->width<<16|d->height,color=d->color,pl[2]={d->profile,d->level};
	int r;
	if((r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_COLOR_FORMAT,&color,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_RAW_RESOLUTION,&res,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RESOLUTION,&res,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_FRAME_RATE,&d->fps_q16,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_PROFILE_LEVEL,pl,2))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RATE_CONTROL,&d->rc,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_GOP,&d->gop,1)))return r;
	if(d->rc!=VCODEC_RC_CQ&&d->rc!=VCODEC_RC_OFF&&
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_BITRATE,&d->bitrate,1)))return r;
	/* Venus sets the LTR mode always, its count 0 by default; iris only a count to keep. */
	if((gen1(d)||d->ltr_count)&&
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_LTR_COUNT,&d->ltr_count,1)))return r;
	return enc_set_qp(d);
}

/* Gen2 (Linux iris_venc streamon input then output): layout, pipes, buffers, START on both ports. */
static int enc_start_gen2(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	vcodec_frame_layout l=vcodec_frame_layout_of(VCODEC_HFI_GEN2,d->color,d->width,d->height);
	/* The byte stride of both planes and their scanlines, the chroma half as tall (review M4). */
	uint32_t stride[2]={l.stride<<16|l.scanlines,l.stride<<16|(l.scanlines/2U)};
	uint32_t align=inst->enc.codec==VCODEC_CODEC_HEVC?32U:16U,stage=2,pipes=inst->core->soc->num_vpp?:1U;
	uint32_t crop[2]={0,((uint32_t)round_up(d->width,align)-d->width)<<16|((uint32_t)round_up(d->height,align)-d->height)};
	uint32_t header=VCODEC_HEADER_WITH_KEYFRAME;
	int r;
	if((r=enc_set_stream(d))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_STRIDE_SCANLINE,stride,2))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_CROP,crop,2))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_NONE,VCODEC_PROP_STAGE,&stage,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_NONE,VCODEC_PROP_PIPE,&pipes,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_HEADER_MODE,&header,1)))return r;
	if(!inst->nibuf&&(r=vcodec_buffers_alloc_internal(inst)))return r;
	if((r=queue_internal(d,(vcodec_buf_kind)-1)))return r;
	if((r=ops->session_start(inst,VCODEC_PORT_RAW)))return r;
	return ops->session_start(inst,VCODEC_PORT_BITSTREAM);
}

/*
 * Gen1: the video core with less encode load on it, core 1 when even
 * (Linux venus decide_core and min_loaded_core, non-legacy binding; the
 * load is macroblocks per second). Its share is given back at free.
 */
static uint32_t enc_pick_core(vcodec_dec*d){
	vcodec_core*core=d->inst.core;
	uint64_t fps=d->fps_q16>>16?:1U;
	d->core_mbps=(uint64_t)(round_up(d->width,16U)/16U)*(round_up(d->height,16U)/16U)*fps;
	mutex_lock_uninterruptible(&core->inst_lock);
	d->core_id=core->core_load[0]<=core->core_load[1]?VCODEC_CORE_1:VCODEC_CORE_2;
	core->core_load[d->core_id-1U]+=d->core_mbps;
	mutex_unlock(&core->inst_lock);
	return d->core_id;
}

static void enc_release_core(vcodec_dec*d){
	vcodec_core*core=d->inst.core;
	if(!d->core_id)return;
	mutex_lock_uninterruptible(&core->inst_lock);
	core->core_load[d->core_id-1U]-=MIN(core->core_load[d->core_id-1U],d->core_mbps);
	mutex_unlock(&core->inst_lock);
	d->core_id=0;
}

/*
 * Gen1 (venus venc_set_properties for HFI 4xx): work mode 2, the video
 * core, H.264 VUI timing, the IDR period, parameter sets with each sync
 * frame, and the stream; then the firmware's buffer list and the start.
 * Venus sets an IDR period of 0 (only the first intra frame IDR); 1 here,
 * so every key frame a CQE flags decodes on its own, as gen2's do.
 */
static int enc_start_gen1(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	uint32_t mode=2,core_id=enc_pick_core(d),idr=1,vui=1,header=VCODEC_HEADER_WITH_KEYFRAME;
	int r;
	if((r=ops->session_set_prop(inst,VCODEC_PORT_NONE,VCODEC_PROP_STAGE,&mode,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_NONE,VCODEC_PROP_CORE_USAGE,&core_id,1))||
	   (inst->enc.codec==VCODEC_CODEC_H264&&
	    (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_VUI_TIMING,&vui,1)))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_IDR_PERIOD,&idr,1))||
	   (r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_HEADER_MODE,&header,1)))return r;
	if((r=enc_set_stream(d))||
	   (r=ops->session_requirements(inst,inst->req,ARRAY_SIZE(inst->req),&inst->nreq))||
	   (r=vcodec_buffers_alloc_internal(inst))||(r=queue_internal(d,(vcodec_buf_kind)-1)))return r;
	return ops->session_start(inst,VCODEC_PORT_BITSTREAM);
}

/*
 * The parameter block of SET_PARAMS or an ENCODE: one exact
 * AUX_MEDIA_PARAM_ENC_FRAME block (media design §6.9.6), checked as
 * params.h says, EINVAL before ENOTSUP, nothing sent. A key frame may also
 * be asked for with AUX_SQE_KEYFRAME.
 */
static int enc_params_check(vcodec_dec*d,media_job*job,aux_media_enc_frame*p,bool*key){
	static const aux_media_enc_roi none;
	size_t size;
	const uint8_t*block=media_job_param(job,&size);
	aux_media_param hdr;
	uint32_t f;
	*key=media_job_sqe(job)->flags&AUX_SQE_KEYFRAME;
	memset(p,0,sizeof(*p));
	if(!block||!size)return 0;
	if(size!=sizeof(hdr)+sizeof(*p))return EINVAL;
	memcpy(&hdr,block,sizeof(hdr));
	memcpy(p,block+sizeof(hdr),sizeof(*p));
	f=p->flags;
	if(hdr.type!=AUX_MEDIA_PARAM_ENC_FRAME||hdr.size!=sizeof(*p)||hdr.version!=AUX_MEDIA_PARAM_VERSION||hdr.flags||
	   f&~AUX_MEDIA_ENC_FLAGS||p->reserved[0]||p->reserved[1])return EINVAL;
	/* A field whose flag is clear is zero. */
	if((!(f&AUX_MEDIA_ENC_BITRATE)&&p->bitrate)||(!(f&AUX_MEDIA_ENC_FRAMERATE)&&(p->framerate_num||p->framerate_den))||
	   (!(f&AUX_MEDIA_ENC_QP_DELTA)&&p->qp_delta)||(!(f&AUX_MEDIA_ENC_QP_RANGE)&&(p->qp_min||p->qp_max))||
	   (!(f&AUX_MEDIA_ENC_LTR_MARK)&&p->ltr_mark)||(!(f&AUX_MEDIA_ENC_LTR_USE)&&p->ltr_use)||
	   (!(f&AUX_MEDIA_ENC_ROI)&&p->roi_count)||p->roi_count>AUX_MEDIA_ENC_ROI_MAX)return EINVAL;
	/* Regions inside the frame and not empty; past the count, nothing. */
	for(unsigned i=0;i<AUX_MEDIA_ENC_ROI_MAX;i++){
		const aux_media_enc_roi*q=&p->roi[i];
		if(i>=p->roi_count){
			if(memcmp(q,&none,sizeof(*q)))return EINVAL;
			continue;
		}
		if(q->reserved||!q->width||!q->height||(uint32_t)q->x+q->width>d->width||(uint32_t)q->y+q->height>d->height||
		   q->qp_offset<-(int)VCODEC_QP_MAX||q->qp_offset>(int)VCODEC_QP_MAX)return EINVAL;
	}
	/* Values in their ranges; 0 never means "keep". */
	if((f&AUX_MEDIA_ENC_BITRATE&&!p->bitrate)||(f&AUX_MEDIA_ENC_FRAMERATE&&!fps_ok(p->framerate_num,p->framerate_den))||
	   (f&AUX_MEDIA_ENC_QP_RANGE&&(p->qp_min<VCODEC_QP_MIN||p->qp_min>p->qp_max||p->qp_max>VCODEC_QP_MAX))||
	   (f&AUX_MEDIA_ENC_LTR_USE&&!p->ltr_use))return EINVAL;
	for(unsigned i=0;f&AUX_MEDIA_ENC_QP_DELTA&&i<3;i++){
		int64_t qp=(int64_t)d->qp[i]+p->qp_delta;
		if(qp<VCODEC_QP_MIN||qp>VCODEC_QP_MAX)return EINVAL;
	}
	if(d->ltr_count&&((f&AUX_MEDIA_ENC_LTR_MARK&&p->ltr_mark>=d->ltr_count)||
	   (f&AUX_MEDIA_ENC_LTR_USE&&p->ltr_use>=1U<<d->ltr_count)))return EINVAL;
	/*
	 * What the firmware or the session cannot do: a bitrate without a target
	 * to move, QPs rate control picks, or HFI 4xx's which are set before the
	 * start only; a QP range after the start; regions of interest, which
	 * both generations take only in per-frame metadata buffers; long-term
	 * references Config did not ask for (caps.c says which).
	 */
	if((f&AUX_MEDIA_ENC_BITRATE&&(d->rc==VCODEC_RC_CQ||d->rc==VCODEC_RC_OFF))||
	   (f&AUX_MEDIA_ENC_QP_DELTA&&(gen1(d)||d->rc!=VCODEC_RC_OFF))||f&(AUX_MEDIA_ENC_QP_RANGE|AUX_MEDIA_ENC_ROI)||
	   (f&(AUX_MEDIA_ENC_LTR_MARK|AUX_MEDIA_ENC_LTR_USE)&&!d->ltr_count))return ENOTSUP;
	if(f&AUX_MEDIA_ENC_KEYFRAME)*key=true;
	return 0;
}

/*
 * A checked block to the firmware, before the frame it comes with: frame
 * rate (Q16, the port it was set on), bitrate, frame QPs on the raw port,
 * long-term references on the raw port (Linux iris), then the key frame.
 */
static int enc_params_apply(vcodec_dec*d,const aux_media_enc_frame*p,bool key){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	vcodec_inst*inst=&d->inst;
	int r;
	if(p->flags&AUX_MEDIA_ENC_FRAMERATE){
		uint32_t q16=(uint32_t)(((uint64_t)p->framerate_num<<16)/p->framerate_den);
		if((r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_FRAME_RATE,&q16,1)))return r;
		d->fps_q16=q16;
	}
	if(p->flags&AUX_MEDIA_ENC_BITRATE){
		if((r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_BITRATE,&p->bitrate,1)))return r;
		d->bitrate=p->bitrate;
	}
	if(p->flags&AUX_MEDIA_ENC_QP_DELTA){
		uint32_t qp[3];
		for(unsigned i=0;i<3;i++)qp[i]=(uint32_t)((int64_t)d->qp[i]+p->qp_delta);
		if((r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_FRAME_QP,qp,3)))return r;
	}
	if(p->flags&AUX_MEDIA_ENC_LTR_USE&&(r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_LTR_USE,&p->ltr_use,1)))
		return r;
	if(p->flags&AUX_MEDIA_ENC_LTR_MARK&&(r=ops->session_set_prop(inst,VCODEC_PORT_RAW,VCODEC_PROP_LTR_MARK,&p->ltr_mark,1)))
		return r;
	if(key&&(r=ops->session_set_prop(inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_REQUEST_KEYFRAME,NULL,0)))return r;
	return 0;
}

static int enc_params_locked(vcodec_dec*d,media_job*job){
	aux_media_enc_frame p;
	bool key;
	int r=enc_params_check(d,job,&p,&key);
	return r?r:enc_params_apply(d,&p,key);
}

/*
 * Give an ENCODE's owned entries to the firmware, under lock: the RESUME a
 * finished drain needs, its parameters, the bitstream half (the frame may
 * come back encoded at once), then the raw frame. On an error both are
 * still the caller's, unless *bs_given: the bitstream half is the
 * firmware's then, and the caller ends the raw half.
 */
static int enc_send(vcodec_dec*d,media_job*job,unsigned raw,bool have_bs,unsigned bs,bool*bs_given){
	aux_media_enc_frame p;
	bool key;
	uintn_t f;
	int r;
	*bs_given=false;
	if((r=enc_params_check(d,job,&p,&key))||(r=resume_drained_locked(d))||(r=enc_params_apply(d,&p,key)))return r;
	if(have_bs){
		if((r=queue_job(d,bs,0,0)))return r;
		*bs_given=true;
	}
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_submit_hook)vcodec_test_submit_hook(&d->inst);
#endif
	if((r=queue_job(d,raw,d->raw_need,media_job_sqe(job)->pts)))return r;
	f=spinlock_lock_irqsave(&d->jobs_lock);
	d->enc_frames++;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return 0;
}

/*
 * ENCODE: the raw frame read-only, the optional bitstream slot paired with
 * it. Both entries are the submit's until queue_job() gives them; once the
 * bitstream half is given, a raw half that cannot follow is ended by the
 * submit (owned -> done) and the pair completes when both are done. While
 * a gen2 drain runs the pair is checked and deferred, both halves parked.
 */
static int submit_encode(vcodec_dec*d,media_job*job){
	const aux_media_sqe*sqe=media_job_sqe(job);
	bool paired=sqe->nr_slots>1&&sqe->slots[1]!=AUX_MEDIA_SLOT_NONE,have_bs=false,bs_given=false,deferred=false,key;
	aux_media_enc_frame p;
	unsigned raw,bs=0;
	uintn_t f;
	int r;
	if(sqe->nr_slots<1)return EINVAL;
	if((r=take_tag(d,job,VCODEC_BUF_RAW,sqe->slots[0],&raw)))return r;
	/* Review item 4: the VPU only reads a raw frame, and it must hold what the firmware needs. */
	r=map_tag(d,job,raw,sqe->slots[0],false,d->raw_need);
	if(!r&&paired&&!(r=take_tag(d,job,VCODEC_BUF_BITSTREAM,sqe->slots[1],&bs))){
		have_bs=true;
		r=map_tag(d,job,bs,sqe->slots[1],true,d->bs_need);
	}
	/* Refused now, not when it would have gone. */
	if(!r)r=enc_params_check(d,job,&p,&key);
	if(!r){
		/* Earlier deferred input first, unless the drain still runs. */
		undefer_locked(d);
		f=spinlock_lock_irqsave(&d->jobs_lock);
		/* One job, two tags: it completes once both are done (complete_done). */
		if(have_bs){
			job_at(d,raw)->pair=(uint8_t)(bs+1U);
			job_at(d,bs)->pair=(uint8_t)(raw+1U);
		}
		if(draining_locked(d)){
			if(d->halted)r=ESHUTDOWN;
			else{
				defer_locked(d,raw);
				if(have_bs)defer_locked(d,bs);
				deferred=true;
			}
		}
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		if(deferred)return 0;
		if(!r&&!(r=enc_send(d,job,raw,have_bs,bs,&bs_given)))return 0;
	}
	if(bs_given){
		/* The bitstream half is not ours any more: the job completes with r once it is done too. */
		finish(d,raw,-r,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
		return 0;
	}
	/* Not with the firmware: unmapped here, completed by the core with r. */
	if(have_bs)drop_tag(d,bs);
	drop_tag(d,raw);
	return r;
}

/* GIVE_BITSTREAM: an empty bitstream slot, writable by the VPU, for the next coded frame. */
static int submit_bitstream(vcodec_dec*d,media_job*job){
	const aux_media_sqe*sqe=media_job_sqe(job);
	unsigned index;
	int r;
	if(sqe->nr_slots<1)return EINVAL;
	if((r=take_tag(d,job,VCODEC_BUF_BITSTREAM,sqe->slots[0],&index)))return r;
	r=map_tag(d,job,index,sqe->slots[0],true,d->bs_need);
	if(!r)r=queue_job(d,index,0,0);
	if(r)drop_tag(d,index);
	return r;
}

/* After a flush (gen2 stopped both ports): the internal buffers back, both ports started again. */
static int enc_restart(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	int r;
	if(d->input_started||gen1(d))return 0;
	if((r=queue_internal(d,(vcodec_buf_kind)-1))||(r=ops->session_start(&d->inst,VCODEC_PORT_RAW))||
	   (r=ops->session_start(&d->inst,VCODEC_PORT_BITSTREAM)))return r;
	d->input_started=d->output_started=true;
	return 0;
}

/* The encoder drained: what was queued before the DRAIN is out (jobs_lock taken here). */
static void enc_drained(vcodec_dec*d){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	if(d->drain&&!d->drain_done)d->enc_idle_at=d->enc_drain_at;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	finish_drain(d,0);
}

/*
 * One firmware message for an encoder: a raw frame consumed, or a bitstream
 * filled. What an encoder never gets (a settings change, a gen1 reference
 * release) is a firmware fault, as a buffer that is not the one queued.
 */
static void enc_on_event(vcodec_dec*d,const vcodec_event*ev){
	vcodec_inst*inst=&d->inst;
	uintn_t f;
	int i;
	switch(ev->kind){
		case VCODEC_EV_BUFFER:{
			bool raw=ev->buf==VCODEC_BUF_RAW,eos=ev->flags&VCODEC_EVF_EOS;
			uint32_t flags=0;
			int result=0;
			/* Internal buffers come back only with their release. */
			if(!raw&&ev->buf!=VCODEC_BUF_BITSTREAM)break;
			/* Gen1's drain marker carries no buffer of a job. */
			if(ev->index==UINT32_MAX&&raw)break;
			if(!raw){
				if(ev->flags&VCODEC_EVF_KEY)flags|=AUX_CQE_KEYFRAME;
				if(ev->data_size)flags|=AUX_CQE_FRAME;
				else if(!eos)result=-ECANCELED;
				/* An overflow or a failed frame: what the slot holds is no stream. */
				if(ev->flags&VCODEC_EVF_CORRUPT)result=-EIO,flags&=~(uint32_t)AUX_CQE_FRAME;
				if(eos)flags|=AUX_CQE_EOS;
			}
			f=spinlock_lock_irqsave(&d->jobs_lock);
			i=find_tag(d,ev->index);
			if(i>=0){
				const dec_job*j=job_at(d,(unsigned)i);
				/* The buffer must be the one queued under that tag, its data inside it (review M5). */
				if(!j->held||j->kind!=ev->buf||(uint32_t)j->map.iova!=(uint32_t)ev->iova||
				   (uint64_t)ev->data_offset+ev->data_size>j->map.size)i=-2;
				/* Held -> done in one step (review M2): a raw frame consumed, a bitstream filled. */
				else if(raw)finish_locked(d,(unsigned)i,0,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
				else finish_locked(d,(unsigned)i,result,flags,ev->timestamp,JOB_SLOT,ev->data_size);
			}
			spinlock_unlock_irqrestore(&d->jobs_lock,f);
			if(i<0){
				vcodec_hfi_session_fault(inst->core,EPROTO);
				break;
			}
			if(!raw&&eos)enc_drained(d);
			queue_work(system_wq,&d->work);
			break;
		}
		case VCODEC_EV_DRAIN_DONE:
			enc_drained(d);
			queue_work(system_wq,&d->work);
			break;
		case VCODEC_EV_ERROR:
			f=spinlock_lock_irqsave(&d->jobs_lock);
			d->hw_failed=true;
			if(!d->fail_error)d->fail_error=ev->error?:EIO;
			spinlock_unlock_irqrestore(&d->jobs_lock,f);
			/* Review M1: a DRAIN in flight ends now, once. */
			finish_drain(d,-ECANCELED);
			queue_work(system_wq,&d->work);
			break;
		default:
			vcodec_hfi_session_fault(inst->core,EPROTO);
			break;
	}
}

/*
 * DRAIN for an encoder: nothing queued since the pipeline was last empty
 * (opened, flushed, drained) is drained already, and ends at once; the
 * firmware would answer it only with a bitstream slot it may never get.
 */
static int enc_drain(vcodec_dec*d,media_job*job){
	bool idle;
	uintn_t f;
	int r;
	mutex_lock_uninterruptible(&d->lock);
	/* Input deferred before this DRAIN is drained with it. */
	undefer_locked(d);
	f=spinlock_lock_irqsave(&d->jobs_lock);
	r=d->drain?EBUSY:d->failed||d->hw_failed||(d->opened&&!d->enc_ready)?EIO:0;
	idle=!d->opened||d->enc_frames==d->enc_idle_at;
	if(!r&&!idle){
		d->drain=job;
		d->enc_drain_at=d->enc_frames;
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(!r&&!idle&&(r=d->inst.core->hfi_ops->session_drain(&d->inst))){
		f=spinlock_lock_irqsave(&d->jobs_lock);
		d->drain=NULL;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
	}
	mutex_unlock(&d->lock);
	if(!r&&idle)media_job_complete(job,0,AUX_CQE_EOS,media_job_sqe(job)->pts,AUX_MEDIA_SLOT_NONE,0,0);
	return r;
}

static int enc_open(vcodec_dec*d){
	vcodec_inst*inst=&d->inst;
	int r;
	inst->session_id=next_session_id(inst->core);
	inst->hfi_msg=hfi_msg;
	vcodec_hfi_attach(inst->core,inst);
	if((r=inst->core->hfi_ops->session_open(inst))){
		vcodec_hfi_detach(inst->core,inst);
		return r;
	}
	d->opened=true;
	r=gen1(d)?enc_start_gen1(d):enc_start_gen2(d);
	if(!r)d->input_started=d->output_started=d->enc_ready=true;
	enc_sizes(d);
	return r;
}

/* After a flush the pipeline is empty: a DRAIN now ends at once. */
static void enc_flushed(vcodec_dec*d){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	d->enc_idle_at=d->enc_frames;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
}

/* The counts both sides keep in flight: four (Linux MIN_BUFFERS), or what the firmware asks. */
static uint32_t enc_count(vcodec_dec*d,vcodec_buf_kind kind){
	for(unsigned i=0;i<d->inst.nreq;i++)
		if(d->inst.req[i].kind==kind&&d->inst.req[i].count_min)return MAX(d->inst.req[i].count_min,4U);
	return 4;
}

/*
 * Configure for an encoder: the first call opens and starts it, later ones
 * keep the stream (Config is fixed at CreateSession). A session whose start
 * failed stays failed: its firmware session is closed at close.
 */
static int enc_configure_locked(vcodec_dec*d,ipcbus_view config,const media_caps*row,media_format*out){
	int r=0;
	if(!d->opened){
		if((r=enc_parse_config(d,config,row)))return r;
		if((r=vcodec_core_use(d->inst.core,&d->core_held)))return r;
		if(failed(d))return EIO;
		r=enc_open(d);
	}else if(failed(d)||!d->enc_ready){
		r=EIO;
	}
	if(!r){
		*out=(media_format){
			.width=d->width,.height=d->height,.coded_min_buffers=enc_count(d,VCODEC_BUF_BITSTREAM),
			.raw_min_buffers=enc_count(d,VCODEC_BUF_RAW),.coded_format=NULL,.raw_fourcc="NV12",
		};
	}
	return r;
}

static int enc_submit_locked(vcodec_dec*d,media_job*job){
	int r;
	switch(media_job_sqe(job)->opcode){
		case AUX_MEDIA_OP_ENCODE:
			if((r=enc_restart(d)))return r;
			return submit_encode(d,job);
		case AUX_MEDIA_OP_GIVE_BITSTREAM:
			if((r=enc_restart(d)))return r;
			return submit_bitstream(d,job);
		case AUX_MEDIA_OP_SET_PARAMS:
			/* Applied now; completed by the caller, out of the lock. */
			return (r=enc_params_locked(d,job))?r:-1;
		default:
			return ENOTSUP;
	}
}

static int dec_configure(struct media_session*s,ipcbus_view config,media_format*out){
	vcodec_core*core=media_device_priv(media_session_device(s));
	vcodec_dec*d=media_session_priv(s);
	const char*codec=media_session_codec(s);
	bool encode=!strcmp(media_session_direction(s),"encode");
	media_caps row;
	int r;
	if(!core)return ENODEV;
	if(!codec_row(core,codec,encode?"encode":"decode",&row))return ENOTSUP;
	if(!d){
		if(!(d=calloc(1,sizeof(*d))))return ENOMEM;
		d->session=s;
		d->inst.core=core;
		d->inst.session=s;
		d->inst.codec=codec;
		d->inst.direction=encode?VCODEC_ENCODE:VCODEC_DECODE;
		d->inst.geom.codec=vcodec_codec_of(codec);
		mutex_init(&d->lock,"vcodec-dec");
		spinlock_init(&d->jobs_lock);
		INIT_WORK(&d->work,dec_work);
		media_session_set_priv(s,d);
	}
	if((r=mutex_lock(&d->lock))!=0)return r;
	if(encode){
		r=enc_configure_locked(d,config,&row,out);
		goto out;
	}
	if((r=parse_config(d,config,&row)))goto out;
	/* The core is brought up, or woken, for the session (design D3, §11); a FAILED one waits out its backoff. */
	if((r=vcodec_core_use(core,&d->core_held)))goto out;
	if(failed(d)){
		r=EIO;
		goto out;
	}
	if(!d->opened){
		r=open_session(d);
	}else if(d->reconfig){
		/* After a source change: the new output, then RESUME (gen2) or CONTINUE (gen1). */
		update_geom(d);
		r=gen1(d)?start_gen1(d,true):start_output_gen2(d,d->output_started);
		if(!r){
			d->reconfig=false;
			d->output_started=true;
			unpark_locked(d);
		}
	}
	if(!r){
		*out=(media_format){
			.width=d->width,.height=d->height,.coded_min_buffers=1,.raw_min_buffers=output_min(d),
			.coded_format=NULL,.raw_fourcc=d->color==VCODEC_COLOR_P010?"P010":"NV12",
		};
	}
out:
	mutex_unlock(&d->lock);
	return r;
}

static int submit_decode(vcodec_dec*d,media_job*job){
	const aux_media_sqe*sqe=media_job_sqe(job);
	unsigned index;
	int r;
	if(sqe->nr_slots<1)return EINVAL;
	if((r=take_tag(d,job,VCODEC_BUF_BITSTREAM,sqe->slots[0],&index)))return r;
	r=map_tag(d,job,index,sqe->slots[0],false,MAX((uint64_t)bitstream_size(d),sqe->bytes));
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(!r&&vcodec_test_submit_hook)vcodec_test_submit_hook(&d->inst);
#endif
	if(!r&&!sqe->bytes)r=EINVAL;
	if(!r){
		/* While a gen2 drain runs it waits, after what waits already. */
		bool deferred=false;
		uintn_t f;
		undefer_locked(d);
		f=spinlock_lock_irqsave(&d->jobs_lock);
		if(draining_locked(d)){
			if(d->halted)r=ESHUTDOWN;
			else{
				defer_locked(d,index);
				deferred=true;
			}
		}
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		if(deferred)return 0;
		if(!r)r=resume_drained_locked(d);
	}
	if(!r&&!d->input_started&&!gen1(d)){
		r=start_input_gen2(d);
		if(!r)d->input_started=true;
	}
	if(!r)r=queue_job(d,index,sqe->bytes,sqe->pts);
	/* Not with the firmware: unmapped, and completed by the core with r. */
	if(r)drop_tag(d,index);
	return r;
}

static int submit_frame(vcodec_dec*d,media_job*job){
	const aux_media_sqe*sqe=media_job_sqe(job);
	unsigned index;
	int r;
	if(sqe->nr_slots<1)return EINVAL;
	if((r=take_tag(d,job,gen1(d)?VCODEC_BUF_RAW_SECONDARY:VCODEC_BUF_RAW,sqe->slots[0],&index)))return r;
	r=map_tag(d,job,index,sqe->slots[0],true,frame_size(d));
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(!r&&vcodec_test_submit_hook)vcodec_test_submit_hook(&d->inst);
#endif
	if(!r)r=queue_frame_locked(d,index);
	if(r)drop_tag(d,index);
	return r;
}

/*
 * A gen2 drain ended (or was cancelled): the input deferred meanwhile goes
 * to the firmware in the order it came, under lock, before any later
 * input. Parked -> owned for all of it at once, then each is sent; one
 * that cannot go is ended by its owner here (owned -> done), completed
 * with the error. A failed session leaves them parked: flush, close or the
 * halt end them.
 */
static void undefer_locked(vcodec_dec*d){
	unsigned order[JOBS],n=0;
	uintn_t f;
	if(gen1(d)||!d->opened||failed(d))return;
	f=spinlock_lock_irqsave(&d->jobs_lock);
	if(!draining_locked(d)){
		for(unsigned i=0;i<JOBS;i++){
			dec_job*j=job_at(d,i);
			unsigned k=n++;
			if(!j->job||!j->parked||!j->deferred||j->done){
				n--;
				continue;
			}
			/* In the order they came. */
			for(;k&&job_at(d,order[k-1U])->seq>j->seq;k--)order[k]=order[k-1U];
			order[k]=i;
		}
		for(unsigned k=0;k<n;k++){
			dec_job*j=job_at(d,order[k]);
			j->parked=j->deferred=false;
		}
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	for(unsigned k=0;k<n;k++){
		unsigned i=order[k];
		bool bs_given=false,have_bs;
		media_job*job;
		dec_job j;
		int r;
		f=spinlock_lock_irqsave(&d->jobs_lock);
		j=*job_at(d,i);
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		if(!j.job||j.done)continue;
		job=j.job;
		if(d->inst.direction!=VCODEC_ENCODE){
			r=resume_drained_locked(d);
			if(!r&&!d->input_started){
				r=start_input_gen2(d);
				if(!r)d->input_started=true;
			}
			if(!r)r=queue_job(d,i,media_job_sqe(job)->bytes,media_job_sqe(job)->pts);
			if(r)finish(d,i,-r,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
			continue;
		}
		/* An ENCODE goes with its raw half; its bitstream half with it. */
		if(j.kind!=VCODEC_BUF_RAW)continue;
		have_bs=j.pair!=0;
		if(!(r=enc_send(d,job,i,have_bs,have_bs?j.pair-1U:0U,&bs_given)))continue;
		finish(d,i,-r,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
		if(have_bs&&!bs_given)finish(d,j.pair-1U,-r,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
	}
}

static int dec_submit(struct media_session*s,media_job*job){
	vcodec_dec*d=media_session_priv(s);
	int r;
	if(!d)return EINVAL;
	if((r=mutex_lock(&d->lock))!=0)return r;
	if(failed(d))r=EIO;
	else if(d->inst.direction==VCODEC_ENCODE)r=enc_submit_locked(d,job);
	else switch(media_job_sqe(job)->opcode){
		case AUX_MEDIA_OP_DECODE:r=submit_decode(d,job);break;
		case AUX_MEDIA_OP_GIVE_FRAME:r=submit_frame(d,job);break;
		case AUX_MEDIA_OP_SET_PARAMS:
			/* A decoder takes no per-job parameters: completed below, out of the lock. */
			r=-1;
			break;
		default:r=ENOTSUP;break;
	}
	mutex_unlock(&d->lock);
	if(r<0){
		media_job_complete(job,0,0,media_job_sqe(job)->pts,AUX_MEDIA_SLOT_NONE,0,0);
		r=0;
	}
	return r;
}

static int dec_drain(struct media_session*s,media_job*job){
	vcodec_dec*d=media_session_priv(s);
	bool idle=true;
	uintn_t f;
	int r;
	if(!d)return EINVAL;
	if(d->inst.direction==VCODEC_ENCODE)return enc_drain(d,job);
	mutex_lock_uninterruptible(&d->lock);
	undefer_locked(d);
	f=spinlock_lock_irqsave(&d->jobs_lock);
	r=d->drain?EBUSY:d->failed||d->hw_failed?EIO:0;
	/* The firmware may hold pictures back with no bitstream left: only an idle input is drained already. */
	idle=!d->opened||!d->input_started;
	if(!r&&!idle)d->drain=job;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	if(!r&&idle){
		/* Nothing in the pipeline: drained already. */
		mutex_unlock(&d->lock);
		media_job_complete(job,0,AUX_CQE_EOS,media_job_sqe(job)->pts,AUX_MEDIA_SLOT_NONE,0,0);
		return 0;
	}
	if(!r&&(r=d->inst.core->hfi_ops->session_drain(&d->inst))){
		f=spinlock_lock_irqsave(&d->jobs_lock);
		d->drain=NULL;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
	}
	mutex_unlock(&d->lock);
	return r;
}

/* Complete what the firmware gave back after a stop or flush; parked frames were never given. */
static void cancel_parked(vcodec_dec*d){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	for(unsigned i=0;i<JOBS;i++){
		dec_job*j=job_at(d,i);
		if(j->job&&j->parked)finish_locked(d,i,-ECANCELED,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
	}
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	queue_work(system_wq,&d->work);
}

/* The firmware may still touch an internal buffer: queued, never released or halted. */
static bool ibuf_held(vcodec_dec*d){
	for(unsigned i=0;i<d->inst.nibuf;i++)if(d->inst.ibuf[i].queued)return true;
	return false;
}

static bool any_held(vcodec_dec*d){
	bool held=false;
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	for(unsigned i=0;i<JOBS;i++)if(job_at(d,i)->job&&job_at(d,i)->held)held=true;
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	return held;
}

/* Stop both ports: the firmware returns every buffer before it answers. */
static int stop_ports(vcodec_dec*d){
	const vcodec_hfi_ops*ops=d->inst.core->hfi_ops;
	int r=0,e;
	if(gen1(d)){
		__atomic_store_n(&d->hold_dpb,true,__ATOMIC_RELEASE);
		if(d->input_started)r=ops->session_flush(&d->inst);
		return r;
	}
	if(d->input_started&&(e=ops->session_stop(&d->inst,VCODEC_PORT_BITSTREAM)))r=e;
	if(d->output_started&&(e=ops->session_stop(&d->inst,VCODEC_PORT_RAW))&&!r)r=e;
	d->input_started=d->output_started=false;
	/* Review M3: only stops that answered gave the internal buffers back; else they wait for the halt. */
	if(!r)for(unsigned i=0;i<d->inst.nibuf;i++)d->inst.ibuf[i].queued=false;
	/* Stopped ports start again with START: nothing paused by a drain is left to resume. */
	if(!r){
		uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
		d->drained=false;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
	}
	return r;
}

static void dec_flush(struct media_session*s){
	vcodec_dec*d=media_session_priv(s);
	int r;
	if(!d)return;
	mutex_lock_uninterruptible(&d->lock);
	cancel_parked(d);
	r=d->opened&&!failed(d)?stop_ports(d):0;
	if(!r&&d->opened&&gen1(d)&&!failed(d)){
		/* Decoding goes on: the DPB back to the firmware. */
		__atomic_store_n(&d->hold_dpb,false,__ATOMIC_RELEASE);
		r=queue_internal(d,VCODEC_BUF_DPB);
	}
	if(r||any_held(d)){
		/* The firmware kept buffers past its answer: only a halted VPU gives them back. */
		d->failed=true;
		/* ESHUTDOWN: a system error has the session already, the VPU may be up again without it. */
		if(r!=ESHUTDOWN)vcodec_hfi_sys_error(d->inst.core,r==ETIMEDOUT?ETIMEDOUT:EPROTO);
	}
	finish_drain(d,-ECANCELED);
	if(d->inst.direction==VCODEC_ENCODE)enc_flushed(d);
	mutex_unlock(&d->lock);
	complete_done(d);
}

static void dec_free(vcodec_dec*d){
	enc_release_core(d);
	vcodec_buffers_free_internal(&d->inst);
	free(d);
}

/* Closed, the VPU halted since: no entry has an owner nor the firmware, every one ends; then it is freed. */
static void end_closed(vcodec_dec*d){
	uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
	for(unsigned i=0;i<JOBS;i++)finish_locked(d,i,-ESHUTDOWN,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
	spinlock_unlock_irqrestore(&d->jobs_lock,f);
	cancel_work_sync(&d->work);
	complete_done(d);
	dec_free(d);
}

static void dec_close(struct media_session*s){
	vcodec_dec*d=media_session_priv(s);
	vcodec_core*core;
	const vcodec_hfi_ops*ops;
	unsigned halts;
	bool held;
	int r=0;
	if(!d)return;
	core=d->inst.core;
	ops=core->hfi_ops;
	cancel_work_sync(&d->work);
	mutex_lock_uninterruptible(&d->lock);
	/* The flush's DPB comes back to close, not to the work. */
	d->closing=true;
	/* The session is the caller's to free once this returns: no work started from here on touches it. */
	{
		uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
		d->session=NULL;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
	}
	/* Nothing is given to the firmware from here on: a halt running now or later leaves it nothing of ours. */
	mutex_lock_uninterruptible(&core->inst_lock);
	halts=core->halts;
	mutex_unlock(&core->inst_lock);
	cancel_parked(d);
	if(failed(d))d->failed=true;
	if(d->opened&&!d->failed){
		r=stop_ports(d);
		if(!r&&gen1(d))r=ops->session_stop(&d->inst,VCODEC_PORT_BITSTREAM);
		if(!r)r=ops->session_close(&d->inst);
	}
	if(d->opened)vcodec_hfi_detach(core,&d->inst);
	/*
	 * The hold goes once the session is a zombie or freed, never before:
	 * a collapse in between would power off under buffers the firmware may
	 * still have, with no zombie yet to stop it (review F M2). Taken here,
	 * as a halt may free a published zombie at once.
	 */
	held=d->core_held;
	d->core_held=false;
	finish_drain(d,-ECANCELED);
	media_session_set_priv(s,NULL);
	if(!r&&d->opened&&!d->failed)for(unsigned i=0;i<d->inst.nibuf;i++)d->inst.ibuf[i].queued=false;
	{
		/* Halted already: nothing internal is the firmware's. */
		uintn_t f=spinlock_lock_irqsave(&d->jobs_lock);
		bool halted=d->halted;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		for(unsigned i=0;halted&&i<d->inst.nibuf;i++)d->inst.ibuf[i].queued=false;
	}
	if(d->opened&&(any_held(d)||ibuf_held(d))){
		/* Owner death or a stuck firmware: the VPU may still touch these until it is halted. */
		if(r&&r!=ESHUTDOWN)vcodec_hfi_sys_error(core,r==ETIMEDOUT?ETIMEDOUT:EPROTO);
		d->zombie=true;
		mutex_unlock(&d->lock);
		/* What came back is done; the rest waits for the halt. */
		complete_done(d);
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
		if(vcodec_test_close_hook)vcodec_test_close_hook(&d->inst);
#endif
		mutex_lock_uninterruptible(&core->inst_lock);
		if(!(halts&1U)&&core->halts==halts){
			d->next_zombie=core->zombies;
			core->zombies=d;
			mutex_unlock(&core->inst_lock);
			vcodec_core_release(core,&held);
			return;
		}
		mutex_unlock(&core->inst_lock);
		/* A halt ran or was running since: it may have found it in neither list, nothing waits for another. */
		end_closed(d);
		vcodec_core_release(core,&held);
		return;
	}
	mutex_unlock(&d->lock);
	cancel_work_sync(&d->work);
	complete_done(d);
	dec_free(d);
	vcodec_core_release(core,&held);
}

/* After the VPU is halted (vcodec_core_stop, recovery): nothing it held is reachable any more. */
void vcodec_inst_vpu_halted(vcodec_core*core){
	vcodec_dec*z;
	mutex_lock_uninterruptible(&core->inst_lock);
	z=core->zombies;
	core->zombies=NULL;
	/* Odd with the zombies taken, until the walk is done: a close that missed both lists sees it (review r3/r4 M1). */
	core->halts++;
	mutex_unlock(&core->inst_lock);
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_halt_hook)vcodec_test_halt_hook(core);
#endif
	while(z){
		vcodec_dec*next=z->next_zombie;
		end_closed(z);
		z=next;
	}
	/* Live sessions failed with the system error; their buffers come back now too. */
	mutex_lock_uninterruptible(&core->hfi.session_lock);
	for(vcodec_inst*inst=core->hfi.sessions;inst;inst=inst->hfi_next){
		vcodec_dec*d=dec_of(inst);
		uintn_t f;
		if(inst->hfi_msg!=hfi_msg)continue;
		/* What the firmware held ends, and what waited for it; an owned entry is its owner's (review M2). */
		f=spinlock_lock_irqsave(&d->jobs_lock);
		d->halted=true;
		for(unsigned i=0;i<JOBS;i++){
			dec_job*j=job_at(d,i);
			if(j->job&&(j->held||j->parked))finish_locked(d,i,-ESHUTDOWN,0,JOB_PTS,AUX_MEDIA_SLOT_NONE,0);
		}
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		finish_drain(d,-ECANCELED);
		/* The internal buffers' ownership is the work's to clear, under the control lock. */
		queue_work(system_wq,&d->work);
	}
	mutex_unlock(&core->hfi.session_lock);
	mutex_lock_uninterruptible(&core->inst_lock);
	core->halts++;
	mutex_unlock(&core->inst_lock);
}

/* A system error: every session fails now; what the firmware holds waits for the halt. */
void vcodec_inst_sys_error(vcodec_core*core,int error){
	(void)error;
	mutex_lock_uninterruptible(&core->hfi.session_lock);
	for(vcodec_inst*inst=core->hfi.sessions;inst;inst=inst->hfi_next){
		vcodec_dec*d=dec_of(inst);
		uintn_t f;
		if(inst->hfi_msg!=hfi_msg)continue;
		f=spinlock_lock_irqsave(&d->jobs_lock);
		d->hw_failed=true;
		if(!d->fail_error)d->fail_error=ESHUTDOWN;
		spinlock_unlock_irqrestore(&d->jobs_lock,f);
		/* Review M1: a DRAIN in flight ends now, once; buffer jobs wait for the halt. */
		finish_drain(d,-ECANCELED);
		/* media_session_fail takes the media session lock, which configure holds into attach. */
		queue_work(system_wq,&d->work);
	}
	mutex_unlock(&core->hfi.session_lock);
}

#define CAPS_MAX 16U

int vcodec_media_up(vcodec_core*core){
	media_device_desc desc;
	int r;
	if(!core||!core->soc)return EINVAL;
	/* Registered already: the start publishes its State (core.c publish_up). */
	if(core->media)return 0;
	if(!core->caps&&!(core->caps=calloc(CAPS_MAX,sizeof(media_caps))))return ENOMEM;
	if(!core->info&&!(core->info=calloc(1,sizeof(media_device_info))))return ENOMEM;
	/* Rows the firmware rules out are not published (design §10). */
	core->ncaps=vcodec_caps_export_core(core,core->caps,CAPS_MAX);
	*core->info=(media_device_info){
		.driver="qcom-vcodec",.bus_info=core->dev?core->dev->id:"",.model=core->soc->name,.firmware=core->fw_version,
	};
	if(!core->media_name[0]){
		/* Never reused in a boot: a name stays until its device is unregistered. */
		static unsigned count[2];
		bool venus=core->soc->hfi==VCODEC_HFI_GEN1;
		unsigned n=__atomic_fetch_add(&count[venus],1,__ATOMIC_RELAXED);
		snprintf(core->media_name,sizeof(core->media_name),"%s%u",venus?"venus":"iris",n);
	}
	desc=(media_device_desc){
		.name=core->media_name,.info=core->info,.caps=core->caps,.ncaps=core->ncaps,
		.ops=&vcodec_media_ops,.priv=core,.max_sessions=core->soc->max_sessions,
	};
	if((r=media_device_register(&desc,&core->media)))core->media=NULL;
	return r;
}

void vcodec_media_down(vcodec_core*core){
	if(!core)return;
	if(core->media)media_device_unregister(core->media);
	core->media=NULL;
	free(core->caps);
	free(core->info);
	core->caps=NULL;
	core->info=NULL;
	core->ncaps=0;
}

const media_device_ops vcodec_media_ops={
	.configure=dec_configure,
	.submit=dec_submit,
	.flush=dec_flush,
	.close=dec_close,
	.drain=dec_drain,
};
