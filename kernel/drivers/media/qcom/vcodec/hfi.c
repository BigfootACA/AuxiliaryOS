// SPDX-License-Identifier: GPL-2.0-only
/*
 * HFI transport (design §5): commands go to the command queue and ring the
 * doorbell; one worker drains the message and debug queues and hands each
 * message to the packet layer. Only the interrupt and submitters queue the
 * worker, so an idle core costs nothing.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include"vcodec-internal.h"

/* Messages taken per worker run before it yields to other work. */
#define HFI_BATCH 64U
#define HFI_DBG_WINDOW_MS 1000U
#define HFI_DBG_LINES 20U

#define hfi_debug(core,fmt,...) do{\
	if((core)->dev)dev_debug((core)->dev,fmt,##__VA_ARGS__);\
	else log_debug(fmt,##__VA_ARGS__);\
}while(0)

static vcodec_core*core_of_work(work_struct*work){
	return container_of(work,vcodec_core,hfi.work);
}

static bool hfi_failed(vcodec_hfi*hfi){
	return __atomic_load_n(&hfi->error,__ATOMIC_ACQUIRE)!=0;
}

uint32_t vcodec_hfi_next_id(vcodec_core*core){
	return __atomic_add_fetch(&core->hfi.next_id,1,__ATOMIC_RELAXED);
}

/* Take every waiter that matches off the list; the caller completes them unlocked. */
static vcodec_hfi_wait*take_waiters(vcodec_hfi*hfi,bool all,uint32_t session_id){
	vcodec_hfi_wait*taken=NULL,**at;
	spinlock_lock(&hfi->lock);
	for(at=&hfi->waiters;*at;){
		vcodec_hfi_wait*w=*at;
		if(!all&&w->session_id!=session_id){
			at=&w->next;
			continue;
		}
		*at=w->next;
		w->next=taken;
		taken=w;
	}
	spinlock_unlock(&hfi->lock);
	return taken;
}

static void finish_waiters(vcodec_hfi_wait*w,int error){
	while(w){
		vcodec_hfi_wait*next=w->next;
		w->result=error;
		w->len=0;
		complete(&w->done);
		w=next;
	}
}

void vcodec_hfi_sys_error(vcodec_core*core,int error){
	vcodec_hfi*hfi;
	int none=0;
	if(!core||!error)return;
	hfi=&core->hfi;
	/* The first error wins; the queues are not trusted again until a reset (design §8). */
	if(!__atomic_compare_exchange_n(&hfi->error,&none,error,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
	/* The sessions of now end with this firmware: none of them is sent for after its reset. */
	__atomic_store_n(&hfi->dead_session,__atomic_load_n(&core->next_session,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
	/* The core is FAILED before a waiter wakes, so a start in progress sees it. */
	vcodec_core_sys_error(core,error);
	finish_waiters(take_waiters(hfi,true,0),ESHUTDOWN);
}

void vcodec_hfi_fail_session(vcodec_core*core,uint32_t session_id,int error){
	if(!core||!session_id)return;
	finish_waiters(take_waiters(&core->hfi,false,session_id),error);
}

void vcodec_hfi_wait_init(vcodec_hfi_wait*w,uint32_t session_id,uint32_t type,uint32_t port,uint32_t packet_id){
	if(!w)return;
	memset(w,0,sizeof(*w));
	w->session_id=session_id;
	w->type=type;
	w->port=port;
	w->packet_id=packet_id;
	completion_init(&w->done,"vcodec-hfi-wait");
}

bool vcodec_hfi_complete(vcodec_core*core,const vcodec_hfi_resp*resp){
	vcodec_hfi*hfi;
	vcodec_hfi_wait*w,**at;
	if(!core||!resp)return false;
	hfi=&core->hfi;
	spinlock_lock(&hfi->lock);
	for(at=&hfi->waiters;(w=*at);at=&w->next){
		if(w->session_id!=resp->session_id||w->type!=resp->type)continue;
		if(w->port!=VCODEC_PORT_ANY&&w->port!=resp->port)continue;
		/* A late answer to a command that timed out carries an older id. */
		if(resp->packet_id&&w->packet_id&&resp->packet_id!=w->packet_id)continue;
		/* Buffers come back with the same packet all the time: the release is the one which says so. */
		if(w->released!=resp->released)continue;
		*at=w->next;
		break;
	}
	spinlock_unlock(&hfi->lock);
	if(!w)return false;
	w->result=resp->result;
	/* The firmware answered: not a cancellation by a system error (review G2-1). */
	w->answered=true;
	w->len=0;
	if(w->reply&&resp->pkt){
		w->len=MIN(resp->size,w->cap);
		memcpy(w->reply,resp->pkt,w->len);
	}
	complete(&w->done);
	return true;
}

/* Whether the VPU takes commands and doorbells now; a sender's answer holds only under send_lock. */
static int send_gate(vcodec_hfi*hfi){
	if(!__atomic_load_n(&hfi->running,__ATOMIC_ACQUIRE))return ENODEV;
	if(hfi_failed(hfi))return ESHUTDOWN;
	/* A suspending or collapsed VPU gets no doorbell (design §11). */
	return __atomic_load_n(&hfi->suspending,__ATOMIC_ACQUIRE)||__atomic_load_n(&hfi->collapsed,__ATOMIC_ACQUIRE)?EAGAIN:0;
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Selftests: runs in a send past the unlocked checks, before it takes send_lock. */
void(*vcodec_test_send_hook)(vcodec_core*core);
#endif

int vcodec_hfi_session_send(vcodec_core*core,uint32_t session_id,const void*pkt,size_t bytes){
	vcodec_hfi*hfi;
	bool doorbell=false;
	int r;
	if(!core||!pkt||!core->vpu||!core->vpu->raise_doorbell)return EINVAL;
	hfi=&core->hfi;
	if((r=send_gate(hfi)))return r;
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_send_hook)vcodec_test_send_hook(core);
#endif
	mutex_lock_uninterruptible(&hfi->send_lock);
	/* A session of an earlier firmware is not sent for; a teardown or a collapse may have come in since. */
	if(session_id&&(int32_t)(session_id-__atomic_load_n(&hfi->dead_session,__ATOMIC_ACQUIRE))<=0)r=ESHUTDOWN;
	else if(!(r=send_gate(hfi)))
		r=vcodec_queue_write(&core->queues[VCODEC_QUEUE_CMD],hfi->layout,pkt,bytes,&doorbell);
	/* The queue write ends with a barrier, so the index is visible before the doorbell. */
	if(!r&&doorbell){
		vcodec_queue_trace('d');
		core->vpu->raise_doorbell(core);
	}
	mutex_unlock(&hfi->send_lock);
	if(r==EPROTO)vcodec_hfi_sys_error(core,EPROTO);
	return r;
}

int vcodec_hfi_send(vcodec_core*core,const void*pkt,size_t bytes){
	return vcodec_hfi_session_send(core,0,pkt,bytes);
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Selftests: runs as a call gives up waiting, before it takes its waiter back. */
void(*vcodec_test_timeout_hook)(vcodec_core*core,vcodec_hfi_wait*w);
/* Selftests: runs once a call's waiter is on the list, before the send. */
void(*vcodec_test_wait_hook)(vcodec_core*core);
#endif

/* An answer, even a refusal, ends a run of timeouts; a waiter a system error cancelled is none (review G2-1). */
static void answered(vcodec_hfi*hfi,const vcodec_hfi_wait*w){
	if(!w->answered)return;
	__atomic_store_n(&hfi->timeouts_in_row,0,__ATOMIC_RELAXED);
	__atomic_store_n(&hfi->timed_out,0,__ATOMIC_RELAXED);
}

int vcodec_hfi_call(vcodec_core*core,vcodec_hfi_wait*w,const void*pkt,size_t bytes){
	vcodec_hfi*hfi;
	vcodec_hfi_wait**at;
	bool waiting=false;
	int r;
	if(!core||!w)return EINVAL;
	hfi=&core->hfi;
	spinlock_lock(&hfi->lock);
	/* Checked under the lock a teardown takes the waiters with: none goes on after that. */
	r=hfi_failed(hfi)?ESHUTDOWN:__atomic_load_n(&hfi->running,__ATOMIC_ACQUIRE)?0:ENODEV;
	if(!r){
		w->next=hfi->waiters;
		hfi->waiters=w;
	}
	spinlock_unlock(&hfi->lock);
	if(r)return r;
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_wait_hook)vcodec_test_wait_hook(core);
#endif
	r=vcodec_hfi_session_send(core,w->session_id,pkt,bytes);
	if(!r)r=wait_for_completion_timeout(&w->done,hfi->timeout_ms?hfi->timeout_ms:VCODEC_HFI_TIMEOUT_MS);
	if(!r){
		answered(hfi,w);
		return w->result;
	}
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(r==ETIMEDOUT&&vcodec_test_timeout_hook)vcodec_test_timeout_hook(core,w);
#endif
	spinlock_lock(&hfi->lock);
	for(at=&hfi->waiters;*at;at=&(*at)->next)if(*at==w){
		*at=w->next;
		waiting=true;
		break;
	}
	spinlock_unlock(&hfi->lock);
	if(!waiting){
		/* Answered while giving up: the worker holds it until it completes. */
		wait_for_completion(&w->done);
		answered(hfi,w);
		return w->result;
	}
	if(r==ETIMEDOUT){
		__atomic_add_fetch(&hfi->stats.timeouts,1,__ATOMIC_RELAXED);
		/* The system error line names it (core.c error_cause). */
		__atomic_store_n(&hfi->timed_out,w->type,__ATOMIC_RELAXED);
		/*
		 * Design §7.2: three commands in a row unanswered, the firmware is
		 * gone: a system error (§8). Not the collapse command: a collapse
		 * that fails is its own system error (review G2-2).
		 */
		if(!__atomic_load_n(&hfi->streak_off,__ATOMIC_ACQUIRE)&&
		   __atomic_add_fetch(&hfi->timeouts_in_row,1,__ATOMIC_ACQ_REL)>=VCODEC_HFI_TIMEOUTS_MAX){
			__atomic_store_n(&hfi->timeouts_in_row,0,__ATOMIC_RELAXED);
			vcodec_hfi_sys_error(core,ETIMEDOUT);
		}
	}
	return r;
}

void vcodec_hfi_attach(vcodec_core*core,vcodec_inst*inst){
	if(!core||!inst)return;
	mutex_lock_uninterruptible(&core->hfi.session_lock);
	inst->hfi_next=core->hfi.sessions;
	core->hfi.sessions=inst;
	mutex_unlock(&core->hfi.session_lock);
}

void vcodec_hfi_detach(vcodec_core*core,vcodec_inst*inst){
	vcodec_inst**at;
	if(!core||!inst)return;
	/* The worker delivers under this lock: after it, no message reaches inst. */
	mutex_lock_uninterruptible(&core->hfi.session_lock);
	for(at=&core->hfi.sessions;*at;at=&(*at)->hfi_next)if(*at==inst){
		*at=inst->hfi_next;
		break;
	}
	inst->hfi_next=NULL;
	mutex_unlock(&core->hfi.session_lock);
	vcodec_hfi_fail_session(core,inst->session_id,ESHUTDOWN);
}

void vcodec_hfi_session_fault(vcodec_core*core,int error){
	int none=0;
	if(core&&error)(void)__atomic_compare_exchange_n(&core->hfi.session_fault,&none,error,false,__ATOMIC_ACQ_REL,
		__ATOMIC_ACQUIRE);
}

bool vcodec_hfi_session_msg(vcodec_core*core,uint32_t session_id,const void*msg,size_t size){
	vcodec_inst*inst;
	bool found=false;
	if(!core)return false;
	mutex_lock_uninterruptible(&core->hfi.session_lock);
	for(inst=core->hfi.sessions;inst;inst=inst->hfi_next)if(inst->session_id==session_id){
		if(inst->hfi_msg)inst->hfi_msg(inst,msg,size);
		found=true;
		break;
	}
	mutex_unlock(&core->hfi.session_lock);
	{
		int fault=__atomic_exchange_n(&core->hfi.session_fault,0,__ATOMIC_ACQ_REL);
		if(fault)vcodec_hfi_sys_error(core,fault);
	}
	if(!found){
		__atomic_add_fetch(&core->hfi.stats.orphans,1,__ATOMIC_RELAXED);
		hfi_debug(core,"message for unknown session %#x dropped",session_id);
	}
	return found;
}

void vcodec_hfi_store_version(vcodec_core*core,const void*text,size_t bytes){
	const char*s=text;
	size_t len;
	if(!core||!text)return;
	len=MIN(bytes,sizeof(core->fw_version)-1);
	/* NULs separate fields in some versions; they and control bytes become spaces. */
	for(size_t i=0;i<len;i++)core->fw_version[i]=s[i]>=0x20&&s[i]<0x7f?s[i]:' ';
	while(len&&core->fw_version[len-1]==' ')len--;
	core->fw_version[len]=0;
}

const char*vcodec_hfi_clean_text(char*text){
	size_t len;
	if(!text)return NULL;
	len=strlen(text);
	while(len&&(text[len-1]=='\n'||text[len-1]=='\r'||text[len-1]==' '))len--;
	text[len]=0;
	for(size_t i=0;i<len;i++)if((unsigned char)text[i]<0x20||text[i]==0x7f)text[i]=' ';
	return len?text:NULL;
}

/* Firmware debug lines: DEBUG level only, and at most HFI_DBG_LINES a second. */
static void debug_line(vcodec_core*core,const char*text){
	vcodec_hfi*hfi=&core->hfi;
	uint64_t now=timer_read_milliseconds();
	if(now-hfi->dbg_window>=HFI_DBG_WINDOW_MS){
		if(hfi->dbg_held)hfi_debug(core,"firmware: %u lines suppressed",hfi->dbg_held);
		hfi->dbg_window=now;
		hfi->dbg_lines=0;
		hfi->dbg_held=0;
	}
	if(hfi->dbg_lines>=HFI_DBG_LINES){
		hfi->dbg_held++;
		__atomic_add_fetch(&hfi->stats.dbg_suppressed,1,__ATOMIC_RELAXED);
		return;
	}
	hfi->dbg_lines++;
	__atomic_add_fetch(&hfi->stats.dbg_logged,1,__ATOMIC_RELAXED);
	hfi_debug(core,"firmware: %s",text);
}

/*
 * Gen1: a firmware that found the message queue full set tx_req and waits for
 * the doorbell once the host has read (Linux venus_iface_msgq_read).
 */
static void reader_doorbell(vcodec_core*core){
	vcodec_hfi*hfi=&core->hfi;
	if(!hfi->layout->doorbell_on_rx_req||!vcodec_queue_tx_req(&core->queues[VCODEC_QUEUE_MSG]))return;
	mutex_lock_uninterruptible(&hfi->send_lock);
	if(!send_gate(hfi))core->vpu->raise_doorbell(core);
	mutex_unlock(&hfi->send_lock);
}

/* Drain up to HFI_BATCH packets of one queue; true when some are left. */
static bool drain(vcodec_core*core,unsigned queue){
	vcodec_hfi*hfi=&core->hfi;
	for(unsigned n=0;n<HFI_BATCH;n++){
		size_t bytes;
		int r;
		if(queue==VCODEC_QUEUE_MSG&&hfi_failed(hfi))return false;
		r=vcodec_queue_read(&core->queues[queue],hfi->buf,VCODEC_PKT_MAX,&bytes);
		if(r==ENOENT)return false;
		if(r){
			/* A message queue that cannot be read is a system error; a debug one is only dropped. */
			if(queue==VCODEC_QUEUE_MSG)vcodec_hfi_sys_error(core,EPROTO);
			else hfi_debug(core,"debug queue unreadable: %d",r);
			return false;
		}
		if(queue==VCODEC_QUEUE_DBG){
			const char*text=core->hfi_ops->debug_text?core->hfi_ops->debug_text(hfi->buf,bytes):NULL;
			if(text)debug_line(core,text);
			continue;
		}
		__atomic_add_fetch(&hfi->stats.msgs,1,__ATOMIC_RELAXED);
		reader_doorbell(core);
		if((r=core->hfi_ops->parse_msg(core,hfi->buf,bytes))){
			vcodec_hfi_sys_error(core,r);
			return false;
		}
	}
	return true;
}

static void hfi_work(work_struct*work){
	vcodec_core*core=core_of_work(work);
	vcodec_hfi*hfi=&core->hfi;
	uint32_t irq=__atomic_exchange_n(&hfi->irq,0,__ATOMIC_ACQ_REL);
	bool more;
	__atomic_add_fetch(&hfi->stats.runs,1,__ATOMIC_RELAXED);
	if(irq&VCODEC_IRQ_WATCHDOG){
		__atomic_store_n(&core->fail_step,"watchdog",__ATOMIC_RELEASE);
		vcodec_hfi_sys_error(core,ETIMEDOUT);
	}
	more=drain(core,VCODEC_QUEUE_MSG);
	/* The debug queue is read after a system error too: it holds the last words. */
	more|=drain(core,VCODEC_QUEUE_DBG);
	if(more)queue_work(hfi->wq,&hfi->work);
}

void vcodec_hfi_irq(vcodec_core*core){
	uint32_t status;
	/* Read once: deinit clears it only after the interrupt handler is gone (core.c irq_quiesce). */
	if(!core||!__atomic_load_n(&core->hfi.running,__ATOMIC_ACQUIRE))return;
	status=core->vpu&&core->vpu->irq_status?core->vpu->irq_status(core):VCODEC_IRQ_MSG;
	if(!status)return;
	__atomic_or_fetch(&core->hfi.irq,status,__ATOMIC_ACQ_REL);
	__atomic_add_fetch(&core->hfi.stats.irqs,1,__ATOMIC_RELAXED);
	queue_work(core->hfi.wq,&core->hfi.work);
}

void vcodec_hfi_kick(vcodec_core*core){
	if(!core||!core->hfi.running)return;
	queue_work(core->hfi.wq,&core->hfi.work);
}

void vcodec_hfi_flush(vcodec_core*core){
	if(!core||!core->hfi.running)return;
	flush_work(&core->hfi.work);
}

int vcodec_hfi_init(vcodec_core*core){
	vcodec_hfi*hfi;
	size_t need;
	int r;
	if(!core||!core->soc||!core->hfi_ops||!core->hfi_ops->parse_msg||!core->queue_mem)return EINVAL;
	hfi=&core->hfi;
	if(hfi->running)return EBUSY;
	if(!hfi->layout)hfi->layout=core->soc->hfi==VCODEC_HFI_GEN1?&vcodec_queue_layout_gen1:&vcodec_queue_layout_gen2;
	need=vcodec_queue_mem_size(hfi->layout);
	if(core->queue_size<need)return ENOMEM;
	if((r=vcodec_queue_init(hfi->layout,core->queue_mem,core->queue_size,core->queue_iova,core->queues)))return r;
	/* The locks are vcodec_core_init()'s: a late sender or close may hold one across a reset. */
	/* Ended, never dropped: its caller waits for it. */
	finish_waiters(take_waiters(hfi,true,0),ESHUTDOWN);
	hfi->error=0;
	hfi->suspending=false;
	hfi->collapsed=false;
	hfi->timeouts_in_row=0;
	hfi->timed_out=0;
	hfi->irq=0;
	if(!hfi->timeout_ms)hfi->timeout_ms=VCODEC_HFI_TIMEOUT_MS;
	INIT_WORK(&hfi->work,hfi_work);
	if(!(hfi->wq=alloc_ordered_workqueue("qcom-vcodec-hfi",WQ_HIGHPRI)))return ENOMEM;
	/* Published after the workqueue it guards. */
	__atomic_store_n(&hfi->running,true,__ATOMIC_RELEASE);
	return 0;
}

void vcodec_hfi_deinit(vcodec_core*core){
	vcodec_hfi*hfi;
	if(!core||!core->hfi.running)return;
	hfi=&core->hfi;
	/* The core quiesced the interrupt first; a kick or a flush now sees it stopped. */
	/* A send in flight ends before the queues go, and a later one sees it stopped. */
	mutex_lock_uninterruptible(&hfi->send_lock);
	__atomic_store_n(&hfi->running,false,__ATOMIC_RELEASE);
	/* The sessions of now end with this firmware, system error or not. */
	__atomic_store_n(&hfi->dead_session,__atomic_load_n(&core->next_session,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
	mutex_unlock(&hfi->send_lock);
	cancel_work_sync(&hfi->work);
	destroy_workqueue(hfi->wq);
	hfi->wq=NULL;
	finish_waiters(take_waiters(hfi,true,0),ESHUTDOWN);
}
