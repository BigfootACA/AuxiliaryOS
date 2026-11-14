/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah-backend-test"
#include"../../virt/gunyah/gunyah-private.h"
#include<kernel/core/of.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/page.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/virt/vm.h>
#include<aux/virt-guest.h>
#include<platform.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

enum fault{
	FAULT_NONE,FAULT_ASSIGN,FAULT_ASSIGN_N,FAULT_ASSIGN_ROLLBACK,FAULT_SHARE,FAULT_SHARE_PROTOCOL,FAULT_HANDLE,FAULT_START,FAULT_STOP,
	FAULT_RESET,FAULT_RECLAIM,FAULT_RESTORE,FAULT_RESOURCE,FAULT_RUN,FAULT_WIDTH,FAULT_DEALLOC,FAULT_IRQ_CLEANUP,FAULT_START_LOST,
	FAULT_INIT,FAULT_INIT_RESET,FAULT_IRQ_BUSY,FAULT_CONTEXT,FAULT_RECLAIM_BUSY,
	FAULT_INIT_ASYNC,FAULT_INIT_ASYNC_EARLY,FAULT_READY_LOST,FAULT_CONTEXT_STATE,FAULT_START_STATE,
	FAULT_RESET_FAILED,
	FAULT_PAGED_RESOURCES,
	FAULT_RELEASE_NOTE,FAULT_RELEASE_RESET_LOST,FAULT_START_EXIT,FAULT_RUN_EXIT,
};

typedef struct model_irq{
	irq_handler handler;
	void*arg;
	unsigned irq;
	bool active;
}model_irq;

typedef struct model{
	struct model*next;
	gh_rm rm;
	gh_host host;
	spinlock queue_lock;
	uint8_t packets[16][GH_RM_PACKET_SIZE];
	size_t lengths[16];
	unsigned head,tail;
	uint8_t request[GH_RM_MAX_PAYLOAD];
	size_t size;
	uint16_t sequence;
	uint16_t next_vmid;
	uint16_t vmid;
	uint32_t id;
	unsigned fragments;
	uint64_t clock;
	unsigned assigned,restored,restore_attempts,restore_fail_at,bells,phase,runs,entries;
	unsigned int sends;
	unsigned unmapped,donated;
	unsigned resets,starts,reclaims,premature_reclaims;
	unsigned resources,contexts;
	unsigned demands,layouts,lend_fragments;
	uint64_t dtb_offset,dtb_size,pc,x0;
	uint64_t physical[4096];
	size_t spans[4096];
	bool returned[4096];
	size_t assigned_bytes;
	unsigned last_command;
	enum fault fault;
	bool active,shared,configured,running,lend,demo,retry;
	bool demand,extent_owned,no_context,init_failed,initialized,ready,early_ready;
	bool accepted_start;
	bool reset_failed_ready,reset_failed_exit,reset_failed_share,reset_failed_assign;
	unsigned int share_failures,assign_failures;
	bool assign_after_reset;
	bool violation;
	model_irq irq;
	bool park;
	completion entered;
}model;

static unsigned passed,failed;
static bool model_requested;
static model*retained;

/* Quarantined teardowns keep their backing for good, so the fault loops use
 * one small chunk each instead of starving the boot of contiguous memory. */
#define FAULT_BYTES (128*1024)

REGISTER_CMDLINE(gunyah_vmm_model){
	.key="gunyah_vmm_model",.type=cmd_cb_bool,.target.boolean=&model_requested,.val_len=sizeof(model_requested),
};

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static void enqueue(model*m,const void*data,size_t size){
	uintn_t flags=spinlock_lock_irqsave(&m->queue_lock);
	if(m->tail-m->head>=16||size>GH_RM_PACKET_SIZE)m->violation=true;
	else{
		memcpy(m->packets[m->tail%16],data,size);
		m->lengths[m->tail++%16]=size;
	}
	spinlock_unlock_irqrestore(&m->queue_lock,flags);
}

static void notification(model*m,unsigned status){
	uint8_t packet[]={0x21,3,0,0,8,0,0x10,0x56,0x23,1,0,0,0,0,0,0};
	gh_put_le16(packet+8,m->vmid);
	packet[12]=status;
	enqueue(m,packet,sizeof(packet));
}

static void parcel_note(model*m,uint32_t id,bool malformed){
	uint8_t packet[20]={0x21,3};
	gh_put_le32(packet+4,id);gh_put_le32(packet+8,0x45678);gh_put_le16(packet+12,m->vmid);
	if(malformed)packet[14]=1;
	enqueue(m,packet,sizeof(packet));
}

static void unknown_note(model*m){
	uint8_t packet[11]={0x21,3};
	gh_put_le32(packet+4,0xdeadbeef);
	enqueue(m,packet,sizeof(packet));
}

static void exit_note(model*m){
	uint8_t packet[20]={0x21,3};
	gh_put_le32(packet+4,GH_RM_VM_EXITED);gh_put_le16(packet+8,m->vmid);gh_put_le32(packet+12,4);
	enqueue(m,packet,sizeof(packet));
}

static void response(model*m,uint32_t error,const void*data,size_t size){
	unsigned count=size>228?(size-228+231)/232:0;
	size_t offset=0;
	for(unsigned fragment=0;fragment<=count;fragment++){
		uint8_t packet[GH_RM_PACKET_SIZE]={0x21};
		size_t header=fragment?8:12;
		size_t bytes=MIN(size-offset,GH_RM_PACKET_SIZE-header);
		packet[1]=(count<<2)|(fragment?0:2);
		gh_put_le16(packet+2,m->sequence);
		gh_put_le32(packet+4,m->id);
		if(!fragment)gh_put_le32(packet+8,error);
		if(bytes)memcpy(packet+header,(const uint8_t*)data+offset,bytes);
		enqueue(m,packet,header+bytes);
		offset+=bytes;
	}
}

static int send(void*data,const void*packet,size_t length,bool push,gh_rm_io_status*status){
	model*m=data;
	const uint8_t*p=packet;
	m->sends++;
	if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,.queue_ready=true};
	if(length<8||p[0]!=0x21)return EPROTO;
	if((p[1]&3)==1){
		m->size=0;m->fragments=p[1]>>2;
		m->sequence=gh_get_le16(p+2);m->id=gh_get_le32(p+4);
	}else if((p[1]&3)||m->sequence!=gh_get_le16(p+2)||m->id!=gh_get_le32(p+4))return EPROTO;
	if(length-8>sizeof(m->request)-m->size)return EMSGSIZE;
	memcpy(m->request+m->size,p+8,length-8);
	m->size+=length-8;
	if(!push)return 0;
	uint8_t reply[312]={0};
	uint32_t error=0;
	size_t bytes=0;
	m->last_command=m->id;
	switch(m->id){
		case GH_RM_GET_VMID:gh_put_le32(reply,3);bytes=4;break;
		case GH_RM_VM_ALLOC:
			if(m->active)m->violation=true;
			/* The bus self tests keep several VMs alive, so never hand
			 * out a VMID that another live VM already owns. */
			m->active=true;m->vmid=m->next_vmid++;
			gh_put_le32(reply,m->vmid);bytes=4;break;
		case GH_RM_MEM_SHARE:case 0x51000012:{
			unsigned acl=gh_get_le16(m->request+8);
			unsigned cursor=12+acl*4;
			unsigned entries=gh_get_le16(m->request+cursor);
			m->lend=m->id==0x51000012;
			m->lend_fragments=m->fragments;
			if(!m->active||!m->assigned||acl!=(m->lend?1:2)||!entries||
				m->size!=20+acl*4+(size_t)entries*16||
				entries!=m->assigned||
				gh_get_le16(m->request+12)!=(m->lend?m->vmid:3))m->violation=true;
			m->entries=entries;
			for(unsigned i=0;i<acl;i++)if(m->request[12+i*4+2]!=7||m->request[12+i*4+3])m->violation=true;
			unsigned matched=0;
			for(unsigned i=0;i<entries;i++){
				const uint8_t*r=m->request+cursor+4+i*16;
				uint64_t address=gh_get_le64(r),span=gh_get_le64(r+8);
				if(i<m->assigned&&address==m->physical[i]&&span==m->spans[i])matched++;
			}
			if(matched!=entries) {
				m->violation=true;
			}
			if(m->reset_failed_share){
				if(!m->share_failures++){
					notification(m,GH_VM_RESET_FAILED);
					if(status)status->queue_ready=false;
					return EAGAIN;
				}
				if(status)status->not_sent=true;
				return EIO;
			}
			m->shared=true;
			if(m->fault==FAULT_SHARE_PROTOCOL)return EPROTO;
			if(m->fault==FAULT_SHARE)return 0;
			gh_put_le32(reply,m->fault==FAULT_HANDLE?UINT32_MAX:0x45678);bytes=4;break;
		}
		case GH_RM_VM_CONFIG:
			if(!m->shared||m->size!=40||gh_get_le16(m->request+2)||gh_get_le32(m->request+4)!=0x45678||
				gh_get_le64(m->request+8)||gh_get_le64(m->request+16)||gh_get_le64(m->request+24)!=m->dtb_offset||
				gh_get_le64(m->request+32)!=m->dtb_size)m->violation=true;
			m->configured=true;break;
		case 0x56000033:
			m->demands++;
			m->violation=true;
			return EPROTO;
		case 0x56000034:
			m->layouts++;
			m->violation=true;
			return EPROTO;
		case GH_RM_VM_INIT:
			m->initialized=true;
			if(m->fault==FAULT_PAGED_RESOURCES)m->demand=m->extent_owned=true;
			if(m->fault==FAULT_INIT||m->fault==FAULT_INIT_RESET){
				m->init_failed=true;
				notification(m,8);
				error=3;
				break;
			}
			if(m->fault==FAULT_INIT_ASYNC||m->fault==FAULT_INIT_ASYNC_EARLY){
				m->init_failed=true;
				if(m->fault==FAULT_INIT_ASYNC_EARLY)notification(m,8);
				response(m,0,NULL,0);
				if(m->fault==FAULT_INIT_ASYNC)notification(m,8);
				return 0;
			}
			if(m->early_ready)notification(m,2);
			response(m,0,NULL,0);
			if(m->reset_failed_ready)notification(m,GH_VM_RESET_FAILED);
			else if(!m->early_ready&&m->fault!=FAULT_READY_LOST)notification(m,2);
			return 0;
		case GH_RM_VM_BOOT_CONTEXT:
			m->contexts++;
			if(!m->ready||m->init_failed)m->violation=true;
			if(m->host.legacy||m->no_context){error=UINT32_MAX;break;}
			if(m->fault==FAULT_CONTEXT){error=5;break;}
			if(m->fault==FAULT_CONTEXT_STATE){m->init_failed=true;notification(m,8);break;}
			if(m->size!=16||m->request[2]>1||gh_get_le16(m->request)!=m->vmid)m->violation=true;
			if(m->request[2]==1)m->pc=gh_get_le64(m->request+8);
			else m->x0=gh_get_le64(m->request+8);
			break;
		case GH_RM_VM_RESOURCES:
			m->resources++;
			if(!m->ready||m->init_failed)m->violation=true;
			gh_put_le32(reply,m->demand?7:m->host.extents?3:2);
			reply[4]=4;gh_put_le64(reply+16,0x111);gh_put_le32(reply+28,96);
			reply[48]=m->fault==FAULT_RESOURCE?99:0;
			gh_put_le32(reply+56,1);gh_put_le64(reply+60,0x222);
			bytes=92;
			if(m->demand){
				static const unsigned types[]={10,9,9,9,9},labels[]={0,0,1,2,3};
				static const uint64_t caps[]={0x333,0x555,0x888,0x777,0x666};
				for(unsigned i=0;i<5;i++){
					uint8_t*r=reply+4+(i+2)*44;
					r[0]=types[i];gh_put_le32(r+8,labels[i]);gh_put_le64(r+12,caps[i]);
				}
				bytes=sizeof(reply);
			}else if(m->host.extents){
				reply[92]=10;gh_put_le64(reply+104,0x333);
				bytes=136;
			}
			break;
		case GH_RM_VM_START:
			m->starts++;
			if(!m->ready||m->init_failed)m->violation=true;
			if(m->fault==FAULT_START){error=5;break;}
			if(m->fault==FAULT_START_STATE){
				m->init_failed=true;
				m->extent_owned=m->demand;
				notification(m,8);
				error=2;
				break;
			}
			m->running=true;
			m->accepted_start=true;
			m->extent_owned=m->demand;
			if(m->demand)m->shared=false;
			if(m->fault==FAULT_START_LOST)return 0;
			if(m->demo)parcel_note(m,GH_RM_MEM_ACCEPTED,false);
			if(m->demo||m->fault==FAULT_START_EXIT){notification(m,3);unknown_note(m);}
			if(m->fault==FAULT_START_EXIT){m->running=false;notification(m,9);exit_note(m);}
			break;
		case GH_RM_VM_STOP:
			if(m->size!=8||m->request[2]!=1||gh_get_le32(m->request+4)!=3)m->violation=true;
			m->running=false;
			if(m->fault==FAULT_STOP)return 0;
			if(m->reset_failed_exit)notification(m,GH_VM_RESET_FAILED);
			else notification(m,9);
			break;
		case GH_RM_VM_RESET:
			m->resets++;
			if(m->running||(!m->demand&&(!m->shared||m->restored)))m->violation=true;
			m->configured=false;
			if(m->fault==FAULT_RESET)return 0;
			if(m->fault==FAULT_RESET_FAILED){notification(m,12);break;}
			if(m->fault==FAULT_INIT_RESET)break;
			if(m->accepted_start&&!m->demand){
				m->accepted_start=false;
				notification(m,10);
				response(m,0,NULL,0);
				exit_note(m);
				unknown_note(m);
				parcel_note(m,GH_RM_MEM_RELEASED,m->fault==FAULT_RELEASE_NOTE);
				if(m->fault!=FAULT_RELEASE_RESET_LOST)notification(m,11);
				return 0;
			}
			m->accepted_start=false;
			notification(m,11);break;
		case GH_RM_MEM_RECLAIM:
			m->reclaims++;
			if(m->demand||m->initialized||m->running){m->premature_reclaims++;error=0xb;break;}
			if(m->fault==FAULT_RECLAIM_BUSY&&m->reclaims==1){error=0xb;break;}
			if(!m->shared||m->size!=8||gh_get_le32(m->request)!=0x45678)m->violation=true;
			m->shared=false;
			m->extent_owned=false;
			if(m->fault==FAULT_RECLAIM)return 0;
			break;
		case GH_RM_VM_DEALLOC:
			if(m->shared||m->extent_owned||m->running||m->configured||m->init_failed||gh_get_le16(m->request)!=m->vmid)m->violation=true;
			m->active=false;
			if(m->fault==FAULT_DEALLOC)return 0;
			break;
		default:m->violation=true;return ENOTSUP;
	}
	response(m,error,reply,bytes);
	return 0;
}

static int receive(void*data,void*packet,size_t*length,gh_rm_io_status*status){
	model*m=data;
	if(status)*status=(gh_rm_io_status){.raw=60,.valid=true,.queue_ready=false};
	uintn_t flags=spinlock_lock_irqsave(&m->queue_lock);
	int result=EAGAIN;
	if(m->head!=m->tail){
		size_t bytes=m->lengths[m->head%16];
		if(*length<bytes)result=EMSGSIZE;
		else{
			memcpy(packet,m->packets[m->head++%16],bytes);*length=bytes;result=0;
			if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,
				.queue_ready=m->head!=m->tail};
			const uint8_t*p=packet;
			if(bytes==16&&(p[1]&3)==3&&gh_get_le32(p+4)==GH_RM_VM_STATUS){
				m->ready=p[12]==2;
				if(p[12]==11||p[12]==12)m->initialized=m->init_failed=false;
			}
		}
	}
	spinlock_unlock_irqrestore(&m->queue_lock,flags);
	return result;
}

static uint64_t clock_ms(void*data){return ((model*)data)->clock;}
static void yield(void*data){((model*)data)->clock+=100;task_yield();}
static const gh_rm_io io={.send=send,.recv=receive,.now=clock_ms,.yield=yield,
	.source_tag=GH_RM_IO_SOURCE_MAINLINE_DT,.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ};

static int assign(void*data,uint64_t address,size_t size,uint64_t*owners,uint16_t guest,bool lend,bool reclaim){
	model*m=data;
	if(!address||!size||(address|size)&4095||guest!=m->vmid)m->violation=true;
	if(!reclaim&&m->reset_failed_assign&&!m->assign_failures++){
		notification(m,GH_VM_RESET_FAILED);
		if(!mutex_is_locked(&m->rm.lock)&&!gh_rm_poll(&m->rm)&&m->rm.vms&&
			m->rm.vms->status==GH_VM_RESET_FAILED){
			m->assign_after_reset=true;
		}
	}
	if(reclaim){
		if(m->extent_owned||m->initialized||m->running||m->shared||*owners==(UINT64_C(1)<<3))m->violation=true;
		unsigned i;
		for(i=0;i<m->assigned;i++)if(m->physical[i]==address&&m->spans[i]==size)break;
		if(i==m->assigned||m->returned[i])m->violation=true;
		bool partial_failure=m->fault==FAULT_RESTORE&&
			m->restore_attempts++==m->restore_fail_at;
		if(partial_failure)return EIO;
		m->returned[i]=true;
		m->restored++;
		*owners=UINT64_C(1)<<3;
		return m->fault==FAULT_ASSIGN_ROLLBACK?EIO:0;
	}
	if(*owners!=(UINT64_C(1)<<3))m->violation=true;
	if(m->assigned>=ARRAY_SIZE(m->physical)){m->violation=true;return EINVAL;}
	m->physical[m->assigned]=address;
	m->returned[m->assigned]=false;
	m->spans[m->assigned++]=size;
	m->assigned_bytes+=size;
	*owners=(UINT64_C(1)<<58)|(lend?0:UINT64_C(1)<<3);
	if(m->fault==FAULT_ASSIGN||
		((m->fault==FAULT_ASSIGN_N||m->fault==FAULT_ASSIGN_ROLLBACK)&&m->assigned==2))return EIO;
	return 0;
}

static int run(void*data,uint64_t cap,const uint64_t resume[3],gh_run_reply*reply){
	model*m=data;
	m->runs++;
	if(cap!=0x111||!m->running){m->violation=true;return EPROTO;}
	if(m->fault==FAULT_RUN){reply->state=0xdead;return 0;}
	if(m->fault==FAULT_RUN_EXIT){
		m->running=false;notification(m,9);exit_note(m);
		int result=gh_rm_poll(&m->rm);
		return result?result:ENOTSUP;
	}
	if(m->fault==FAULT_WIDTH){*reply=(gh_run_reply){.state=5,.data={0x9000000,3,0}};return 0;}
	if(m->park){reply->state=1;complete(&m->entered);return 0;}
	if(m->demo){
		static const char text[]="GUNYAH_GUEST_HELLO\n";
		if(m->phase<sizeof(text)-1)*reply=(gh_run_reply){.state=5,.data={0x9000000,1,text[m->phase++]}};
		else if(m->phase++==sizeof(text)-1)*reply=(gh_run_reply){.state=5,.data={0x9000008,4,1}};
		else{
			if(m->bells!=1){m->violation=true;return EPROTO;}
			m->running=false;notification(m,9);exit_note(m);reply->state=0x100;
		}
		return 0;
	}
	if(m->phase==1&&!m->retry){m->retry=true;return EAGAIN;}
	switch(m->phase++){
		case 0:*reply=(gh_run_reply){.state=5,.data={0x9000000,1,UINT64_C(0xfeed000000000047)}};break;
		case 1:
			if(resume[0]||resume[1])m->violation=true;
			*reply=(gh_run_reply){.state=4,.data={0x9000004,4,0}};break;
		case 2:
			if(resume[0]!=0x1234||resume[1])m->violation=true;
			if(m->irq.active)m->irq.handler(m->irq.irq,m->irq.arg);
			reply->state=1;break;
		case 3:*reply=(gh_run_reply){.state=5,.data={0x9000008,4,1}};break;
		default:m->running=false;notification(m,9);reply->state=0x100;break;
	}
	return 0;
}

static int bell(void*data,uint64_t cap,uint64_t flags){
	model*m=data;
	if(cap!=0x222||flags!=1||!m->running){m->violation=true;return EPROTO;}
	m->bells++;
	return 0;
}

static int irq_create(void*data,uint32_t virq,irq_handler handler,void*arg,gh_irq*out){
	model*m=data;
	if(m->fault==FAULT_IRQ_BUSY)return EBUSY;
	if(virq!=96||m->irq.active){m->violation=true;return EPROTO;}
	*out=(gh_irq){.irq=virq};
	m->irq=(model_irq){.handler=handler,.arg=arg,.irq=virq,.active=true};
	return m->fault==FAULT_IRQ_CLEANUP?EOWNERDEAD:0;
}

static int irq_release(void*data,const gh_irq*irq,irq_handler handler,void*arg){
	model*m=data;
	if(m->configured||m->running||!m->irq.active||irq->irq!=m->irq.irq||handler!=m->irq.handler||arg!=m->irq.arg){m->violation=true;return EPROTO;}
	m->irq.active=false;
	return 0;
}

static int unmap(void*data,uint64_t space,uint64_t extent,uint64_t address,uint32_t flags,uint64_t physical,size_t size){
	model*m=data;
	(void)space;(void)extent;(void)address;(void)flags;(void)physical;(void)size;
	m->violation=true;
	m->unmapped++;
	return EPROTO;
}

static int donate(void*data,uint32_t flags,uint64_t from,uint64_t to,uint64_t physical,size_t size){
	model*m=data;
	(void)flags;(void)from;(void)to;(void)physical;(void)size;
	m->violation=true;
	m->donated++;
	return EPROTO;
}

static const gh_host_ops host_ops={.assign=assign,.run=run,.bell=bell,.irq_create=irq_create,.irq_release=irq_release,.unmap=unmap,.donate=donate};

static model*new_model(enum fault fault){
	model*m=zalloc(sizeof(*m));
	if(!m)return NULL;
	spinlock_init(&m->queue_lock);
	completion_init(&m->entered,"gunyah-model-run");
	gh_rm_init(&m->rm,&io,m);
	m->host = (gh_host) {
		.rm = &m->rm, .ops = &host_ops, .data = m,
		.initial_owners = UINT64_C(1) << 3, .doorbells = true,
		.ops_mask = GH_ABI_MMIO | GH_ABI_BELL | GH_ABI_SHARE | GH_ABI_LEND,
	};
	m->fault=fault;
	if(fault==FAULT_RESTORE)m->restore_fail_at=1;
	m->dtb_offset=0x10000;m->dtb_size=16384;
	m->next_vmid=0x123;
	m->vmid=0x123;
	return m;
}

static void retain(model*m){m->next=retained;retained=m;}

static unsigned hold_extent_spacers(page**spacers,unsigned max_spacers){
	page*pool[64]={0};
	unsigned count=0,held=0;
	while(count<ARRAY_SIZE(pool)&&held<max_spacers){
		page*p=alloc_page();
		if(!p)break;
		pool[count++]=p;
		uintn_t pfn=page_to_pfn(p);
		for(unsigned i=0;i+1<count;i++){
			if(!pool[i])continue;
			if((page_to_pfn(pool[i])^UL(1))==pfn){
				unsigned odd=(pfn&1)?count-1:i;
				spacers[held++]=pool[odd];
				pool[odd]=NULL;
				break;
			}
		}
	}
	for(unsigned i=0;i<count;i++)
		if(pool[i])free_page(pool[i]);
	return held;
}

static int prepare(model*m,void**vm,void**cpu,bool lend,size_t bytes){
	int result=gh_vm_create_host(&m->host,40,vm);
	if(result)return result;
	page*spacers[4]={0};
	unsigned held=bytes>2*1024*1024?hold_extent_spacers(spacers,ARRAY_SIZE(spacers)):0;
	result=gh_engine_ops.alloc_memory(*vm,bytes);
	for(unsigned i=0;i<held;i++)free_page(spacers[i]);
	void*tree=malloc(16384);
	if(!tree)return ENOMEM;
	if(!result)result=aux_virt_guest_fdt(tree,16384,0x40000000,bytes,1);
	if(!result)result=gh_engine_ops.copy_memory(*vm,0x10000,tree,16384,true);
	free(tree);
	if(!result)result=gh_engine_ops.create_vcpu(*vm,0,cpu);
	virt_boot boot={.address=0x40000000,.entry=0x40000000,.dtb_offset=0x10000,.dtb_size=16384,.lend=lend};
	if(!result)result=gh_engine_ops.boot(*vm,&boot);
	return result;
}

static void image_layout(bool refused){
	model*m=new_model(refused?FAULT_START_STATE:FAULT_NONE);
	if(!check(!!m,"allocate the aligned image layout model"))return;
	m->dtb_offset=AUX_VIRT_TINY_DTB_OFFSET;m->dtb_size=AUX_VIRT_TINY_DTB_SIZE;
	void*vm=NULL,*cpu=NULL;
	void*tree=malloc(AUX_VIRT_TINY_DTB_SIZE);
	int result=tree?gh_vm_create_host(&m->host,40,&vm):ENOMEM;
	if(!result)result=gh_engine_ops.alloc_memory(vm,AUX_VIRT_TINY_MEMORY);
	uint8_t sent[]={0x12,0x34,0x56,0x78},received[4]={0};
	if(!result)result=gh_engine_ops.copy_memory(vm,2*1024*1024-2,sent,sizeof(sent),true);
	if(!result)result=gh_engine_ops.copy_memory(vm,2*1024*1024-2,received,sizeof(received),false);
	if(!result)check(!memcmp(sent,received,sizeof(sent)),"scattered guest copies cross pinned chunk boundaries");
	if(!result)result=aux_virt_guest_fdt(tree,AUX_VIRT_TINY_DTB_SIZE,AUX_VIRT_TINY_BASE,AUX_VIRT_TINY_MEMORY,1);
	if(!result)result=gh_engine_ops.copy_memory(vm,AUX_VIRT_TINY_DTB_OFFSET,tree,AUX_VIRT_TINY_DTB_SIZE,true);
	if(!result)result=gh_engine_ops.create_vcpu(vm,0,&cpu);
	virt_boot boot={.address=AUX_VIRT_TINY_BASE,.entry=AUX_VIRT_TINY_BASE,
		.dtb_offset=AUX_VIRT_TINY_DTB_OFFSET,.dtb_size=AUX_VIRT_TINY_DTB_SIZE,.lend=true};
	virt_boot oversized=boot;
	oversized.dtb_size+=4096;
	if(!result)check(gh_engine_ops.boot(vm,&oversized)==EINVAL&&!m->assigned,
		"an oversized DT region is rejected before transferring any chunk");
	if(!result)result=gh_engine_ops.boot(vm,&boot);
	if(!check(result==(refused?ENODEV:0),"aligned image layout reaches START and preserves a known refusal"))goto done;
	check(m->assigned_bytes==AUX_VIRT_TINY_MEMORY&&
		m->entries==m->assigned&&!m->violation,
		"fragmented LEND describes every dedicated chunk");
	check(m->pc==AUX_VIRT_TINY_BASE&&m->x0==AUX_VIRT_TINY_BASE+AUX_VIRT_TINY_DTB_OFFSET,
		"boot context points to the image and separate aligned DT region");
	if(!refused)result=gh_engine_ops.halt_vm(vm);
	else result=0;
	if(!result)result=gh_engine_ops.reset_vm(vm);
	if(!result)result=gh_engine_ops.reclaim_memory(vm);
	check(!result&&m->resets==1&&m->reclaims==1&&m->restored==m->entries&&!gh_vm_owned_memory(vm),
		"RESET11 and parcel reclaim return every chunk before page release");
	if(!result)result=gh_engine_ops.shutdown_vm(vm);
	check(!result&&!m->active&&!m->irq.active&&!m->violation,"the larger classic image deallocates cleanly");
done:
	free(tree);
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	if(m->host.refs)retain(m);else free(m);
}

static void system_off_reset(void){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate the real guest exit sequence model"))return;
	m->demo=true;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,true,2*1024*1024);
	char text[64]={0};
	unsigned bytes=0;
	bool off=false;
	for(unsigned i=0;!result&&i<64;i++){
		virt_exit exit={0};
		result=gh_engine_ops.run(cpu,0,&exit);
		if(result)break;
		if(exit.reason==VIRT_EXIT_SHUTDOWN){off=true;break;}
		if(exit.reason!=VIRT_EXIT_MMIO_DATA||!exit.mmio.write){result=EPROTO;break;}
		if(exit.mmio.address==0x9000000&&exit.mmio.size==1&&bytes<sizeof(text)-1)text[bytes++]=exit.mmio.data;
		else if(exit.mmio.address==0x9000008&&exit.mmio.size==4)result=gh_engine_ops.doorbell(vm,1,1);
		else result=EPROTO;
		if(!result)result=gh_engine_ops.complete_mmio(cpu,0,false);
	}
	check(!result&&off&&!strcmp(text,"GUNYAH_GUEST_HELLO\n")&&m->bells==1,
		"HELLO and the bell complete before SYSTEM_OFF becomes a clean shutdown");
	if(!result)result=gh_engine_ops.halt_vm(vm);
	if(!result)result=gh_engine_ops.reset_vm(vm);
	check(!result&&m->rm.vms->status==11&&!m->rm.poisoned&&m->rm.dropped==2,
		"RESET reply, late EXITED, unknown note, MEM_RELEASED and RESET11 preserve the waiter");
	if(!result)result=gh_engine_ops.reclaim_memory(vm);
	if(!result)result=gh_engine_ops.shutdown_vm(vm);
	check(!result&&m->reclaims==1&&m->restored==m->assigned&&!m->active&&!m->violation,
		"the successful guest returns its parcel, SCM ownership, pages and VM");
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	if(m->host.refs)retain(m);else free(m);
}

static void release_note_failures(void){
	for(unsigned i=0;i<2;i++){
		model*m=new_model(i?FAULT_RELEASE_RESET_LOST:FAULT_RELEASE_NOTE);
		if(!check(!!m,"allocate a release notification failure model"))return;
		void*vm=NULL,*cpu=NULL;
		int result=prepare(m,&vm,&cpu,true,FAULT_BYTES);
		if(!result)result=gh_engine_ops.halt_vm(vm);
		if(!result)result=gh_engine_ops.reset_vm(vm);
		check(result==(i?ETIMEDOUT:EPROTO)&&m->rm.poisoned&&!m->reclaims&&!m->restored&&
			gh_vm_owned_memory(vm)==FAULT_BYTES,"release alone or a malformed note cannot return backing before RESET11");
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		if(m->host.refs)retain(m);else free(m);
	}
}

static void terminal_races(void){
	for(unsigned i=0;i<2;i++){
		model*m=new_model(i?FAULT_RUN_EXIT:FAULT_START_EXIT);
		if(!check(!!m,"allocate a terminal notification race model"))return;
		void*vm=NULL,*cpu=NULL;
		int result=prepare(m,&vm,&cpu,true,2*1024*1024);
		virt_exit exit={0};
		if(!result)result=gh_engine_ops.run(cpu,0,&exit);
		check(!result&&exit.reason==VIRT_EXIT_SHUTDOWN&&!m->violation,
			"EXITED wins a START reply or a final unsupported RUN without resurrecting the guest");
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		check(!m->host.refs&&!m->rm.poisoned&&!m->violation,"terminal races still finish the classic teardown");
		if(m->host.refs)retain(m);else free(m);
	}
}

static void success(bool lend,bool dynamic,bool fallback){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate isolated hypervisor model"))return;
	m->host.extents=dynamic;
	m->no_context=fallback;
	m->early_ready=lend;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,lend,2*1024*1024+4096);
	if(!check(!result,"configure/init/start with a dedicated multi-extent parcel"))goto done;
	check(m->assigned_bytes==2*1024*1024+4096&&m->assigned>=2&&m->assigned==m->entries&&
		(m->demand?m->extent_owned:m->shared)&&!m->violation,"SCM assignment precedes a correctly encoded lend/share parcel");
	check(!m->demands&&!m->layouts&&!m->demand,"dedicated parcels never negotiate demand paging or address layout");
	check(m->ready&&m->resources==1&&m->starts==1,"only an observed READY permits resource discovery and START");
	uint8_t byte=0;
	check(gh_engine_ops.copy_memory(vm,0,&byte,1,false)==(lend?EACCES:0),"host access follows actual parcel ownership");
	virt_exit exit={0};
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_MMIO_DATA&&exit.mmio.data=='G'&&exit.mmio.size==1,"MMIO reports data without a fictional register bank");
	unsigned runs=m->runs;
	check(gh_engine_ops.run(cpu,0,&exit)==EBUSY&&m->runs==runs,"uncompleted MMIO cannot reenter the guest");
	check(!gh_engine_ops.complete_mmio(cpu,0,false)&&gh_engine_ops.complete_mmio(cpu,0,false)==EINVAL,"MMIO completion is consumed exactly once");
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_INTERRUPT,"a retry retains the pending resume payload");
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_MMIO_DATA&&!exit.mmio.write,"read MMIO returns a separate completion request");
	check(gh_engine_ops.complete_mmio(cpu,UINT64_MAX,false)==EINVAL&&!gh_engine_ops.complete_mmio(cpu,0x1234,false),"read completion validates the access width");
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_WFI,"a wake IRQ arriving before sleep is retained");
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_MMIO_DATA,"guest doorbell notification exits with its own data");
	m->host.doorbells=false;
	check(gh_engine_ops.doorbell(vm,1,1)==ENOTSUP&&!m->bells,"a missing hypervisor doorbell feature remains unsupported");
	m->host.doorbells=true;
	check(gh_engine_ops.doorbell(vm,99,1)==ENOENT&&!gh_engine_ops.doorbell(vm,1,1)&&m->bells==1,"only the matching RM doorbell capability is used");
	gh_engine_ops.complete_mmio(cpu,0,false);
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_SHUTDOWN,"a system-off exit terminates proxy execution");
	check(!gh_engine_ops.halt_vm(vm)&&!gh_engine_ops.reset_vm(vm)&&!m->irq.active,"reset confirmation precedes wake IRQ retirement");
	check(!gh_engine_ops.reclaim_memory(vm)&&!gh_vm_owned_memory(vm)&&m->restored==m->assigned,"RM reclaim precedes SCM restore and release of dedicated memory");
	check(!gh_engine_ops.shutdown_vm(vm)&&!m->active&&!m->rm.vms,"VM deallocation requires a validated final acknowledgement");
	check(gh_engine_ops.alloc_memory(vm,4096)==ESHUTDOWN,"an acknowledged VM deallocation cannot be resurrected");
done:
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	check(!m->violation,"all hypervisor model ownership and RPC ordering constraints hold");
	if(m->host.refs)retain(m);else free(m);
}

static void failures(void){
	for(enum fault fault=FAULT_ASSIGN;fault<=FAULT_START_LOST;fault++){
		model*m=new_model(fault);
		if(!check(!!m,"allocate independent fault model"))return;
		void*vm=NULL,*cpu=NULL;
		size_t bytes=(fault==FAULT_ASSIGN_N||fault==FAULT_ASSIGN_ROLLBACK||fault==FAULT_RESTORE)?
			2*1024*1024+4096:FAULT_BYTES;
		int result=prepare(m,&vm,&cpu,true,bytes);
		if(fault==FAULT_ASSIGN_N){
			check(result==EIO&&m->assigned>=2&&m->restored==1&&gh_vm_owned_memory(vm)==bytes,
				"a later SCM assign failure rolls back only confirmed earlier extents");
			if(vm)gh_engine_ops.destroy_vm(vm);
			if(cpu)gh_engine_ops.destroy_vcpu(cpu);
			check(!m->violation,"partial SCM assignment leaves later extents untouched");
			if(m->host.refs)retain(m);else free(m);
			continue;
		}
		if(fault==FAULT_ASSIGN_ROLLBACK){
			check(result==EIO&&m->assigned>=2&&m->restored==1&&
				gh_vm_owned_memory(vm)==bytes,
				"a rollback failure quarantines the confirmed and failed extents");
			check(gh_engine_ops.alloc_memory(vm,4096)==EIO,
				"rollback uncertainty cannot be reused as fresh backing");
			if(vm)gh_engine_ops.destroy_vm(vm);
			if(cpu)gh_engine_ops.destroy_vcpu(cpu);
			check(!m->violation,"rollback failure leaves later extents untouched");
			if(m->host.refs)retain(m);else free(m);
			continue;
		}
		if(fault==FAULT_SHARE_PROTOCOL)check(m->rm.poisoned&&m->shared&&m->assigned&&!m->restored,
			"an unrecognized send status quarantines a possibly accepted lend without SCM restore");
		if(fault==FAULT_RESOURCE)check(!m->irq.active,"malformed resource replies cannot publish host IRQs");
		if(fault==FAULT_START){
			check(result==EBUSY&&!m->rm.poisoned,"a known start refusal retains a usable RM channel");
			check(!gh_engine_ops.shutdown_vm(vm)&&!m->active&&!gh_vm_owned_memory(vm),"a refused start can reset/reclaim/deallocate safely");
		}else{
			if(fault==FAULT_RESTORE&&m->assigned<2){
				if(!result)result=gh_engine_ops.shutdown_vm(vm);
				check(!result&&m->restored==m->assigned&&!gh_vm_owned_memory(vm),
					"a single SCM extent completes restore without a partial-failure injection");
				if(cpu)gh_engine_ops.destroy_vcpu(cpu);
				if(vm)gh_engine_ops.destroy_vm(vm);
				check(!m->violation,"single-extent restore preserves SCM/RM resource ordering");
				if(m->host.refs)retain(m);else free(m);
				continue;
			}
			if(!result&&(fault==FAULT_RUN||fault==FAULT_WIDTH)){
				virt_exit exit={0};
				result=gh_engine_ops.run(cpu,0,&exit);
			}else if(!result)result=gh_engine_ops.shutdown_vm(vm);
			check(result!=0,"fault injection cannot report a successful lifecycle");
			if(fault!=FAULT_DEALLOC)check(gh_vm_owned_memory(vm)==bytes,"ambiguous RM/SCM ownership retains all dedicated backing");
			check(gh_engine_ops.alloc_memory(vm,4096)==EIO,"quarantined ownership cannot be reused");
		}
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		if(fault==FAULT_IRQ_CLEANUP&&m->irq.handler)check(m->irq.handler(m->irq.irq,m->irq.arg),"quarantined IRQ callbacks retain a valid owner after vCPU close");
		check(!m->violation,"faults never violate SCM/RM resource ordering");
		if(m->host.refs)retain(m);else free(m);
	}
}

static void classic_failures(void){
	static const enum fault faults[]={
		FAULT_START,FAULT_IRQ_BUSY,FAULT_CONTEXT,FAULT_RESTORE,FAULT_RESET,FAULT_START_LOST,FAULT_RESOURCE,
	};
	for(unsigned i=0;i<ARRAY_SIZE(faults);i++){
		model*m=new_model(faults[i]);
		if(!check(!!m,"allocate isolated classic parcel fault model"))return;
		m->host.extents=true;
		void*vm=NULL,*cpu=NULL;
		size_t bytes=faults[i]==FAULT_RESTORE?2*1024*1024+4096:FAULT_BYTES;
		int result=prepare(m,&vm,&cpu,true,bytes);
		if(faults[i]==FAULT_START||faults[i]==FAULT_IRQ_BUSY||faults[i]==FAULT_CONTEXT){
			check(result==EBUSY&&!gh_engine_ops.shutdown_vm(vm)&&!gh_vm_owned_memory(vm),
				"a READY abort confirms RESET before reclaiming its classic parcel and SCM ownership");
			check(m->resets==1&&m->reclaims==1&&!m->premature_reclaims&&!m->active&&!m->rm.vms&&!m->irq.active,
				"confirmed RESET and parcel return permit clean VM/IRQ deallocation");
			check(m->starts==(faults[i]==FAULT_START),"failed IRQ/context setup never sends START");
			check(!m->unmapped&&!m->donated&&m->restored==m->assigned,
				"classic parcels use RM ownership return without speculative extent operations");
		}else{
			if(!result)result=gh_engine_ops.shutdown_vm(vm);
			check(result!=0&&gh_vm_owned_memory(vm)==bytes,"ambiguous RM/SCM transitions retain dedicated backing");
			check(gh_engine_ops.alloc_memory(vm,4096)==EIO,"parcel return faults cannot be retried as fresh allocations");
			if(faults[i]==FAULT_RESTORE)check(m->resets==1&&m->reclaims==1&&m->restored==1,
				"SCM restore follows RESET and reclaim but a failed restore prevents page release");
			if(faults[i]==FAULT_RESET)check(m->resets==1&&!m->reclaims&&!m->restored,
				"an unconfirmed RESET prevents reclaim and SCM restore");
		}
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		check(!m->violation&&!m->demands&&!m->layouts&&!m->unmapped&&!m->donated,
			"classic failure paths never use paging RPCs or extent hypercalls");
		if(m->host.refs)retain(m);else free(m);
	}
}

static void reclaim_refusal(void){
	model*m=new_model(FAULT_IRQ_BUSY);
	if(!check(!!m,"allocate an initialized parcel refusal model"))return;
	m->host.extents=true;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,true,FAULT_BYTES);
	check(result==EBUSY&&!m->starts&&m->shared&&!m->extent_owned,
		"IRQ setup failure leaves an RM-tracked unstarted parcel");
	m->fault=FAULT_RECLAIM_BUSY;
	check(gh_engine_ops.shutdown_vm(vm)==EINVAL&&m->resets==1&&m->reclaims==1&&!m->rm.poisoned&&
		m->rm.reply_error_valid&&m->rm.reply_error==0xb&&gh_vm_owned_memory(vm)==FAULT_BYTES,
		"a known MEM_INUSE refusal after confirmed RESET retains backing and its raw RM error");
	check(m->shared&&!m->extent_owned&&!m->unmapped&&!m->donated&&!m->restored,
		"reclaim refusal preserves the parcel handle without speculative HVC or SCM return");
	check(gh_engine_ops.alloc_memory(vm,4096)==EIO,"a refused reclaim cannot expose backing for reuse");
	check(!gh_engine_ops.shutdown_vm(vm)&&m->resets==1&&m->reclaims==2&&!m->active&&!gh_vm_owned_memory(vm),
		"owned cleanup retries only the same parcel without repeating confirmed RESET");
	check(!m->unmapped&&!m->donated&&m->restored==m->assigned,
		"resumed parcel reclaim restores SCM ownership exactly once");
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	check(!m->violation&&!m->premature_reclaims,"reclaim refusal never changes the negotiated ownership order");
	if(m->host.refs)retain(m);else free(m);
}

typedef struct irq_model{
	unsigned types,enables,disables;
	bool enabled;
}irq_model;

static bool irq_model_handler(unsigned irq,void*arg){
	(void)irq;(void)arg;
	return true;
}

static int irq_model_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)spec->param[1];
	return 0;
}

static int irq_model_type(irq_data*data,irq_type type){
	(void)type;
	((irq_model*)data->domain->host_data)->types++;
	return 0;
}

static int irq_model_enable(irq_data*data,bool enabled){
	irq_model*m=data->domain->host_data;
	m->enabled=enabled;
	if(enabled)m->enables++;
	else m->disables++;
	return 0;
}

static int irq_model_state(irq_data*data,irqchip_irq_state which,bool state){
	if(which!=IRQCHIP_STATE_MASKED)return ENOTSUP;
	return irq_model_enable(data,!state);
}

static void irq_model_disable(irq_data*data){
	irq_model_enable(data,false);
}

static void irq_ownership(void){
	static const irq_domain_ops ops={.translate=irq_model_translate};
	irq_model m={0};
	irq_chip chip={.name="gunyah-irq-model",.set_type=irq_model_type,.set_enabled_checked=irq_model_enable};
	irq_fwspec spec={.fdt=&m,.node=1,.param_count=2,.param={777,IRQ_TYPE_EDGE_RISING}};
	irq_domain*domain=irq_domain_create("gunyah-irq-model",&m,1,1024,&chip,&ops,&m,NULL,IRQ_DOMAIN_IDENTITY);
	if(!check(!!domain,"create an isolated IRQ controller model"))return;
	unsigned irq=IRQ_SPURIOUS;
	gh_irq claimed={0},conflict={0};
	int result=irq_domain_create_mapping(domain,777,IRQ_TYPE_LEVEL_HIGH,&irq);
	if(!check(!result,"pre-map a controller IRQ without an action"))goto done;
	result=gh_irq_request(&spec,irq_model_handler,&m,&claimed);
	if(!check(!result&&!claimed.owned&&claimed.irq==irq&&m.enabled&&m.types==1,
		"the production vCPU IRQ path borrows an idle mapping and claims it exclusively"))goto done;
	check(irq_domain_dispose_mapping(irq)==EBUSY,"the vCPU action pins its borrowed mapping for its lifetime");
	check(gh_irq_request(&spec,irq_model_handler,&chip,&conflict)==EBUSY&&
		irq_register(irq,irq_model_handler,&chip,"shared-conflict")==EBUSY&&
		irq_register_exclusive(irq,irq_model_handler,&m,"exclusive-conflict")==EBUSY,
		"an exclusive vCPU action rejects shared and exclusive consumers atomically");
	check(m.types==1&&m.enables==1&&!m.disables&&m.enabled,
		"conflicting consumers cannot reconfigure or disable the owned IRQ");
	check(!gh_irq_release(&claimed,irq_model_handler,&m)&&!m.enabled&&
		irq_find_mapping(domain,777)==irq,"vCPU teardown drops its action and preserves the controller mapping");
	result=irq_register(irq,irq_model_handler,&chip,"existing-action");
	if(!check(!result,"install a foreign action in the isolated IRQ model"))goto done;
	unsigned types=m.types,enables=m.enables,disables=m.disables;
	check(gh_irq_request(&spec,irq_model_handler,&m,&conflict)==EBUSY&&
		m.types==types&&m.enables==enables&&m.disables==disables,
		"a pre-existing action refuses vCPU admission without hardware changes");
	check(!irq_unregister_handler(irq,irq_model_handler,&chip),"release only the fixture's foreign action");
	check(!irq_domain_dispose_mapping(irq),"release the fixture's original controller mapping");
	irq=IRQ_SPURIOUS;
	chip.set_enabled_checked=NULL;
	chip.set_state=irq_model_state;
	chip.disable=irq_model_disable;
	result=gh_irq_request(&spec,irq_model_handler,&m,&claimed);
	if(!check(!result&&claimed.owned&&m.enabled,
		"new vCPU mappings use checked enable through the controller MASKED state hook"))goto done;
	irq=claimed.irq;
	check(!gh_irq_release(&claimed,irq_model_handler,&m)&&!m.enabled&&irq_find_mapping(domain,777)==IRQ_SPURIOUS,
		"teardown disposes mappings created by the vCPU");
	irq=IRQ_SPURIOUS;
done:
	if(irq!=IRQ_SPURIOUS){
		irq_unregister(irq);
		irq_domain_dispose_mapping(irq);
	}
	check(!irq_domain_remove(domain),"remove the isolated IRQ controller model");
}

static void paged_resources(void){
	model*m=new_model(FAULT_PAGED_RESOURCES);
	if(!check(!!m,"allocate an unsolicited paged parcel model"))return;
	m->host.extents=true;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,true,FAULT_BYTES);
	check(result==ENOTSUP&&m->demand&&m->extent_owned&&m->shared,
		"paged resource replies cannot turn dedicated backing into an implicit guestmemfd path");
	check(!m->demands&&!m->layouts&&m->resources==1&&!m->contexts&&!m->starts&&!m->irq.active,
		"unsolicited paging stops before context setup, START or IRQ admission");
	check(gh_engine_ops.shutdown_vm(vm)==EIO&&gh_vm_owned_memory(vm)==FAULT_BYTES&&
		!m->resets&&!m->reclaims&&!m->restored&&!m->unmapped&&!m->donated,
		"unknown paged ownership is retained without assuming RESET clears the parcel's paging state");
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	check(!m->violation&&m->active&&m->shared&&m->extent_owned,
		"a future paged parcel remains quarantined after all userspace handles close");
	if(m->host.refs)retain(m);else free(m);
}

static void legacy_ready(void){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate legacy RM scheduling model"))return;
	m->host.legacy=true;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,false,2*1024*1024);
	check(!result,"legacy VM init waits for a READY notification following the acknowledgement");
	if(!result){
		virt_exit exit={0};
		check(gh_engine_ops.run(cpu,0,&exit)==ENOTSUP,"legacy run replies do not pretend to provide modern MMIO semantics");
	}
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	check(!m->host.refs&&!m->violation&&!m->contexts,"legacy proxy resources tear down without modern calls");
	if(m->host.refs)retain(m);else free(m);
}

static void legacy_failures(void){
	static const enum fault faults[]={FAULT_SHARE_PROTOCOL,FAULT_START,FAULT_RECLAIM,FAULT_RESTORE};
	for(unsigned i=0;i<ARRAY_SIZE(faults);i++){
		model*m=new_model(faults[i]);
		if(!check(!!m,"allocate an isolated legacy ABI failure model"))return;
		m->host.legacy=true;
		void*vm=NULL,*cpu=NULL;
		size_t bytes=faults[i]==FAULT_RESTORE?2*1024*1024+4096:FAULT_BYTES;
		int result=prepare(m,&vm,&cpu,false,bytes);
		if(faults[i]==FAULT_SHARE_PROTOCOL){
			check(result==EPROTO&&m->rm.poisoned&&!m->restored&&m->assigned&&
				gh_vm_owned_memory(vm)==FAULT_BYTES,
				"legacy share refusal quarantines ownership without publishing a VM");
		}else if(faults[i]==FAULT_START){
			check(result==EBUSY&&!m->rm.poisoned&&m->starts==1,
				"legacy START refusal remains a known RM error");
		}else if(faults[i]==FAULT_RECLAIM){
			if(!result)result=gh_engine_ops.halt_vm(vm);
			if(!result)result=gh_engine_ops.reset_vm(vm);
			check(result==ETIMEDOUT&&!m->restored&&gh_vm_owned_memory(vm)==FAULT_BYTES,
				"legacy reclaim timeout quarantines the parcel and backing");
		}else{
			if(faults[i]==FAULT_RESTORE&&m->assigned<2){
				if(!result)result=gh_engine_ops.halt_vm(vm);
				if(!result)result=gh_engine_ops.reset_vm(vm);
				if(!result)result=gh_engine_ops.shutdown_vm(vm);
				check(!result&&m->restored==m->assigned&&!gh_vm_owned_memory(vm),
					"legacy single-extent restore completes without a partial failure");
			}else{
				if(!result)result=gh_engine_ops.halt_vm(vm);
				if(!result)result=gh_engine_ops.reset_vm(vm);
				check(result==EIO&&m->restore_attempts>=2&&m->restored==1&&
					!m->returned[1]&&gh_vm_owned_memory(vm)==bytes,
					"legacy reclaim failure after one restored extent retains all backing");
			}
		}
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		check(!m->violation,"legacy ABI failure matrix preserves RM and SCM ordering");
		if(m->host.refs)retain(m);else free(m);
	}
}

static void init_failures(void){
	for(unsigned mode=0;mode<4;mode++){
		bool lost=mode&1;
		model*m=new_model(lost?FAULT_INIT_RESET:FAULT_INIT);
		if(!check(!!m,"allocate an initialization failure model"))return;
		m->host.extents=mode&2;
		void*vm=NULL,*cpu=NULL;
		int result=prepare(m,&vm,&cpu,true,FAULT_BYTES);
		check(result==EPERM&&m->init_failed&&!m->rm.poisoned,"known INIT refusal preserves its failure state and RM channel");
		result=vm?gh_engine_ops.shutdown_vm(vm):EINVAL;
		if(lost){
			check(result==ETIMEDOUT&&m->resets==1&&m->rm.poisoned,"failed initialization still requires a confirmed RESET");
			check(gh_vm_owned_memory(vm)==FAULT_BYTES&&m->active,"missing RESET notification retains backing and VM ownership");
		}else{
			check(!result&&m->resets==1&&!m->init_failed,"failed initialization resets before VM deallocation");
			check(m->reclaims==1&&!m->premature_reclaims,"INIT failure releases mappings before reclaiming its parcel");
			check(!gh_vm_owned_memory(vm)&&!m->active&&m->restored==m->assigned,"confirmed initialization unwind reclaims dedicated backing");
		}
		check(!m->violation,"initialization unwind follows the negotiated memory contract");
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		if(m->host.refs)retain(m);else free(m);
	}
}

static void reset_failed_teardown(void){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate RESET_FAILED teardown model"))return;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,true,FAULT_BYTES);
	if(!check(!result,"prepare a VM before RESET_FAILED teardown"))goto done;
	unsigned starts=m->starts;
	m->fault=FAULT_RESET_FAILED;
	result=gh_engine_ops.shutdown_vm(vm);
	virt_boot retry={.address=0x40000000,.entry=0x40000000,.dtb_offset=0x10000,
		.dtb_size=16384,.lend=true};
	check(result==EIO&&m->resets==1&&m->reclaims==0&&!m->restored&&
		!m->unmapped&&!m->donated&&m->active&&gh_vm_owned_memory(vm)==FAULT_BYTES&&
		!m->rm.poisoned,
		"RESET_FAILED during teardown quarantines without reclaim or free");
	check(gh_engine_ops.halt_vm(vm) == EIO &&
		gh_engine_ops.reset_vm(vm) == EIO &&
		gh_engine_ops.boot(vm, &retry) == EIO && m->starts == starts &&
		gh_engine_ops.shutdown_vm(vm) == EIO && m->reclaims == 0 &&
		!m->restored && !m->unmapped && !m->donated && m->active &&
		gh_vm_owned_memory(vm) == FAULT_BYTES &&
		gh_rm_vm_dealloc(m->rm.vms) == EBUSY && m->active,
		"RESET_FAILED remains sticky and refuses restart or teardown deallocation");
done:
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	if(m->host.refs)retain(m);else free(m);
}

struct rm_lock_race {
	void *vm;
	completion entered;
	int result;
	bool boot;
	virt_boot boot_args;
};

static int rm_lock_race_worker(void *data)
{
	struct rm_lock_race *race = data;

	complete(&race->entered);
	race->result = race->boot ? gh_engine_ops.boot(race->vm, &race->boot_args) :
		gh_engine_ops.halt_vm(race->vm);
	return 0;
}

static bool rm_lock_waiter_present(model *m)
{
	bool waiting;

	sched_lock_acquire();
	waiting = m->rm.lock.wait.waiters.head != NULL;
	sched_lock_release();
	return waiting;
}

static void reset_failed_lock_race(void)
{
	model *m = new_model(FAULT_NONE);
	void *vm = NULL, *cpu = NULL;
	struct rm_lock_race race;
	task *worker;
	int result, worker_result = EINPROGRESS;
	unsigned int sends;

	if (!check(!!m, "allocate RESET_FAILED lock race model"))
		return;
	result = prepare(m, &vm, &cpu, false, FAULT_BYTES);
	if (!check(!result, "start a VM before the RESET_FAILED lock race"))
		goto done;
	sends = m->sends;
	race = (struct rm_lock_race){
		.vm = vm,
		.result = EINPROGRESS,
	};
	completion_init(&race.entered, "gunyah-rm-lock-race");
	if (!check(!mutex_lock(&m->rm.lock),
			"hold the RM lock before the racing caller"))
		goto done;
	worker = task_create_kernel_ex("gunyah-rm-lock-race", rm_lock_race_worker,
		&race, TASK_PRIORITY_DEFAULT, false);
	if (!check(worker && !task_start(worker),
			"start the caller blocked on the RM lock")) {
		mutex_unlock(&m->rm.lock);
		if (worker)
			task_free(worker);
		goto done;
	}
	check(!selftest_wait_completion(&race.entered),
		"caller starts the RM lock race");
	selftest_wait_while(!rm_lock_waiter_present(m))
		task_yield();
	check(rm_lock_waiter_present(m),
		"caller is queued on the RM lock after the early check");
	notification(m, GH_VM_RESET_FAILED);
	check(!gh_rm_poll(&m->rm) && m->rm.vms &&
		m->rm.vms->status == GH_VM_RESET_FAILED,
		"poll path publishes RESET_FAILED while the caller waits");
	mutex_unlock(&m->rm.lock);
	selftest_task_join(worker, &worker_result);
	check(worker_result == 0 && race.result == EIO && m->sends == sends,
		"a caller queued behind RESET_FAILED sends no RPC");
	{
		model *boot_m = new_model(FAULT_NONE);
		void *boot_vm = NULL, *boot_cpu = NULL;
		struct rm_lock_race boot_race;
		task *boot_worker = NULL;
		int boot_worker_result = EINPROGRESS;
		unsigned int boot_sends, boot_starts;

		if (!check(!!boot_m, "allocate RESET_FAILED boot lock race model"))
			goto boot_done;
		result = prepare(boot_m, &boot_vm, &boot_cpu, false, FAULT_BYTES);
		if (!check(!result, "start a VM before the RESET_FAILED boot race"))
			goto boot_done;
		if (!check(!gh_engine_ops.halt_vm(boot_vm) &&
				!gh_engine_ops.reset_vm(boot_vm),
				"reset a VM before the RESET_FAILED boot race"))
			goto boot_done;
		boot_sends = boot_m->sends;
		boot_starts = boot_m->starts;
		boot_race = (struct rm_lock_race){
			.vm = boot_vm,
			.result = EINPROGRESS,
			.boot = true,
			.boot_args = {
				.address = 0x40000000,
				.entry = 0x40000000,
				.dtb_offset = 0x10000,
				.dtb_size = 16384,
				.lend = false,
			},
		};
		completion_init(&boot_race.entered, "gunyah-rm-boot-lock-race");
		if (!check(!mutex_lock(&boot_m->rm.lock),
				"hold the RM lock before the racing boot caller"))
			goto boot_done;
		boot_worker = task_create_kernel_ex("gunyah-rm-boot-lock-race",
			rm_lock_race_worker, &boot_race, TASK_PRIORITY_DEFAULT, false);
		if (!check(boot_worker && !task_start(boot_worker),
				"start the boot caller blocked on the RM lock")) {
			mutex_unlock(&boot_m->rm.lock);
			if (boot_worker)
				task_free(boot_worker);
			boot_worker = NULL;
			goto boot_done;
		}
		check(!selftest_wait_completion(&boot_race.entered),
			"boot caller starts the RM lock race");
		selftest_wait_while(!rm_lock_waiter_present(boot_m))
			task_yield();
		check(rm_lock_waiter_present(boot_m),
			"boot caller is queued on the RM lock after the early check");
		notification(boot_m, GH_VM_RESET_FAILED);
		check(!gh_rm_poll(&boot_m->rm) && boot_m->rm.vms &&
			boot_m->rm.vms->status == GH_VM_RESET_FAILED,
			"boot race publishes RESET_FAILED while the caller waits");
		mutex_unlock(&boot_m->rm.lock);
		selftest_task_join(boot_worker, &boot_worker_result);
		check(boot_worker_result == 0 && boot_race.result == EIO &&
			boot_m->sends == boot_sends && boot_m->starts == boot_starts &&
			boot_m->rm.vms->status == GH_VM_RESET_FAILED,
			"boot caller queued behind RESET_FAILED sends no START or RM RPC");
boot_done:
		if (boot_cpu)
			gh_engine_ops.destroy_vcpu(boot_cpu);
		if (boot_vm)
			gh_engine_ops.destroy_vm(boot_vm);
		if (boot_m && boot_m->host.refs)
			retain(boot_m);
		else if (boot_m)
			free(boot_m);
	}
	{
		model *ready_m = new_model(FAULT_NONE);
		void *ready_vm = NULL, *ready_cpu = NULL;

		if (!check(!!ready_m, "allocate RESET_FAILED READY wait model"))
			goto ready_done;
		ready_m->reset_failed_ready = true;
		result = prepare(ready_m, &ready_vm, &ready_cpu, false, FAULT_BYTES);
		check(result == EIO && ready_vm && ready_m->rm.vms &&
			ready_m->rm.vms->status == GH_VM_RESET_FAILED &&
			!ready_m->rm.vms->uncertain && !ready_m->rm.poisoned,
			"RESET_FAILED during INIT/READY wait returns EIO without poisoning RM");
ready_done:
		if (ready_cpu)
			gh_engine_ops.destroy_vcpu(ready_cpu);
		if (ready_vm)
			gh_engine_ops.destroy_vm(ready_vm);
		if (ready_m && ready_m->host.refs)
			retain(ready_m);
		else if (ready_m)
			free(ready_m);
	}
	{
		model *exit_m = new_model(FAULT_NONE);
		void *exit_vm = NULL, *exit_cpu = NULL;

		if (!check(!!exit_m, "allocate RESET_FAILED EXITED wait model"))
			goto exit_done;
		result = prepare(exit_m, &exit_vm, &exit_cpu, false, FAULT_BYTES);
		if (!check(!result, "start a VM before the RESET_FAILED EXITED wait"))
			goto exit_done;
		exit_m->reset_failed_exit = true;
		result = gh_engine_ops.halt_vm(exit_vm);
		check(result == EIO && exit_m->rm.vms &&
			exit_m->rm.vms->status == GH_VM_RESET_FAILED &&
			!exit_m->rm.vms->uncertain && !exit_m->rm.poisoned,
			"RESET_FAILED during STOP/EXITED wait returns EIO without poisoning RM");
exit_done:
		if (exit_cpu)
			gh_engine_ops.destroy_vcpu(exit_cpu);
		if (exit_vm)
			gh_engine_ops.destroy_vm(exit_vm);
		if (exit_m && exit_m->host.refs)
			retain(exit_m);
		else if (exit_m)
			free(exit_m);
	}
done:
	if (cpu)
		gh_engine_ops.destroy_vcpu(cpu);
	if (vm)
		gh_engine_ops.destroy_vm(vm);
	if (m->host.refs)
		retain(m);
	else
		free(m);
}

static void reset_failed_share(void)
{
	model *m = new_model(FAULT_NONE);
	void *vm = NULL, *cpu = NULL;
	virt_boot boot = {
		.address = 0x40000000,
		.entry = 0x40000000,
		.dtb_offset = 0x10000,
		.dtb_size = 16384,
		.lend = false,
	};
	int result;
	unsigned restores;

	if (!check(!!m, "allocate RESET_FAILED share model"))
		return;
	result = prepare(m, &vm, &cpu, false, FAULT_BYTES);
	if (!check(!result, "start a VM before the RESET_FAILED share race"))
		goto done;
	if (!check(!gh_engine_ops.halt_vm(vm) && !gh_engine_ops.reset_vm(vm),
			"reset a VM before the RESET_FAILED share race"))
		goto done;
	restores = m->restored;
	m->reset_failed_share = true;
	result = gh_engine_ops.boot(vm, &boot);
	check(result == EIO && m->restored == restores && gh_vm_owned_memory(vm) == FAULT_BYTES &&
		m->rm.vms && m->rm.vms->status == GH_VM_RESET_FAILED,
		"RESET_FAILED during share preserves backing without SCM restore");
	notification(m, GH_VM_READY);
	check(!gh_rm_poll(&m->rm) && m->rm.vms &&
		m->rm.vms->status == GH_VM_RESET_FAILED,
		"a later VM status cannot clear RESET_FAILED");
done:
	if (cpu)
		gh_engine_ops.destroy_vcpu(cpu);
	if (vm)
		gh_engine_ops.destroy_vm(vm);
	if (m->host.refs)
		retain(m);
	else
		free(m);
}

static void reset_failed_assign(void)
{
	model *m = new_model(FAULT_NONE);
	void *vm = NULL, *cpu = NULL;
	virt_boot boot = {
		.address = 0x40000000,
		.entry = 0x40000000,
		.dtb_offset = 0x10000,
		.dtb_size = 16384,
		.lend = false,
	};
	int result;
	unsigned int assigned;

	if (!check(!!m, "allocate RESET_FAILED pre-assign model"))
		return;
	result = prepare(m, &vm, &cpu, false, FAULT_BYTES);
	if (!check(!result, "start a VM before the RESET_FAILED pre-assign race"))
		goto done;
	if (!check(!gh_engine_ops.halt_vm(vm) && !gh_engine_ops.reset_vm(vm),
			"reset a VM before the RESET_FAILED pre-assign race"))
		goto done;
	assigned = m->assigned;
	m->reset_failed_assign = true;
	result = gh_engine_ops.boot(vm, &boot);
	check(result == EIO && !m->assign_after_reset && m->assigned > assigned && m->rm.vms &&
		m->rm.vms->status == GH_VM_RESET_FAILED,
		"RESET_FAILED is ordered after an in-flight SCM assign");
done:
	if (cpu)
		gh_engine_ops.destroy_vcpu(cpu);
	if (vm)
		gh_engine_ops.destroy_vm(vm);
	if (m->host.refs)
		retain(m);
	else
		free(m);
}

static void async_failures(void){
	static const enum fault faults[]={
		FAULT_INIT_ASYNC,FAULT_INIT_ASYNC_EARLY,FAULT_READY_LOST,FAULT_CONTEXT_STATE,FAULT_START_STATE,
	};
	for(unsigned mode=0;mode<2;mode++)for(unsigned i=0;i<ARRAY_SIZE(faults);i++){
		model*m=new_model(faults[i]);
		if(!check(!!m,"allocate asynchronous VM status model"))return;
		m->host.extents=mode;
		void*vm=NULL,*cpu=NULL;
		int result=prepare(m,&vm,&cpu,true,FAULT_BYTES);
		if(faults[i]==FAULT_READY_LOST){
			check(result==ETIMEDOUT&&m->rm.poisoned&&!m->resources&&!m->contexts&&!m->starts,
				"INIT acknowledgment without READY cannot configure resources or START");
			check(gh_engine_ops.shutdown_vm(vm)==EIO&&!m->resets&&!m->reclaims&&m->active&&
				gh_vm_owned_memory(vm)==FAULT_BYTES,"missing READY quarantines the VM and backing without cleanup RPCs");
		}else{
			check(result==(faults[i]==FAULT_START_STATE?ENODEV:ENOEXEC)&&m->init_failed&&!m->rm.poisoned,
				"observed INIT_FAILED preserves the RM channel and returns a known boot failure");
			check(m->starts==(faults[i]==FAULT_START_STATE)&&
				m->contexts==(faults[i]==FAULT_CONTEXT_STATE?1U:faults[i]==FAULT_START_STATE?2U:0U),
				"INIT_FAILED stops subsequent context and START requests");
			check(!gh_engine_ops.shutdown_vm(vm)&&m->reclaims==1&&m->resets==1&&!m->active&&
				!m->irq.active&&!gh_vm_owned_memory(vm),"INIT_FAILED confirms RESET before classic reclaim and deallocation");
			check(!m->unmapped&&!m->donated&&m->restored==m->assigned,
				"RM releases failed-START mappings at RESET before returning the classic parcel");
		}
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		check(!m->violation,"asynchronous state handling preserves the ownership and notification contract");
		if(m->host.refs)retain(m);else free(m);
	}
	static const enum fault cleanup[]={FAULT_RECLAIM,FAULT_RESTORE,FAULT_INIT_RESET};
	for(unsigned i=0;i<ARRAY_SIZE(cleanup);i++){
		model*m=new_model(FAULT_START_STATE);
		if(!check(!!m,"allocate failed-START cleanup fault model"))return;
		m->host.extents=true;
		void*vm=NULL,*cpu=NULL;
		check(prepare(m,&vm,&cpu,true,FAULT_BYTES)==ENODEV,"reproduce READY then INIT_FAILED during START");
		m->fault=cleanup[i];
		check(gh_engine_ops.shutdown_vm(vm)!=0&&gh_vm_owned_memory(vm)==FAULT_BYTES&&m->active,
			"uncertain INIT_FAILED cleanup retains its VM and backing");
		check(!m->unmapped&&!m->donated&&m->resets==1&&m->reclaims==(cleanup[i]==FAULT_INIT_RESET?0U:1U),
			"RESET completes before reclaim or SCM return and no extent ownership is guessed");
		if(cpu)gh_engine_ops.destroy_vcpu(cpu);
		if(vm)gh_engine_ops.destroy_vm(vm);
		check(!m->violation,"failed-START cleanup faults never advance past an uncertain operation");
		if(m->host.refs)retain(m);else free(m);
	}
}

static void reboot_vm(bool dynamic){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate a reusable VM lifecycle model"))return;
	m->host.extents=dynamic;
	void*vm=NULL,*cpu=NULL;
	void*tree=malloc(16384);
	int result=tree?prepare(m,&vm,&cpu,true,2*1024*1024):ENOMEM;
	if(!check(!result,"start the first lifecycle with a retained vCPU"))goto done;
	gh_engine_ops.stop(cpu);
	virt_exit exit={0};
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_CANCELLED,"individual cancellation prevents proxy reentry");
	result=gh_engine_ops.halt_vm(vm);
	if(!result)result=gh_engine_ops.reset_vm(vm);
	if(!result)result=gh_engine_ops.reclaim_memory(vm);
	if(!check(!result&&m->resets==1&&m->active&&!m->irq.active,"reset and reclaim retain the allocated VM for another boot"))goto done;
	m->assigned=m->restored=m->unmapped=m->donated=0;
	m->assigned_bytes=0;
	result=gh_engine_ops.alloc_memory(vm,2*1024*1024);
	if(!result)result=aux_virt_guest_fdt(tree,16384,0x40000000,2*1024*1024,1);
	if(!result)result=gh_engine_ops.copy_memory(vm,0x10000,tree,16384,true);
	virt_boot boot={.address=0x40000000,.entry=0x40000000,.dtb_offset=0x10000,.dtb_size=16384,.lend=true};
	if(!result)result=gh_engine_ops.boot(vm,&boot);
	check(!result,"an acknowledged RESET cannot reject the next INIT as a stale terminal state");
	if(!result){
		check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_MMIO_DATA,"reset clears cancellation on the retained vCPU");
		check(!gh_engine_ops.complete_mmio(cpu,0,false),"the second lifecycle completes MMIO using fresh resources");
	}
done:
	free(tree);
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	check(!m->host.refs&&!m->violation,"both VM lifecycles release resources in ownership order");
	if(m->host.refs)retain(m);else free(m);
}

static void listener(void*data){(*(unsigned*)data)++;}
typedef struct reentrant_listener{
	file*counter;
	uint64_t value;
	int result;
}reentrant_listener;

static void listener_reenter(void*data){
	reentrant_listener*watch=data;
	watch->result=eventfd_take(watch->counter,&watch->value);
}

typedef struct parked_cpu{
	void*cpu;
	virt_exit exit;
}parked_cpu;

static int parked_run(void*data){
	parked_cpu*worker=data;
	return gh_engine_ops.run(worker->cpu,0,&worker->exit);
}

static void cancellation(void){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate a proxy cancellation model"))return;
	void*vm=NULL,*cpu=NULL;
	int result=prepare(m,&vm,&cpu,false,2*1024*1024);
	if(!check(!result,"prepare a proxy VM for concurrent cancellation"))goto done;
	m->park=true;
	parked_cpu worker={.cpu=cpu};
	task*child=task_create_kernel_ex("gunyah-cancel",parked_run,&worker,TASK_PRIORITY_DEFAULT,false);
	if(child&&task_start(child)){task_free(child);child=NULL;}
	if(!check(!!child,"start a proxy run worker"))goto done;
	check(!selftest_wait_completion(&m->entered),"proxy run reaches its sleeping exit before cancellation");
	gh_engine_ops.stop(cpu);
	int code=-1;
	selftest_task_join(child,&code);
	check(!code&&worker.exit.reason==VIRT_EXIT_WFI,"cancellation wakes and joins the outstanding proxy wait");
	virt_exit exit={0};
	check(!gh_engine_ops.run(cpu,0,&exit)&&exit.reason==VIRT_EXIT_CANCELLED&&m->runs==1,"cancellation prevents another hypervisor run after the worker joins");
	gh_engine_ops.destroy_vcpu(cpu);
	cpu=NULL;
	check(m->irq.handler(m->irq.irq,m->irq.arg),"late wake IRQ remains valid after the cancelled vCPU closes");
done:
	if(cpu)gh_engine_ops.destroy_vcpu(cpu);
	if(vm)gh_engine_ops.destroy_vm(vm);
	check(!m->host.refs&&!m->violation,"cancelled lifecycle retires IRQs before releasing its owner");
	if(m->host.refs)retain(m);else free(m);
}

static void boot_bounds(void){
	model*m=new_model(FAULT_NONE);
	if(!check(!!m,"allocate an independent boot validation model"))return;
	void*vm=NULL;
	void*tree=malloc(16384);
	int result=tree?gh_vm_create_host(&m->host,40,&vm):ENOMEM;
	if(!result)result=gh_engine_ops.alloc_memory(vm,2*1024*1024);
	if(!check(!result,"prepare dedicated memory without transferring ownership"))goto done;
	result=aux_virt_guest_fdt(tree,16384,UINT64_C(1)<<40,2*1024*1024,1);
	if(!result)result=gh_engine_ops.copy_memory(vm,0x10000,tree,16384,true);
	virt_boot boot={.address=UINT64_C(1)<<40,.entry=UINT64_C(1)<<40,.dtb_offset=0x10000,.dtb_size=16384};
	check(!result&&gh_engine_ops.boot(vm,&boot)==EINVAL&&!m->assigned,"boot addresses must fit the VM's requested IPA width before SCM assignment");
	result=aux_virt_guest_fdt(tree,16384,0x40000000,2*1024*1024,1);
	int node=of_path_offset(tree,"/gunyah-vm-config/vcpus");
	if(!result)result=fdt_setprop_string(tree,node,"affinity","self");
	if(!result)result=gh_engine_ops.copy_memory(vm,0x10000,tree,16384,true);
	boot.address=boot.entry=0x40000000;
	check(!result&&gh_engine_ops.boot(vm,&boot)==ENOTSUP&&!m->assigned,"autonomous scheduling cannot be enabled through the proxy-run interface");
done:
	free(tree);
	if(vm)gh_engine_ops.destroy_vm(vm);
	if(m->host.refs)retain(m);else free(m);
}

static void fdt_padding(void){
	uint8_t*tree=malloc(16384);
	if(!check(!!tree,"allocate an expanded guest DTB buffer"))return;
	memset(tree,0xa5,16384);
	int result=aux_virt_guest_fdt(tree,16384,0x40000000,2*1024*1024,1);
	check(!result&&!fdt_check_full(tree,16384),"build a complete proxy VM configuration DTB");
	bool clear=!result;
	if(!result)for(unsigned i=fdt_totalsize(tree);i<16384;i++)if(tree[i])clear=false;
	check(clear,"unused DTB capacity cannot disclose host heap contents");
	free(tree);
}

static void event_counters(void){
	file*counter=eventfd_file_new(0);
	if(!check(!!counter,"create a kernel-held event counter"))return;
	unsigned wakes=0;
	eventfd_listener watch={.notify=listener,.data=&wakes};
	file*held=file_ref(counter);
	check(!eventfd_subscribe(held,&watch),"subscribe with a retained file description");
	file_unref(counter);
	uint64_t value=0;
	check(!eventfd_signal(held,3)&&wakes==1&&!eventfd_take(held,&value)&&value==3,"closing the original reference preserves delivery and counter consumption");
	eventfd_unsubscribe(held,&watch);
	check(!eventfd_signal(held,1)&&wakes==1,"deassignment prevents later listener callbacks");
	check(!eventfd_subscribe(held,&watch)&&wakes==2,"reattachment wakes for an already pending counter");
	check(eventfd_subscribe(held,&watch)==EBUSY&&wakes==2,"duplicate subscription cannot publish the same listener twice");
	eventfd_unsubscribe(held,&watch);
	eventfd_take(held,&value);
	check(!eventfd_signal(held,UINT64_MAX-1)&&eventfd_signal(held,1)==EAGAIN,"counter overflow reports failure without consuming an event");
	check(!eventfd_take(held,&value)&&value==UINT64_MAX-1,"overflow preserves the complete prior counter value");
	reentrant_listener reentrant={.counter=held};
	eventfd_listener nested={.notify=listener_reenter,.data=&reentrant};
	reentrant.result=EBUSY;
	check(!eventfd_subscribe(held,&nested)&&!eventfd_signal(held,7)&&!reentrant.result&&reentrant.value==7&&
		eventfd_take(held,&value)==EAGAIN,"listener callbacks run outside the counter lock and cannot deadlock a reentrant take");
	eventfd_unsubscribe(held,&nested);
	file_unref(held);
}

static void teardown_quarantine(void){
	if(!fdt_address||fdt_node_check_compatible(fdt_address,0,"linux,dummy-virt"))return;
	model*m=new_model(FAULT_DEALLOC);
	if(!check(!!m,"allocate a final teardown fault model"))return;
	int result=gh_host_test_install(&m->host);
	if(result){free(m);return;}
	retain(m);
	unsigned pending=virt_vm_quarantine_count();
	virt_vm*vm=virt_vm_create(VIRT_ENGINE_GUNYAH_UPSTREAM,40);
	result=vm?virt_vm_alloc_memory(vm,FAULT_BYTES):ENOMEM;
	if(!check(!result,"create a core VM for close-after-failed-teardown")){
		if(vm)virt_vm_unref(vm);
		if(!model_requested)gh_host_test_remove(&m->host);
		return;
	}
	virt_vm_unref(vm);
	check(virt_vm_quarantine_count()==pending+1&&m->rm.vms,
		"a failed final teardown retains one visible owner record");
	m->fault=FAULT_NONE;
	check(!virt_vm_retry_quarantine()&&virt_vm_quarantine_count()==pending&&!m->rm.vms,
		"retrying after a lost teardown reply releases the quarantine after confirmation");
	m->host.extents=model_requested;
	if(model_requested){
		m->demo=true;
		/* The external VMM opens a new RM session on this model; traffic
		 * the fault tests deliberately left unanswered belongs to them. */
		uintn_t flags=spinlock_lock_irqsave(&m->queue_lock);
		m->head=m->tail=0;
		spinlock_unlock_irqrestore(&m->queue_lock,flags);
		m->dtb_offset=AUX_VIRT_TINY_DTB_OFFSET;m->dtb_size=AUX_VIRT_TINY_DTB_SIZE;
		log_debug("QEMU Gunyah logic model enabled; no hypervisor guest executes");
	}else check(!gh_host_test_remove(&m->host),"remove the temporary host after quarantine coverage");
}

static int selftest(void){
	passed=failed=0;
	check(gh_hyp_error(UINT64_MAX)==ENOTSUP&&gh_hyp_error(UINT32_MAX)==ENOTSUP&&
		gh_hyp_error(UINT64_C(0x100000000))==EPROTO,"hypercall errors accept valid sign extension and reject unknown upper bits");
	success(false,false,false);
	success(true,false,false);
	success(false,true,false);
	success(true,true,false);
	success(false,true,true);
	image_layout(false);
	image_layout(true);
	system_off_reset();
	release_note_failures();
	terminal_races();
	failures();
	classic_failures();
	paged_resources();
	reclaim_refusal();
	irq_ownership();
	legacy_ready();
	legacy_failures();
	init_failures();
	reset_failed_teardown();
	reset_failed_lock_race();
	reset_failed_share();
	reset_failed_assign();
	async_failures();
	reboot_vm(false);
	reboot_vm(true);
	cancellation();
	event_counters();
	fdt_padding();
	boot_bounds();
	teardown_quarantine();
	if(model_requested&&failed)return EIO;
	log_info("Gunyah backend self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(gunyah_backend,"gunyah-backend","Gunyah lifecycle, MMIO and ownership fault injection",selftest,SELFTEST_DEFAULT);
