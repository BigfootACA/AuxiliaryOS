/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/a6xx.h"
#include"../../drivers/gpu/adreno/paint.h"
#include"../../drivers/gpu/adreno/paint-cases.h"
#include<kernel/mm/fault.h>
#include<kernel/soc/dma-buffer.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>

typedef struct model{
	adreno_exec exec;
	adreno_exec_config cfg;
	device dma;
	fdt tree;
	uint64_t tree_data[128];
	unsigned nc_allocations;
	uint32_t*regs,pdc[0x1600],seq[1024];
	unsigned power,commands,bad,blits,ack_mode,secure_calls,cp_starts,gmu_starts,gpu_oobs;
	unsigned zap_loads,zap_resumes,zap_stops;
	unsigned snapshots;
	unsigned fault_selects;
	unsigned report_reads,report_writes;
	unsigned whereamis,rptr_reads;
	adreno_reg hwcg_writes[128];
	unsigned hwcg_count;
	unsigned drop_wptr;
	unsigned dcvs_requests;
	unsigned dcvs_phase,dcvs_polls,dcvs_aborts,dcvs_delay,dcvs_timeout_clears;
	uint64_t dcvs_ack_at;
	bool delay_dcvs,drop_dcvs,dcvs_pending,verify_dcvs;
	bool trace_hwcg;
	unsigned irq_mmio_after_latch;
	bool reporting,latch_on_read,monitor_irq;
	bool drop_snapshot,gx_off,secure_pending;
	bool reject_secure,reject_resume,allow_zap_stop,collapse_gx;
	adreno_mem copy_ib;
	gfx2d_op*copy;
	adreno_2d_op*pixel;
	adreno_paint_addresses copy_addresses;
	uint64_t copy_shader;
	uint32_t copy_params[16];
	unsigned copy_dispatches,copy_invalidates;
	uint64_t time;
}model;
static unsigned passed,failed;
static bool check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return good;
}

static bool gen6_paint_packets(const uint32_t*words,unsigned count){
	unsigned dispatches=0;
	for(unsigned i=0;i<count;){
		uint32_t header=words[i++];
		unsigned type=header>>28,n=type==4U?header&127U:header&0x3fffU;
		if(n>count-i)return false;
		if(type==4U){if(!n)return false;}else if(type==7U){
			switch((header>>16)&127U){
			case AD_CP_EVENT:
				if(n==1U){
					if(words[i]!=0x31U&&words[i]!=0x3fU)return false;
				}else if(n!=4U||words[i]!=(4U|BIT(30)))return false;
				break;
			case AD_CP_WAIT_IDLE:if(n)return false;break;
			case 0x34U:if(n<3U)return false;break;
			case 0x65U:if(n!=1U||words[i]!=8U)return false;break;
			case 0x33U:if(n!=4U||words[i])return false;dispatches++;break;
			default:return false;
			}
		}else return false;
		i+=n;
	}
	return dispatches!=0;
}

static bool catalog_paint(const adreno_info*info){
	unsigned isa=info->backend->paint_isa;
	size_t size=adreno_paint_library_size(isa);
	uint32_t offsets[GFX2D_OP_COUNT],*words=malloc(ADRENO_PAINT_WORDS*4U);
	uint8_t*code=malloc(size),*pixels=malloc(8192U);
	bool valid=size&&code&&words&&pixels;
	if(!valid)goto out;
	adreno_paint_library_copy(isa,code,offsets);
	gfx_bo bo={.cpu=pixels,.width=16,.height=16,.stride=128,.size=4096,.writable=true},source=bo;
	source.cpu=pixels+4096U;
	adreno_paint_addresses addresses={.source=0x74000000U,.destination=0x71000000U,
		.command=0x72000000U,.temporary=0x73000000U,.scratch=0x75000010U,.isa=isa};
	for(unsigned test=0;test<ARRAY_SIZE(paint_cases)&&valid;test++){
		const paint_case*spec=&paint_cases[test];
		gfx2d_op op={.dst=&bo};
		bo.format=spec->destination,source.format=spec->source;
		paint_case_init(spec,&op.cmd);
		if(paint_case_has_source(&op.cmd))op.src=&source;
		adreno_compute_state state={0};
		for(unsigned cached=0;cached<2U;cached++){
			unsigned count=0,offset=offsets[op.cmd.op];
			int error=adreno_paint_emit_cached(&op,0x3000000U+offset,&addresses,
				words,ADRENO_PAINT_WORDS,&count,&state);
			valid=!error&&count&&state.shader&&state.shader->isa==6U&&
				offset<=size&&state.shader->size<=size-offset&&
				!memcmp(code+offset,state.shader->code,state.shader->size)&&gen6_paint_packets(words,count);
			if(!valid){
				log_error("A630 catalog %#x paint %s cached %u error %d violates Gen6 packets",
					info->chipid,spec->name,cached,error);
				break;
			}
		}
	}
out:
	free(words);free(code);free(pixels);
	return valid;
}

static void catalog_packets(void){
	uint32_t rejected[]={0x70970001U,0x08000001U};
	check(!gen6_paint_packets(rejected,ARRAY_SIZE(rejected)),"reject the captured newer-generation thread-control packet");
	for(unsigned revision=1;revision<=2U;revision++){
		const adreno_info*info=adreno_info_lookup(0x06030000U|revision);
		check(info&&info->iova_reserved_low==0x1000000U,"reserve the low 16 MiB for both A630 revisions");
		if(check(info&&info->backend&&info->backend->paint&&info->backend->paint_isa==6U,
			"A630 catalog revisions select Gen6 shader metadata"))
			check(catalog_paint(info),"catalog-selected A630 paint libraries emit only Gen6 packets when cold or cached");
	}
}
static int power(void*context,bool on){
	model*m=context;
	m->power=on;
	if(!on&&m->collapse_gx)memzero(m->regs,0x10000U*sizeof(*m->regs));
	if(on)m->regs[AD_CP_RPTR]=0U;
	return 0;
}
static int noop(void*context){(void)context;return 0;}
static int secure(void*context){
	model*m=context;
	if(!m->power||!m->exec.firmware_started||!m->exec.oob||
		m->gmu_starts!=m->gpu_oobs||m->regs[A6_GMU_POWER]&BIT(6)){
		m->bad++;return EHOSTDOWN;
	}
	m->secure_calls++;
	if(m->reject_secure)return EACCES;
	m->secure_pending=true;
	return 0;
}
static int zap(void*context,bool on){
	model*m=context;
	if(!on){
		m->zap_stops++;
		if(!m->allow_zap_stop){m->bad++;return EPERM;}
		return 0;
	}
	if(m->exec.zap_on){m->zap_resumes++;return m->reject_resume?EIO:0;}
	m->zap_loads++;
	return 0;
}
static uint64_t now(void*context){return ((model*)context)->time;}
static void progress(void*context){
	model*m=context;
	m->time++;
	if(m->dcvs_pending&&!m->drop_dcvs&&m->time>=m->dcvs_ack_at){
		m->dcvs_pending=false;
		m->regs[AD_GMU_INTR_INFO]|=BIT(31);
	}
}
static void hfi(model*m){
	uint32_t request[192],response[4];
	unsigned count=0,id;
	adreno_hfi_queue*queue=&m->exec.hfi.queues[1];
	if(adreno_hfi_queue_read(&m->exec.hfi.queues[0],request,ARRAY_SIZE(request),&count)){
		m->bad++;return;
	}
	id=request[0]&255U;
	const unsigned ids[]={0U,1U,4U,3U,5U},sizes[]={5U,2U,43U,160U,1U};
	if(m->commands<ARRAY_SIZE(ids)){
		unsigned index=m->commands;
		if(id!=ids[index]||count!=sizes[index])m->bad++;
		if(!id&&(request[2]!=m->cfg.debug.iova||request[3]!=16384U||request[4]!=1U))m->bad++;
		if(id==4U&&(request[1]!=2U||request[2]!=2U||request[6]!=200000U||request[38]!=200000U))m->bad++;
	}
	m->commands++;
	if(m->ack_mode==3U)return;
	response[0]=(4U<<8)|((m->ack_mode==1U?1U:2U)<<16)|(m->ack_mode==5U?0U:126U);
	response[1]=(request[0]&0xfff000ffU)^(m->ack_mode==2U?1U:0U);
	response[2]=m->ack_mode==4U?1U:0U;
	response[3]=id==1U?request[1]:0x0e550e55U;
	for(unsigned i=0;i<ARRAY_SIZE(response);i++)
		queue->data[(queue->header->write_index+i)%queue->header->size]=response[i];
	queue->header->write_index=(queue->header->write_index+4U)%queue->header->size;
}
/* Validate CP state; pixel semantics are modeled without executing shader ISA. */
static bool copy_paint(model*m,const uint32_t*words,unsigned count){
	bool invalidated=false;
	if(!gen6_paint_packets(words,count))return false;
	for(unsigned at=0;at<count;){
		uint32_t header=words[at++];
		unsigned type=header>>28,n=type==4U?header&127U:header&0x3fffU;
		unsigned op=(header>>16)&127U,reg=(header>>8)&0x3ffffU;
		const uint32_t*data=words+at;
		if(type==4U){
			if(reg+n>0x10000U)return false;
			memcpy(m->regs+reg,data,n*4U);
		}else if(op==AD_CP_EVENT&&n==1U&&data[0]==0x31U){
			invalidated=true;m->copy_invalidates++;
		}else if(op==0x34U&&n==19U&&(data[0]&0xffffU)==BIT(14)){
			memcpy(m->copy_params,data+3U,sizeof(m->copy_params));
		}else if(op==0x33U){
			if(!invalidated||m->regs[0xe00U]!=1U||m->regs[0xae01U]!=1U||
				m->regs[0xb601U]!=1U||m->regs[0xe0bU]!=0x100000U||
				m->regs[0xe0dU]!=0x100000U+m->cfg.info->gmem-1U||
				!(m->regs[0xa9b0U]&BIT(20))||m->regs[0xb998U]!=0x2fcU||
				m->regs[0xb980U]||m->regs[0xa9bbU]!=0x100U||
				m->regs[0xa9b4U]!=(uint32_t)m->copy_shader||m->regs[0xa9b5U]||
				m->copy_params[0]!=m->copy_addresses.source||m->copy_params[1]||
				m->copy_params[2]!=m->copy_addresses.destination||m->copy_params[3]||
				m->copy_params[4]!=m->copy_addresses.command||m->copy_params[5]||
				m->copy_params[8]!=m->copy->src->stride||m->copy_params[9]!=m->copy->dst->stride||
				m->copy_params[10]||m->copy_params[11])return false;
			if(gfx2d_cpu_exec(m->copy))return false;
			m->copy_dispatches++,invalidated=false;
		}
		at+=n;
	}
	return true;
}

static void ring(model*m,uint32_t target){
	uint32_t*words=m->cfg.ring.cpu;
	unsigned ptr=m->regs[AD_CP_RPTR],size=m->cfg.ring.size/4U,budget=size;
	bool invalidated=false;
	while(ptr!=target&&budget--){
		uint32_t header=words[ptr];
		unsigned type=header>>28,count=type==4U?header&0x7fU:header&0x3fffU;
		unsigned op=(header>>16)&0x7fU,reg=(header>>8)&0x3ffffU;
		ptr=(ptr+1U)%size;
		if(count>(target+size-ptr)%size){m->bad++;break;}
		if(type==4U){
			if(reg+count>0xa0000U/4U){m->bad++;break;}
			for(unsigned i=0;i<count;i++)m->regs[reg+i]=words[(ptr+i)%size];
		}else if(type!=7U){m->bad++;break;}
		if(type==7U&&op==0x21U&&count==3U){
			reg=words[ptr];
			if(reg!=0x8e04U)m->bad++;
			else m->regs[reg]=(m->regs[reg]&words[(ptr+1U)%size])|words[(ptr+2U)%size];
		}
		if(type==7U&&op==0x3dU){
			uint64_t address=words[ptr]|((uint64_t)words[(ptr+1U)%size]<<32);
			if(count!=3U||address!=m->cfg.memstore.iova+ADRENO_CHECKPOINT_OFFSET)m->bad++;
			else *(uint32_t*)((uint8_t*)m->cfg.memstore.cpu+ADRENO_CHECKPOINT_OFFSET)=words[(ptr+2U)%size];
		}
		if(type==7U&&op==AD_CP_BLIT){
			if(m->regs[0x8e04U]!=0x05100000U||m->regs[0x8e07U]!=0x10000000U||
				m->regs[0x8400U]!=m->regs[0x8c00U]||m->regs[0xacc0U]!=0xf180U)m->bad++;
			m->blits++;
			if(m->pixel){
				const adreno_2d_op*pixel=m->pixel;
				if(!invalidated||m->regs[0x8c18U]!=pixel->dst.iova||m->regs[0x8c19U]||
					m->regs[0x8c1aU]!=pixel->dst.stride/64U||
					(pixel->opcode!=ADRENO_2D_FILL&&
					(m->regs[0xb4c2U]!=pixel->src.iova||m->regs[0xb4c3U]))||
					gfx2d_cpu_exec(m->copy))m->bad++;
				invalidated=false;
			}
		}
		if(type==7U&&op==AD_CP_EVENT&&count==1U&&words[ptr]==0x31U)invalidated=true;
		if(type==7U&&op==AD_CP_WHERE_AM_I){
			uint64_t address=words[ptr]|((uint64_t)words[(ptr+1U)%size]<<32);
			if(count!=2U||!m->exec.has_whereami||address!=m->cfg.memstore.iova+8U)m->bad++;
			else{
				*(uint32_t*)((uint8_t*)m->cfg.memstore.cpu+8U)=(ptr+count)%size;
				m->whereamis++;
			}
		}
		if(type==7U&&op==0x3fU&&m->copy){
			uint64_t address=words[ptr]|((uint64_t)words[(ptr+1U)%size]<<32);
			unsigned length=words[(ptr+2U)%size];
			if(count!=3U||address!=m->copy_ib.iova||length>m->copy_ib.size/4U||
				!copy_paint(m,m->copy_ib.cpu,length))m->bad++;
		}
		if(type==7U&&op==AD_CP_EVENT&&count==4U){
			uint64_t address=words[(ptr+1U)%size]|((uint64_t)words[(ptr+2U)%size]<<32);
			if(address==m->cfg.memstore.iova&&words[ptr]==(4U|BIT(31))){
				*(uint32_t*)m->cfg.memstore.cpu=words[(ptr+3U)%size];
				m->regs[0x201U]|=BIT(20);
			}else if(address!=m->cfg.memstore.iova+16U||
				((words[ptr]&255U)!=4U&&(words[ptr]&255U)!=0x1cU&&(words[ptr]&255U)!=0x1dU))m->bad++;
		}
		ptr=(ptr+count)%size;
	}
	if(!budget)m->bad++;
	m->regs[AD_CP_RPTR]=ptr;
}
static void read_register(void*context,uint32_t reg,uint32_t value){
	model*m=context;
	(void)reg;(void)value;
	if(m->verify_dcvs&&reg==AD_GMU_INTR_INFO&&m->dcvs_phase==4U){
		m->dcvs_polls++;
		if(value&BIT(31))m->dcvs_phase=5U;
	}
	if(m->verify_dcvs&&reg==0x1cbffU){
		if(m->dcvs_phase!=7U)m->bad++;
		m->dcvs_phase=0U;
	}
	if(reg==AD_CP_RPTR)m->rptr_reads++;
	if(m->monitor_irq&&m->exec.irq_error)m->irq_mmio_after_latch++;
	if(!m->reporting)return;
	m->report_reads++;
	if(m->latch_on_read)m->exec.irq_error=BIT(9);
}
static void written(void*context,uint32_t reg,uint32_t value){
	model*m=context;
	if(m->verify_dcvs){
		if(reg==AD_GMU_RESET&&value==1U&&m->dcvs_phase==4U){
			m->dcvs_aborts++,m->dcvs_phase=0U,m->dcvs_pending=false;
			m->regs[AD_GMU_INTR_INFO]&=~BIT(31);
		}else if(reg==0x1cbfcU){
			if(m->dcvs_phase||value!=0U)m->bad++;
			m->dcvs_phase=1U;
		}else if(reg==0x1cbfdU){
			if(m->dcvs_phase!=1U||(value>>28)!=3U||(value&0xffffU)>=m->cfg.gx_count)m->bad++;
			m->dcvs_phase=2U;
		}else if(reg==0x1cbfeU){
			if(m->dcvs_phase!=2U||value!=0xffU)m->bad++;
			m->dcvs_phase=3U;
		}else if(reg==AD_GMU_INTR_SET&&value==BIT(23)){
			if(m->dcvs_phase!=3U||(m->regs[AD_GMU_INTR_INFO]&BIT(31)))m->bad++;
			m->dcvs_phase=4U;
		}else if(reg==AD_GMU_INTR_CLR&&value==BIT(31)){
			if(m->dcvs_phase==4U&&m->drop_dcvs)m->dcvs_phase=8U;
			else{
				if(m->dcvs_phase!=5U||!(m->regs[AD_GMU_INTR_INFO]&BIT(31)))m->bad++;
				m->dcvs_phase=6U;
			}
		}else if(reg==AD_GMU_INTR_SET&&value==BIT(31)){
			if(m->dcvs_phase==8U){
				m->dcvs_timeout_clears++,m->dcvs_phase=0U,m->dcvs_pending=false;
			}else{
				if(m->dcvs_phase!=6U||(m->regs[AD_GMU_INTR_INFO]&BIT(31)))m->bad++;
				m->dcvs_phase=7U;
			}
		}
	}
	if(m->trace_hwcg&&(reg==0xaeU||reg==0x1a880U||
		(reg>=0xb0U&&reg<=0x12fU)||(reg>=0x23b09U&&reg<=0x23b0bU))){
		if(m->hwcg_count<ARRAY_SIZE(m->hwcg_writes))
			m->hwcg_writes[m->hwcg_count]=(adreno_reg){reg,value};
		m->hwcg_count++;
	}
	if(m->monitor_irq&&m->exec.irq_error)m->irq_mmio_after_latch++;
	if(m->reporting)m->report_writes++;
	if(reg==0x908U){
		if(value!=1U||m->exec.irq_error||!m->exec.power_on||m->exec.state!=ADRENO_EXEC_RUNNING)m->bad++;
		m->fault_selects++;
	}
	if(reg==A6_RBBM_INT_MASK&&!value&&m->exec.fault_count)
		m->regs[0x823U]=0xdeadbeefU;
	if(reg==0x902U&&value){
		uint64_t base=m->regs[0x900U]|((uint64_t)m->regs[0x901U]<<32);
		if(base<m->cfg.memstore.iova||base-m->cfg.memstore.iova>=m->cfg.memstore.size){m->bad++;return;}
		uint64_t*script=(void*)((uint8_t*)m->cfg.memstore.cpu+base-m->cfg.memstore.iova);
		unsigned selector=0U;
		m->snapshots++,m->regs[0x903U]=0U;
		if(m->drop_snapshot)return;
		for(unsigned i=0;i<192U&&script[i+1U];i+=2U){
			uint64_t command=script[i+1U];
			unsigned target=command>>44;
			if(command&BIT(21)){
				if(target!=0xd000U){m->bad++;return;}
				selector=script[i]>>8;
			}else{
				uint64_t address=script[i];
				if(address<m->cfg.memstore.iova||address-m->cfg.memstore.iova>m->cfg.memstore.size-4U){m->bad++;return;}
				if(target>=0xc800U&&target<0xc900U)target=target-0xc800U+(selector==0x20U?0xae00U:0xb600U);
				*(uint32_t*)((uint8_t*)m->cfg.memstore.cpu+address-m->cfg.memstore.iova)=m->regs[target];
			}
		}
		m->regs[0x903U]=BIT(1);
	}
	if(reg==A6_CP_SQE_CNTL&&value==1U){
		if(m->trace_hwcg&&m->cfg.hwcg&&
			((m->hwcg_count!=111U&&m->hwcg_count!=3U)||m->regs[0xaeU]!=0x8aa8aa02U))m->bad++;
		if(m->exec.has_whereami&&
			(m->regs[AD_CP_RPTR_ADDR]!=(uint32_t)(m->cfg.memstore.iova+8U)||
			m->regs[AD_CP_RPTR_ADDR+1U]!=(m->cfg.memstore.iova+8U)>>32||
			*(uint32_t*)((uint8_t*)m->cfg.memstore.cpu+8U)))m->bad++;
		m->cp_starts++;
	}
	if(reg==AD_GMU_RESET&&!value){
		m->secure_pending=false,m->gmu_starts++;
		if(m->regs[AD_GMU_ITCM]!=0x11223344U||m->regs[AD_GMU_ITCM+1U]!=0x55667788U)m->bad++;
		m->regs[AD_GMU_INIT_RESULT]=m->regs[AD_GMU_DTCM+0xff8U]?0x100U:0xbabefaceU;
	}
	if(reg==AD_GMU_HFI_INIT)m->regs[AD_GMU_HFI_STATUS]=value;
	if(reg==AD_GMU_INTR_SET){
		if(value==1U)hfi(m);
		if(value==BIT(16)){
			m->gpu_oobs++;
			m->regs[AD_GMU_INTR_INFO]|=BIT(24);
			if(m->gx_off)m->regs[A6_GMU_POWER]|=BIT(6);
			else m->regs[A6_GMU_POWER]&=~BIT(6);
		}
		if(value==BIT(22))m->regs[AD_GMU_INTR_INFO]|=BIT(30);
		if(value==BIT(23)){
			m->dcvs_requests++;
			if(m->delay_dcvs){
				if(m->regs[0x1cbfcU]!=0U)m->bad++;
				m->dcvs_pending=true,m->dcvs_ack_at=m->time+m->dcvs_delay;
			}else m->regs[AD_GMU_INTR_INFO]|=BIT(31);
		}
	}
	if(reg==0xf803U&&(!m->secure_pending||!m->exec.firmware_started||!m->exec.oob||
		!m->gmu_starts||m->gmu_starts!=m->gpu_oobs||m->regs[A6_GMU_POWER]&BIT(6)))m->bad++;
	if(reg==AD_GMU_INTR_CLR)m->regs[AD_GMU_INTR_INFO]&=~value;
	if(reg==A6_GMU_SPTP)m->regs[A6_GMU_POWER]=value==0x778000U?0x28U:0x2cU;
	if(reg==A6_GMU_BOOT&&value)m->regs[0x1f8ecU]=0xfU;
	if(reg==AD_GMU_RSCC_REQ){
		m->regs[AD_GMU_RSCC_ACK]=value;
		if(value==1U)m->regs[m->cfg.rscc+4U]=BIT(16);
	}
	if(reg==0x3080U)m->regs[0x3081U]=value;
	if(reg==0x37U)m->regs[0x201U]&=~value;
	if(reg==AD_CP_WPTR){
		if(m->dcvs_pending)m->bad++;
		if(m->drop_wptr){
			if(m->drop_wptr!=UINT32_MAX)m->drop_wptr--;
			m->regs[AD_GMU_FENCE_STATUS]|=BIT(0);
		}else{
			m->regs[AD_GMU_FENCE_STATUS]&=~BIT(0);
			ring(m,value);
		}
	}
}
static const adreno_exec_ops ops={.power=power,.secure_init=secure,.zap=zap,.reset=noop,
	.release=noop,.now=now,.progress=progress,.read=read_register,.written=written};
static int memory(model*m,adreno_mem*mem,size_t size){
	dma_buffer_view*view=NULL;
	int error=adreno_mem_alloc(&m->dma,mem,size);
	if(error)return error;
	error=dma_buffer_acquire(&m->dma,mem->cpu,mem->iova,size,&view);
	if(!error&&(!view->uncached||!mem->cpu_coherent||dma_is_coherent(&m->dma)))error=EIO;
	dma_buffer_put(view);
	if(!error)m->nc_allocations++;
	return error;
}
static int memory_free(adreno_mem*mem){
	if(!mem->cpu)return 0;
	int error=dma_free_coherent_checked(mem->dev,mem->size,mem->cpu,mem->iova);
	if(!error)*mem=(adreno_mem){0};
	return error;
}

static bool snapshot_test(model*m){
	const uint32_t regs[]={0xe00U,0xae01U,0xb601U,0xb604U,0xa9b0U};
	uint32_t values[ARRAY_SIZE(regs)]={0};
	adreno_mmio saved[3];
	memcpy(saved,m->cfg.mmio,sizeof(saved));
	if(adreno_exec_start(&m->exec))return false;
	/* Shader registers have no CPU mapping in this fixture. */
	m->cfg.mmio[0].size=0x10000U;
	m->cfg.mmio[1]=(adreno_mmio){.base=(void*)(m->regs+0x1f000U),.offset=0x7c000U,.size=0x6000U};
	m->cfg.mmio[2]=(adreno_mmio){0};
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)m->regs[regs[i]]=0x12340000U+i;
	*(uint32_t*)m->cfg.memstore.cpu=0xabcdefU;
	bool valid=!adreno_gen6_snapshot(&m->exec,regs,values,ARRAY_SIZE(regs))&&m->snapshots==1U&&
		*(uint32_t*)m->cfg.memstore.cpu==0xabcdefU&&!m->regs[0x902U];
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)valid=valid&&values[i]==0x12340000U+i;
	m->reporting=true,m->latch_on_read=true;
	adreno_gen6_fault_state(&m->exec);
	valid=valid&&!m->report_reads&&!m->report_writes&&!m->exec.irq_error;
	m->latch_on_read=false;
	m->exec.irq_error=BIT(9);
	m->cfg.mmio[0].base=NULL,m->cfg.mmio[1].base=NULL;
	valid=valid&&adreno_gen6_snapshot(&m->exec,regs,values,ARRAY_SIZE(regs))==EIO&&m->snapshots==1U;
	adreno_gen6_fault_state(&m->exec);
	valid=valid&&!m->report_reads&&!m->report_writes;
	m->reporting=false;
	m->cfg.mmio[0].base=(void*)m->regs;
	m->cfg.mmio[1].base=(void*)(m->regs+0x1f000U);
	m->exec.irq_error=0U;
	m->regs[A6_GMU_POWER]|=BIT(2);
	valid=valid&&adreno_gen6_snapshot(&m->exec,regs,values,ARRAY_SIZE(regs))==EHOSTDOWN&&m->snapshots==1U;
	m->regs[A6_GMU_POWER]&=~BIT(2);
	m->regs[A6_GMU_POWER]|=BIT(6);
	valid=valid&&adreno_gen6_snapshot(&m->exec,regs,values,ARRAY_SIZE(regs))==EHOSTDOWN&&m->snapshots==1U;
	m->regs[A6_GMU_POWER]&=~BIT(6);
	m->regs[0x213U]=BIT(24);
	valid=valid&&adreno_gen6_snapshot(&m->exec,regs,values,ARRAY_SIZE(regs))==EBUSY&&m->snapshots==1U;
	m->regs[0x213U]=0U,m->drop_snapshot=true;
	uint64_t before=m->time;
	valid=valid&&adreno_gen6_snapshot(&m->exec,regs,values,ARRAY_SIZE(regs))==ETIMEDOUT&&
		m->time-before==10U&&!m->regs[0x902U];
	m->drop_snapshot=false;
	memcpy(m->cfg.mmio,saved,sizeof(saved));
	m->regs[AD_GMU_AO_STATUS]=BIT(0);
	m->monitor_irq=true;
	valid=valid&&adreno_gen6_gmu_irq(&m->exec,false)&&m->exec.irq_error==EIO&&
		m->exec.fault_count==1U&&m->exec.fault_regs[0].reg==AD_GMU_AO_STATUS&&
		m->exec.fault_regs[0].value==BIT(0)&&
		!m->regs[A6_RBBM_INT_MASK]&&m->regs[AD_GMU_INTR_MASK]==UINT32_MAX&&
		m->regs[AD_GMU_AO_MASK]==UINT32_MAX;
	m->regs[AD_GMU_AO_STATUS]=BIT(3);
	valid=valid&&adreno_gen6_gmu_irq(&m->exec,false)&&m->exec.irq_error==EIO&&
		m->exec.fault_regs[0].value==BIT(0)&&!m->irq_mmio_after_latch;
	m->monitor_irq=false;
	m->regs[AD_GMU_AO_STATUS]=0U;
	valid=valid&&!adreno_exec_abort(&m->exec)&&!adreno_exec_start(&m->exec)&&
		!adreno_exec_stop(&m->exec)&&!m->bad;
	m->reporting=true;
	valid=valid&&!adreno_gen6_gmu_irq(&m->exec,false)&&!m->report_reads&&!m->report_writes;
	m->reporting=false;
	return valid;
}

static bool checkpoints(model*m){
	uint32_t*plain=malloc(256U*4U),*traced=malloc(256U*4U);
	adreno_2d_op op={.opcode=ADRENO_2D_COPY,.sx=1,.sy=2,.sw=23,.sh=13,
		.dx=7,.dy=4,.dw=23,.dh=13,.checkpoint=0x123400U,
		.src={.iova=0x200000U,.size=20480U,.width=80U,.height=48U,.stride=384U},
		.dst={.iova=0x205000U,.size=20480U,.width=80U,.height=48U,.stride=384U}};
	unsigned a=0,b=0,at=0,stage=0;
	bool valid=plain&&traced;
	if(!valid)goto out;
	m->cfg.checkpoints=false;
	valid=!adreno_gen6_2d_emit(&m->exec,&op,plain,256U,&a);
	m->cfg.checkpoints=true;
	valid=valid&&!adreno_gen6_2d_emit(&m->exec,&op,traced,256U,&b);
	for(unsigned i=0;i<b&&valid;){
		uint32_t header=traced[i];
		unsigned n=(header>>28)==4U?header&127U:header&0x3fffU;
		if(i+n>=b){valid=false;break;}
		if(header==adreno_pkt7(0x3dU,3U)){
			uint64_t address=traced[i+1U]|((uint64_t)traced[i+2U]<<32);
			valid=++stage<=5U&&address==m->cfg.memstore.iova+ADRENO_CHECKPOINT_OFFSET&&
				traced[i+3U]==(op.checkpoint|stage)&&i+4U<b&&
				traced[i+4U]==adreno_pkt7(0x12U,0U);
			if(stage==1U)valid=valid&&!at;
			if(stage==3U)valid=valid&&i+5U<b&&traced[i+5U]==adreno_pkt7(AD_CP_BLIT,1U);
			if(stage==4U)valid=valid&&at>=2U&&plain[at-2U]==adreno_pkt7(AD_CP_BLIT,1U);
			i+=5U;
		}else{
			valid=at+n<a&&!memcmp(plain+at,traced+i,(n+1U)*4U);
			at+=n+1U,i+=n+1U;
		}
	}
	valid=valid&&stage==5U&&at==a;
	if(valid)valid=!adreno_exec_blit_wait(&m->exec,&op,10U)&&!m->bad&&
		*(uint32_t*)((uint8_t*)m->cfg.memstore.cpu+ADRENO_CHECKPOINT_OFFSET)==(op.checkpoint|5U);
out:
	m->cfg.checkpoints=false;
	free(plain);free(traced);
	return valid;
}
static bool fault_capture(model*m){
	if(adreno_exec_start(&m->exec))return false;
	uint32_t ib_words[]={0x11223344U,0x55667788U};
	adreno_mem ib={.cpu=ib_words,.iova=0x200000U,.size=sizeof(ib_words)};
	m->exec.active_ib=&ib,m->exec.active_ib_words=ARRAY_SIZE(ib_words),m->exec.active_ib_buffers=1U;
	((uint32_t*)m->cfg.ring.cpu)[8192U-5U]=0x7abcdef0U;
	((uint32_t*)m->cfg.ring.cpu)[0]=0x12345678U;
	*(uint32_t*)m->cfg.memstore.cpu=0x1234U;
	*(uint32_t*)((uint8_t*)m->cfg.memstore.cpu+ADRENO_CHECKPOINT_OFFSET)=0x123405U;
	const uint32_t regs[]={0x823U,0x824U,0x821U,AD_CP_RPTR,
		0x928U,0x929U,0x92aU,0x92bU,0x92cU,0x92dU};
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)m->regs[regs[i]]=i?0x100U+i:1U;
	m->regs[AD_CP_RPTR]=3U;
	m->regs[0x909U]=0x70a18003U;
	m->regs[0x201U]=BIT(9);
	m->monitor_irq=true;
	bool valid=adreno_exec_irq(&m->exec)&&m->exec.irq_error==BIT(9)&&
		m->exec.fault_count==12U&&m->fault_selects==1U&&!m->bad&&
		m->exec.fault_regs[0].reg==0x201U&&m->exec.fault_regs[0].value==BIT(9)&&
		m->exec.fault_regs[11].reg==0x909U&&m->exec.fault_regs[11].value==0x70a18003U&&
		m->exec.fault_memstore==0x1234U&&m->exec.fault_checkpoint==0x123405U&&
		m->exec.fault_ring_count==16U&&
		m->exec.fault_ring[0]==0x7abcdef0U&&m->exec.fault_ring[5]==0x12345678U&&
		m->exec.fault_ib_count==2U&&
		m->exec.fault_ib_iova==ib.iova&&!memcmp(m->exec.fault_ib,ib_words,sizeof(ib_words));
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)
		valid=valid&&m->exec.fault_regs[i+1U].reg==regs[i]&&
			m->exec.fault_regs[i+1U].value==(i==3U?3U:i?0x100U+i:1U);
	m->regs[0x909U]=0U,m->regs[0x201U]=BIT(9);
	valid=valid&&!adreno_exec_irq(&m->exec)&&m->fault_selects==1U&&
		m->exec.fault_regs[11].value==0x70a18003U&&!m->irq_mmio_after_latch;
	m->monitor_irq=false;
	memset(ib_words,0,sizeof(ib_words));
	m->exec.active_ib=NULL;
	void*ring=m->cfg.ring.cpu,*memstore=m->cfg.memstore.cpu;
	m->cfg.ring.cpu=NULL,m->cfg.memstore.cpu=NULL;
	m->reporting=true;
	adreno_gen6_fault_state(&m->exec);
	valid=valid&&!m->report_reads&&!m->report_writes&&m->exec.fault_ib[0]==0x11223344U&&
		m->exec.fault_ib[1]==0x55667788U&&m->exec.fault_ring[0]==0x7abcdef0U;
	m->reporting=false;
	m->cfg.ring.cpu=ring,m->cfg.memstore.cpu=memstore;
	if(adreno_exec_abort(&m->exec)||!valid)return false;
	uint32_t*large=calloc(1025U,sizeof(uint32_t));
	if(!large)return false;
	ib=(adreno_mem){.cpu=large,.iova=0x200000U,.size=1025U*4U};
	large[1023]=0x87654321U,large[1024]=0xdeadbeefU;
	valid=!adreno_exec_start(&m->exec);
	if(valid){
		m->exec.active_ib=&ib,m->exec.active_ib_words=1025U,m->exec.active_ib_buffers=1U;
		m->regs[0x201U]=BIT(9);
		valid=adreno_exec_irq(&m->exec)&&m->exec.fault_ib_words==1025U&&
			m->exec.fault_ib_count==1024U&&m->exec.fault_ib[1023]==0x87654321U;
		m->exec.active_ib=NULL;
		valid=!adreno_exec_abort(&m->exec)&&valid;
	}
	free(large);
	return valid;
}
static bool hwcg_control(model*m){
	const adreno_info*original=m->cfg.info;
	adreno_info invalid=*original;
	adreno_hwcg_data short_data={.start=original->hwcg_data->start,.end=original->hwcg_data->start+4U};
	invalid.hwcg_data=&short_data;
	m->cfg.hwcg=true,m->cfg.info=&invalid;
	bool valid=adreno_exec_init(&m->exec,&m->cfg)==EINVAL&&!m->power;
	m->cfg.info=original;
	if(!valid)goto out;
	m->trace_hwcg=true,m->hwcg_count=0U,m->regs[0x1a880U]=0xa5U,m->regs[0xaeU]=0U;
	valid=!adreno_exec_start(&m->exec)&&!m->bad&&m->hwcg_count==111U&&
		m->hwcg_writes[0].reg==0x23b09U&&m->hwcg_writes[0].value==0x20202U&&
		m->hwcg_writes[1].reg==0x23b0aU&&m->hwcg_writes[1].value==0x10111U&&
		m->hwcg_writes[2].reg==0x23b0bU&&m->hwcg_writes[2].value==0x5555U&&
		m->hwcg_writes[3].reg==0x1a880U&&m->hwcg_writes[3].value==0xa4U&&
		m->hwcg_writes[109].reg==0x1a880U&&m->hwcg_writes[109].value==0xa5U&&
		m->hwcg_writes[110].reg==0xaeU&&m->hwcg_writes[110].value==0x8aa8aa02U;
	int length;
	const fdt32_t*values=fdt_getprop(original->hwcg_data->start,0,"register-values",&length);
	valid=valid&&values&&length==105*8;
	for(unsigned i=0;i<105U&&valid;i++)
		valid=m->hwcg_writes[i+4U].reg==fdt32_to_cpu(values[i*2U])&&
			m->hwcg_writes[i+4U].value==fdt32_to_cpu(values[i*2U+1U]);
	if(!valid)goto out;
	m->hwcg_count=0U;
	valid=!adreno_gen6_hwcg(&m->exec,true)&&m->hwcg_count==3U&&m->regs[0x1a880U]==0xa5U;
	m->hwcg_count=0U;
	valid=valid&&!adreno_gen6_hwcg(&m->exec,false)&&m->hwcg_count==111U&&
		!m->regs[0xaeU]&&!m->regs[0x23b09U]&&!m->regs[0x23b0aU]&&!m->regs[0x23b0bU]&&
		m->regs[0x1a880U]==0xa5U;
	for(unsigned i=0;i<105U&&valid;i++)valid=!m->regs[fdt32_to_cpu(values[i*2U])];
	m->trace_hwcg=false,m->collapse_gx=true;
	valid=valid&&!adreno_exec_stop(&m->exec)&&!m->regs[0xaeU];
	m->trace_hwcg=true,m->hwcg_count=0U;
	valid=valid&&!adreno_exec_start(&m->exec)&&!m->bad&&m->hwcg_count==111U&&
		m->regs[0xaeU]==0x8aa8aa02U&&m->regs[0x10bU]==0x22222222U;
out:
	m->trace_hwcg=false,m->cfg.hwcg=false,m->collapse_gx=false;
	if(m->exec.power_on&&adreno_exec_abort(&m->exec))valid=false;
	return valid;
}
static bool fenced_doorbell(model*m){
	adreno_mem ib={0};
	bool valid=!adreno_exec_start(&m->exec);
	unsigned retries=m->exec.wptr_retries,timeouts=m->exec.wptr_timeouts;
	uint32_t fence;
	m->drop_wptr=1U;
	valid=valid&&!adreno_exec_nop(&m->exec,&fence)&&
		!adreno_exec_wait(&m->exec,fence,10U)&&!adreno_exec_drain(&m->exec)&&
		m->exec.wptr_retries==retries+1U&&!m->bad;
	if(!valid)goto out;
	if(memory(m,&ib,4096U)){valid=false;goto out;}
	((uint32_t*)ib.cpu)[0]=adreno_pkt7(AD_CP_NOP,1U),((uint32_t*)ib.cpu)[1]=0U;
	m->drop_wptr=UINT32_MAX;
	valid=adreno_exec_indirect_wait(&m->exec,&ib,2U,10U)==ETIMEDOUT&&
		m->exec.wptr_timeouts==timeouts+1U&&m->exec.state==ADRENO_EXEC_STOPPED&&
		!m->exec.power_on&&!m->power&&!m->bad;
	m->drop_wptr=0U;
	valid=valid&&!adreno_exec_start(&m->exec)&&!adreno_exec_stop(&m->exec);
out:
	m->drop_wptr=0U;
	if(m->exec.power_on)(void)adreno_exec_abort(&m->exec);
	return !memory_free(&ib)&&valid;
}
static bool fixed_level(model*m){
	m->cfg.fixed_gx=m->cfg.gx_count;
	bool valid=adreno_exec_init(&m->exec,&m->cfg)==EINVAL&&!m->power;
	m->cfg.fixed_gx=1U;
	unsigned requests=m->dcvs_requests;
	valid=valid&&!adreno_exec_start(&m->exec)&&
		m->dcvs_requests==requests+1U;
	valid=valid&&!adreno_gmu_active(&m->exec,false)&&!adreno_gmu_active(&m->exec,true)&&
		m->dcvs_requests==requests+1U&&m->exec.active_gx==1U;
	valid=valid&&!adreno_exec_stop(&m->exec)&&!adreno_exec_start(&m->exec)&&
		m->dcvs_requests==requests+2U&&!m->bad;
	if(m->exec.power_on&&adreno_exec_abort(&m->exec))valid=false;
	m->cfg.fixed_gx=0U;
	return valid;
}
static bool dcvs_completion(model*m,bool timeout){
	adreno_mem ib={0};
	if(memory(m,&ib,4096U))return false;
	((uint32_t*)ib.cpu)[0]=adreno_pkt7(AD_CP_NOP,1U),((uint32_t*)ib.cpu)[1]=0U;
	m->delay_dcvs=true;m->dcvs_delay=2U;m->verify_dcvs=true;m->dcvs_phase=0U;
	m->dcvs_polls=0U;m->dcvs_aborts=0U;m->dcvs_timeout_clears=0U;
	uint64_t start=m->time;
	bool valid=!adreno_exec_start(&m->exec)&&m->time>=start+2U&&!m->dcvs_pending&&
		!m->dcvs_phase&&m->dcvs_polls>=3U&&!m->bad;
	start=m->time;
	valid=valid&&!adreno_exec_indirect_wait(&m->exec,&ib,2U,10U)&&
		m->time>=start+4U&&!m->dcvs_pending&&!m->dcvs_phase&&!m->bad;
	if(timeout){
		unsigned commands=m->commands,end=2U;
		uint32_t fence=UINT32_MAX;
		m->drop_dcvs=true;
		start=m->time;
		valid=valid&&adreno_exec_indirects_fenced(&m->exec,&ib,&end,1U,10U,NULL,&fence)==ETIMEDOUT&&
			!fence&&m->commands==commands&&!m->dcvs_phase&&!m->dcvs_pending&&m->dcvs_timeout_clears==1U&&
			!m->exec.power_on&&m->time-start>=1000U&&m->time-start<=1010U&&!m->bad;
	}else{
		m->dcvs_delay=25U;
		start=m->time;
		valid=valid&&!adreno_exec_indirect_wait(&m->exec,&ib,2U,10U)&&
			m->time-start>=50U&&!m->dcvs_pending&&!m->dcvs_phase&&!m->bad;
	}
	m->delay_dcvs=false,m->drop_dcvs=false,m->dcvs_pending=false,m->verify_dcvs=false;
	if(m->exec.power_on&&adreno_exec_abort(&m->exec))valid=false;
	return !memory_free(&ib)&&valid;
}
static bool copy_restart(model*m){
	adreno_mem ib={0};
	uint8_t*data=malloc(3U*4096U);
	bool valid=data&&memory(m,&ib,4096U)==0;
	if(!valid)goto out;
	gfx_bo src={.cpu=data,.size=4096,.width=16,.height=16,.stride=128,
		.format=FORMAT_BGRA8888},dst=src;
	dst.cpu=data+4096U,dst.writable=true;
	gfx2d_op op={.src=&src,.dst=&dst};
	paint_case_init(&paint_cases[1],&op.cmd);
	adreno_paint_addresses addresses={.source=0x74000000U,.destination=0x71000000U,
		.command=0x72000000U,.scratch=m->cfg.memstore.iova+16U,.isa=6U};
	m->collapse_gx=true,m->copy=&op,m->copy_ib=ib,m->copy_addresses=addresses;
	m->copy_shader=0x3000000U;
	for(unsigned cycle=0;cycle<=8U&&valid;cycle++){
		if(cycle){
			valid=!adreno_exec_stop(&m->exec)&&!m->regs[0xe00U]&&!m->regs[0xa9b0U];
			if(!valid)break;
		}
		if(!m->exec.power_on)valid=!adreno_exec_start(&m->exec);
		if(!valid)break;
		for(unsigned i=0;i<src.size;i++)data[i]=(i*37U+cycle*19U)&255U;
		memset(dst.cpu,0xa5,4096U);memset(data+8192U,0xa5,4096U);
		for(unsigned y=0;y<3U;y++)memcpy(data+8192U+(y+2U)*128U+4U,
			data+(y+3U)*128U+8U,16U);
		unsigned count=0,before=m->copy_dispatches;
		valid=!adreno_paint_emit(&op,0x3000000U,&addresses,ib.cpu,ib.size/4U,&count);
		if(valid&&cycle==3U){
			uint32_t*words=ib.cpu;
			bool rejected=false;
			for(unsigned at=0;at<count;){
				uint32_t header=words[at++];
				unsigned n=header>>28==4U?header&127U:header&0x3fffU;
				if(header>>28==7U&&((header>>16)&127U)==AD_CP_EVENT&&n==1U&&words[at]==0x31U){
					words[at]=0x3fU,rejected=!copy_paint(m,words,count),words[at]=0x31U;
					break;
				}
				at+=n;
			}
			valid=rejected&&m->copy_dispatches==before;
		}
		valid=valid&&!adreno_exec_indirect_wait(&m->exec,&ib,count,10U)&&
			!m->bad&&m->copy_dispatches==before+1U&&!memcmp(dst.cpu,data+8192U,4096U);
	}
	valid=valid&&m->copy_dispatches==9U&&m->copy_invalidates==9U;
	m->copy=NULL,m->copy_ib=(adreno_mem){0};
	(void)adreno_exec_stop(&m->exec);
	m->collapse_gx=false;
out:
	valid=!memory_free(&ib)&&valid;free(data);
	return valid;
}
static uint32_t stress_next(uint32_t*seed){
	*seed^=*seed<<13;*seed^=*seed>>17;*seed^=*seed<<5;
	return *seed;
}
static bool copy_stress(model*m){
	adreno_mem ib={0};
	uint8_t*data=malloc(3U*4096U);
	bool valid=data&&memory(m,&ib,4096U)==0;
	unsigned restarts=0,collapses=0,cached=0,native=0,recycled=0;
	if(!valid)goto out;
	gfx_bo src={.cpu=data,.size=4096,.width=16,.height=16,.stride=128,
		.format=FORMAT_BGRA8888},dst=src,reference=src;
	dst.cpu=data+4096U,dst.writable=true;
	reference=dst,reference.cpu=data+8192U;
	for(unsigned seed=1;seed<=4U&&valid;seed++){
		uint32_t random=0x63000000U|seed;
		adreno_compute_state state={0};
		for(unsigned step=0;step<128U&&valid;step++){
			uint32_t choice=stress_next(&random);
			if(!step||(choice&3U)==0U){
				m->collapse_gx=(choice&4U)!=0;
				valid=!adreno_exec_stop(&m->exec);
				if(m->collapse_gx)valid=valid&&!m->regs[0xe00U]&&!m->regs[0xa9b0U],collapses++;
				m->time+=(choice>>8)&31U;
				valid=valid&&!adreno_exec_start(&m->exec);
				state=(adreno_compute_state){0};restarts++;
			}
			if(!valid)break;
			if(choice&8U){
				uint32_t fence;
				valid=!adreno_exec_nop(&m->exec,&fence)&&!adreno_exec_wait(&m->exec,fence,10U);
			}
			if((choice&31U)==16U){
				adreno_mem old=ib;
				ib=(adreno_mem){0};
				valid=valid&&!memory(m,&ib,4096U);
				valid=!memory_free(&old)&&valid;recycled++;
			}
			if(!valid)break;
			for(unsigned i=0;i<src.size;i++)data[i]=stress_next(&random)&255U;
			memset(dst.cpu,choice>>24,4096U);memcpy(reference.cpu,dst.cpu,4096U);
			memset(ib.cpu,choice>>16,ib.size);
			bool pixel=(choice&16U)!=0,fill=pixel&&(choice&32U)!=0;
			src.format=dst.format=reference.format=pixel?FORMAT_RGBA8888:FORMAT_BGRA8888;
			gfx2d_op op={.src=fill?NULL:&src,.dst=&dst,.cmd={.op=fill?GFX2D_FILL:GFX2D_COPY,
				.from={(choice>>5)&7U,(choice>>8)&7U,1U+((choice>>11)&7U),1U+((choice>>14)&7U)},
				.to={(choice>>17)&7U,(choice>>20)&7U,0,0},.argb=random}};
			op.cmd.to.w=op.cmd.from.w,op.cmd.to.h=op.cmd.from.h;
			gfx2d_op expected=op;expected.dst=&reference;
			valid=!gfx2d_cpu_exec(&expected);
			m->copy=&op,m->copy_ib=ib;
			m->copy_addresses=(adreno_paint_addresses){
				.source=0x74000000U+((choice>>3)&15U)*4096U,
				.destination=0x71000000U+((choice>>7)&15U)*4096U,
				.command=0x72000000U+((choice>>11)&15U)*4096U,
				.scratch=m->cfg.memstore.iova+16U,.isa=6U};
			if(pixel){
				adreno_2d_op blit={.opcode=fill?ADRENO_2D_FILL:ADRENO_2D_COPY,
					.src={.iova=m->copy_addresses.source,.size=src.size,.width=16,.height=16,
						.stride=128,.format=ADRENO_2D_RGBA8888},
					.dst={.iova=m->copy_addresses.destination,.size=dst.size,.width=16,.height=16,
						.stride=128,.format=ADRENO_2D_RGBA8888},
					.sx=op.cmd.from.x,.sy=op.cmd.from.y,.sw=op.cmd.from.w,.sh=op.cmd.from.h,
					.dx=op.cmd.to.x,.dy=op.cmd.to.y,.dw=op.cmd.to.w,.dh=op.cmd.to.h,.argb=op.cmd.argb};
				m->pixel=&blit;
				valid=valid&&!adreno_exec_blit_wait(&m->exec,&blit,10U);
				m->pixel=NULL;state=(adreno_compute_state){0};native++;
			}else{
				unsigned count=0;
				if(choice&64U)state=(adreno_compute_state){0};
				m->copy_shader=0x3000000U;
				if(state.shader)cached++;
				valid=valid&&!adreno_paint_emit_cached(&op,m->copy_shader,&m->copy_addresses,
					ib.cpu,ib.size/4U,&count,&state)&&!adreno_exec_indirect_wait(&m->exec,&ib,count,10U);
			}
			valid=valid&&!m->bad&&!memcmp(dst.cpu,reference.cpu,dst.size);
			if(!valid)log_error("A630 reuse seed %u step %u choice %#x bad %u",seed,step,choice,m->bad);
			m->copy=NULL;
		}
	}
	valid=valid&&restarts&&collapses&&cached&&native&&recycled;
	log_debug("A630 reuse: 512 steps, %u restarts, %u GX losses, %u cached, %u native, %u recycled",
		restarts,collapses,cached,native,recycled);
out:
	m->copy=NULL,m->pixel=NULL,m->copy_ib=(adreno_mem){0};
	(void)adreno_exec_stop(&m->exec);m->collapse_gx=false;
	valid=!memory_free(&ib)&&valid;free(data);
	return valid;
}
static int raw_write(void*context,unsigned region,size_t offset,const void*data,size_t size){
	unsigned*writes=context;
	(void)region;(void)offset;(void)data;(void)size;(*writes)++;
	return 0;
}
static int cells(fdt tree,int node,const char*name,const uint32_t*values,unsigned count){
	fdt32_t data[8];
	if(count>ARRAY_SIZE(data))return -FDT_ERR_NOSPACE;
	for(unsigned i=0;i<count;i++)data[i]=cpu_to_fdt32(values[i]);
	return fdt_setprop(tree,node,name,data,count*4U);
}
static void bindings(void){
	fdt tree=malloc(4096U);
	int node,error=0;
	if(!check(tree!=NULL,"allocate A630 binding fixtures"))return;
	#define F(x) do{if((error=(x))<0)goto out;}while(0)
	#define C(name,...) do{const uint32_t data[]={__VA_ARGS__};F(cells(tree,node,name,data,ARRAY_SIZE(data)));}while(0)
	#define S(name,value) F(fdt_setprop(tree,node,name,value,sizeof(value)))
	F(fdt_create_empty_tree(tree,4096U));node=0;
	C("#address-cells",1U);C("#size-cells",1U);
	F(node=fdt_add_subnode(tree,0,"gmu@506a000"));
	S("compatible","qcom,adreno-gmu-630.2\0qcom,adreno-gmu");C("phandle",1U);
	C("reg",0x506a000U,0x30000U,0xb280000U,0x10000U,0xb480000U,0x10000U);
	S("reg-names","gmu\0gmu_pdc\0gmu_pdc_seq");
	F(node=fdt_add_subnode(tree,0,"gpu@5000000"));
	S("compatible","qcom,adreno-630.2\0qcom,adreno");
	C("reg",0x5000000U,0x40000U);S("reg-names","kgsl_3d0_reg_memory");C("qcom,gmu",1U);
	of_node gpu={.fdt=&tree,.node=node};
	adreno_dt_binding binding;
	check(!adreno_dt_parse(&gpu,&binding)&&!binding.downstream&&
		binding.info->chipid==0x06030002U&&binding.rscc.address==0x508d000U&&
		binding.pdc.address==0xb280000U&&binding.pdc_seq.address==0xb480000U,
		"resolve mainline SDM845 GMU, embedded RSC and separate PDC resources");
	S("compatible","qcom,kgsl-3d0");C("qcom,chipid",0x06030002U);
	F(fdt_delprop(tree,node,"qcom,gmu"));
	F(node=of_path_offset(tree,"/gmu@506a000"));S("compatible","qcom,gmu");
	gpu.node=of_path_offset(tree,"/gpu@5000000");
	check(!adreno_dt_parse(&gpu,&binding)&&binding.downstream&&
		binding.rscc.address==0x508d000U,"resolve legacy KGSL identity and common GMU resource names");
	S("reg-names","gmu\0missing\0gmu_pdc_seq");
	check(adreno_dt_parse(&gpu,&binding)==ENOENT,"reject missing PDC resources before MMIO access");
out:
	check(error>=0,"construct valid A630 binding fixtures");
	free(tree);
	#undef S
	#undef C
	#undef F
}
static bool sqe_protocol(model*m){
	const struct{uint32_t version,patch;bool whereami;}cases[]={
		{0x176U,0U,false},{0x180U,0U,false},{0x18fU,1U,false},
		{0x190U,0U,true},{0x207U,0U,true},{0x18aU,0U,false},{0x18aU,1U,true},
	};
	uint32_t original[3],payload[3]={0x18aU,0U,1U};
	memcpy(original,m->cfg.sqe.cpu,sizeof(original));
	bool valid=!adreno_gen6_sqe_has_whereami(NULL,sizeof(payload))&&
		!adreno_gen6_sqe_has_whereami(payload,0U)&&
		!adreno_gen6_sqe_has_whereami(payload,4U)&&
		!adreno_gen6_sqe_has_whereami(payload,11U)&&
		adreno_gen6_sqe_has_whereami(payload,sizeof(payload));
	for(unsigned c=0;c<ARRAY_SIZE(cases)&&valid;c++){
		payload[0]=0x016ee000U|cases[c].version,payload[2]=cases[c].patch;
		memcpy(m->cfg.sqe.cpu,payload,sizeof(payload));
		unsigned packets=m->whereamis;
		if(adreno_exec_start(&m->exec)){valid=false;break;}
		valid=m->exec.has_whereami==cases[c].whereami&&
			(m->whereamis!=packets)==cases[c].whereami&&
			(m->regs[AD_CP_RB_CNTL]&BIT(27));
		unsigned reads=m->rptr_reads,wrapped=0U;
		for(unsigned n=0;n<300U&&valid;n++){
			uint32_t fence,old=m->exec.wptr;
			valid=!adreno_exec_nop(&m->exec,&fence)&&!adreno_exec_wait(&m->exec,fence,10U)&&
				!adreno_exec_drain(&m->exec)&&m->exec.retired==fence;
			wrapped+=m->exec.wptr<old;
		}
		valid=valid&&wrapped&&((m->rptr_reads==reads)==cases[c].whereami)&&!m->bad;
		if(cases[c].whereami&&valid){
			uint32_t words[]={adreno_pkt7(AD_CP_NOP,1U),0U},old=m->exec.wptr;
			volatile uint32_t*shadow=(void*)((uint8_t*)m->cfg.memstore.cpu+8U);
			unsigned size=m->cfg.ring.size/4U;
			*shadow=(old+3U)%size;
			valid=adreno_ring_publish(&m->exec,words,ARRAY_SIZE(words))==EBUSY&&m->exec.wptr==old;
			*shadow=UINT32_MAX;
			valid=valid&&adreno_ring_publish(&m->exec,words,ARRAY_SIZE(words))==EPROTO&&m->exec.wptr==old;
			m->exec.wptr=m->regs[AD_CP_RPTR]=*shadow=size-4U;
			valid=valid&&!adreno_ring_publish(&m->exec,words,ARRAY_SIZE(words))&&
				m->exec.wptr==1U&&*shadow==1U;
		}
		valid=!adreno_exec_stop(&m->exec)&&valid;
	}
	memcpy(m->cfg.sqe.cpu,original,sizeof(original));
	return valid;
}

static int adreno_a630_selftest(void){
	static const uint32_t firmware[]={0x11223344U,0x55667788U},bw[160]={0};
	model*m=zalloc(sizeof(*m));
	unsigned writes=0,count=0;
	uint32_t sequence,words[256];
	int error=0;
	passed=failed=0;
	if(!m)return ENOMEM;
	catalog_packets();
	bindings();
	#define REQUIRE(c,s) do{if(!check(c,s))goto out;}while(0)
	m->tree=m->tree_data;
	REQUIRE(!fdt_create_empty_tree(m->tree,sizeof(m->tree_data)),
		"create a noncoherent DMA fixture");
	m->dma.of=(of_node){.fdt=&m->tree,.node=0};
	spinlock_init(&m->dma.lock);
	check(adreno_gmu_fw_load_legacy(firmware,32769U,raw_write,&writes)==EBADMSG&&
		adreno_gmu_fw_load_legacy(firmware,7U,raw_write,&writes)==EBADMSG&&
		adreno_gmu_fw_load_legacy(firmware,0U,raw_write,&writes)==EINVAL&&!writes,
		"reject invalid legacy firmware lengths before touching ITCM");
	check(!adreno_gmu_fw_load_legacy(firmware,sizeof(firmware),raw_write,&writes)&&writes==1U,
		"load a bounded raw legacy image without block headers");
	m->regs=vmalloc(0xa0000U);
	REQUIRE(m->regs,"allocate GPU and GMU model registers");
	memzero(m->regs,0xa0000U);
	m->cfg=(adreno_exec_config){.info=adreno_info_lookup(0x06030002U),.ops=&ops,.context=m,
		.firmware=firmware,.firmware_size=sizeof(firmware),.mmio_count=3U,
		.mmio={{.base=(void*)m->regs,.size=0xa0000U},
			{.base=(void*)m->pdc,.offset=0x400000U,.size=sizeof(m->pdc)},
			{.base=(void*)m->seq,.offset=0x440000U,.size=sizeof(m->seq)}},
		.rscc=0x23400U,.pdc=0x100000U,.pdc_seq=0x110000U,.emulated=true,
		.gx_count=2U,.cx_count=2U,.gx={{0},{1U,1U,200000U}},.cx={{0},{1U,1U,200000U}},
		.bw_table=bw,.bw_words=ARRAY_SIZE(bw),.chipid=0x06030200U,.zap=true};
	REQUIRE(m->cfg.info&&m->cfg.info->hfi_version==1U&&
		m->cfg.info->zap_resume&&m->cfg.info->backend==&adreno_gen6_backend&&
		adreno_info_lookup(0x06030001U),
		"select A630 revisions and legacy firmware protocol from the catalog");
	REQUIRE(!memory(m,&m->cfg.hfi,16384U)&&!memory(m,&m->cfg.debug,16384U)&&
		!memory(m,&m->cfg.log,16384U)&&!memory(m,&m->cfg.sqe,4096U)&&
		!memory(m,&m->cfg.ring,32768U)&&!memory(m,&m->cfg.memstore,4096U),
		"allocate legacy memory without Gen8 cache or AQE buffers");
	REQUIRE(!adreno_exec_init(&m->exec,&m->cfg),"validate the legacy backend configuration");
	error=adreno_exec_start(&m->exec);
	REQUIRE(!error&&!m->bad&&m->commands==5U&&m->power&&m->secure_calls==1U&&m->cp_starts==1U&&
		m->regs[A6_CP_SQE_CNTL]==1U&&m->zap_loads==1U&&!m->zap_resumes&&!m->zap_stops&&
		!m->regs[AD_CP_SQE_CNTL]&&m->seq[0]==0xfebea1e1U&&m->regs[0xb604U]==4U,
		"start GMU and CP with legacy ACKs omitting returned size/type");
	check(m->exec.active_gx==m->cfg.gx_count-1U&&m->exec.active_bw==0xffU&&
		m->regs[0x1cbfdU]==((3U<<28)|(m->cfg.gx_count-1U))&&m->regs[0x1cbfeU]==0xffU,
		"legacy DCVS acknowledges the highest OPP and firmware-selected bandwidth");
	REQUIRE(!adreno_exec_nop(&m->exec,&sequence)&&!adreno_exec_wait(&m->exec,sequence,10U)&&
		sequence==1U&&!m->bad,"retire a legacy CACHE_FLUSH_TS fence through its interrupt map");
	adreno_2d_op op={.opcode=ADRENO_2D_FILL,.dw=4U,.dh=3U,.argb=0xff123456U,
		.dst={.iova=0x200000U,.size=2048U,.width=16U,.height=16U,.stride=128U}};
	words[0]=0xdeadbeefU;
	check(adreno_gen6_2d_emit(&m->exec,&op,words,1U,&count)==ENOSPC&&!count&&words[0]==0xdeadbeefU,
		"reject a short blit buffer without partial output");
	op.dst.iova=UINT64_C(0x100000000);
	check(adreno_gen6_2d_emit(&m->exec,&op,words,ARRAY_SIZE(words),&count)==ERANGE&&!count,
		"reject an A630 surface outside its 32-bit virtual aperture");
	op.dst.iova=0x200000U;
	REQUIRE(!adreno_exec_blit_wait(&m->exec,&op,10U)&&m->blits==1U&&!m->bad&&
		m->regs[0x8e04U]==0x04100000U&&!m->regs[0x8500U],
		"emit A630 2D state and restore the baseline blit workaround bits");
	check(checkpoints(m),"bracket linear RGBA setup and blit without changing the original packet stream");
	uint32_t request[]={0U};
	const int expected[]={EPROTO,EPROTO,ETIMEDOUT,EIO,EPROTO};
	for(unsigned i=0;i<ARRAY_SIZE(expected);i++){
		m->ack_mode=i+1U;
		check(adreno_hfi_command(&m->exec,10U,request,1U)==expected[i],
			"reject wrong protocol, corrupt/missing ACK, firmware error and wrong ACK ID");
	}
	m->ack_mode=0U;
	REQUIRE(!adreno_exec_stop(&m->exec)&&!m->power&&m->exec.sleeping,
		"drain A630 and put its RSC into sleep before dropping power");
	check(m->exec.zap_on&&m->zap_loads==1U&&!m->zap_stops,
		"retain authenticated PAS across normal GPU collapse");
	m->regs[AD_GMU_DTCM+0xff8U]=0x20010005U;
	REQUIRE(!adreno_exec_start(&m->exec)&&!m->bad&&m->commands==15U&&
		m->secure_calls==2U&&m->cp_starts==2U&&m->zap_loads==1U&&m->zap_resumes==1U&&
		m->gmu_starts==m->gpu_oobs,
		"restore GX through GMU OOB before reloading CP firmware on restart");
	check(!adreno_exec_stop(&m->exec)&&!m->power,"stop a restarted legacy backend");
	m->reject_secure=true;
	check(adreno_exec_start(&m->exec)==EACCES&&!m->bad&&!m->power&&
		!m->exec.power_on&&m->secure_calls==3U&&m->cp_starts==2U&&
		m->exec.zap_on&&!m->zap_stops,
		"unwind a secure aperture failure after wake without starting CP");
	m->reject_secure=false;
	m->reject_resume=true;
	check(adreno_exec_start(&m->exec)==EIO&&!m->bad&&!m->power&&m->exec.zap_on&&
		m->zap_loads==1U&&m->zap_resumes==2U&&!m->zap_stops,
		"preserve loaded PAS after a failed resume without reloading or shutting it down");
	m->reject_resume=false;
	REQUIRE(!adreno_exec_start(&m->exec)&&!m->bad&&m->zap_loads==1U&&m->zap_resumes==3U&&
		adreno_exec_zap_release(&m->exec)==EBUSY&&!m->zap_stops,
		"resume the retained PAS and refuse teardown while GPU is powered");
	REQUIRE(!adreno_exec_stop(&m->exec)&&m->exec.zap_on&&!m->zap_stops,
		"keep PAS loaded through repeated runtime stop");
	m->allow_zap_stop=true;
	check(!adreno_exec_zap_release(&m->exec)&&!m->exec.zap_on&&m->zap_stops==1U&&
		!adreno_exec_zap_release(&m->exec)&&m->zap_stops==1U,
		"release PAS only at explicit final teardown and make release idempotent");
	m->gx_off=true;
	unsigned cp_starts=m->cp_starts,secure_calls=m->secure_calls;
	uint64_t before=m->time;
	check(adreno_exec_start(&m->exec)==ETIMEDOUT&&!m->power&&!m->exec.power_on&&
		m->cp_starts==cp_starts&&m->secure_calls==secure_calls&&!m->bad&&
		m->time-before>=10U&&m->time-before<=30U,
		"bound an acknowledged OOB with GX off before aperture or CP MMIO");
	m->gx_off=false;
	check(hwcg_control(m),"initialize CGC and HWCG in order, toggle it, and restore after GX collapse");
	check(fenced_doorbell(m),"retry an AHB-dropped doorbell and stop before releasing a permanently fenced IB");
	check(fixed_level(m),"bound fixed OPP indices, skip redundant votes and restore them after GMU reset");
	check(dcvs_completion(m,false),"accept a slow blocking DCVS acknowledgement before the doorbell");
	check(dcvs_completion(m,true),"clear the DCVS acknowledgement and request after timeout");
	check(copy_restart(m),"copy paint restores GX state and pixels after zero through eight power cycles");
	check(copy_stress(m),"randomized first and reused submissions survive GX retention and collapse");
	check(sqe_protocol(m),"select old/new SQE RPTR protocols across version boundaries, wrapping and restart");
	check(snapshot_test(m),"snapshot shader blocks without CPU MMIO and bound stalled crashdump before restart");
	check(fault_capture(m),"capture CP registers before mask and latch, then preserve them without another MMIO capture");
out:
	if(m->exec.power_on)(void)adreno_exec_abort(&m->exec);
	adreno_mem*mem[]={&m->cfg.hfi,&m->cfg.debug,&m->cfg.log,&m->cfg.sqe,&m->cfg.ring,&m->cfg.memstore};
	for(unsigned i=0;i<ARRAY_SIZE(mem);i++)
		check(!memory_free(mem[i]),"retire native NC fixture storage");
	check(m->nc_allocations>=8U&&!dma_device_has_mappings(&m->dma),
		"every A630 ring, scratch and IB allocation uses an owned NC view");
	log_info("A630 DMA: %u owned NC allocations",m->nc_allocations);
	if(m->regs)vfree(m->regs);
	free(m);
	log_info("Adreno A630 self test: %u passed, %u failed",passed,failed);
	return error?:failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_a630,"adreno-a630","Adreno A630 legacy execution",adreno_a630_selftest,SELFTEST_DEFAULT);
