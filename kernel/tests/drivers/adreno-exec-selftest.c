/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "adreno-exec-test"
#include"../../drivers/gpu/adreno/exec.h"
#include"../../drivers/gpu/adreno/paint.h"
#include<kernel/task/task.h>
#include<kernel/mm/mmio.h>
#include"../../drivers/gpu/adreno/paint-cases.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/fault.h>
#include<kernel/soc/dma.h>
#include<kernel/tests/selftest.h>

typedef struct model{
	adreno_exec exec;
	adreno_exec_config cfg;
	adreno_mem indirect;
	const adreno_mem*watch;
	size_t publish_offsets[2],publish_sizes[2];
	unsigned publications,expected_publications;
	uint32_t*regs;
	uint64_t time;
	unsigned commands,power_votes,secure_calls,zap_calls,zap_stops,resets,releases,bad,rscc_wakes,fault_reports,bus_clears,writes;
	unsigned zap_resumes;
	uint32_t vrb_at_boot,log_wptr_at_boot;
	unsigned report_reads,report_writes;
	bool reporting,latch_on_read;
	bool allow_zap_stop;
	bool drop_ack,drop_fence,reject_power,reject_secure,reject_ack,hold_ring,rscc_sleep,bus_halted,fault_on_progress;
	bool dma_visibility,mute_fence_irq;
	/* a start interrupted by 1 the GPU, 2 the GMU */
	unsigned fault_on_start;
	bool fault_masked;
	/*
	 * sleeping waiters: calls, spins, and what the Nth sleep delivers:
	 * 1 IRQ and record, 2 record only, 3 IRQ with an empty status and record
	 */
	unsigned sleeps,spins,sleep_action,sleep_at;
	uint32_t sleep_fence;
	bool irq_told;
	unsigned ack_mode;
	bool dirty_2d,dirty_depth,dirty_uche,prefetch,stale_ib;
	uint8_t source[2048],destination[2048],expected[2048];
}model;
static unsigned passed,failed;
static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}
static unsigned parity(uint32_t value){
	value^=value>>16,value^=value>>8,value^=value>>4;
	return (0x9669U>>(value&15U))&1U;
}
static int power(void*context,bool on){
	model*m=context;
	if(m->reject_power)return EBUSY;
	if(on){m->power_votes++;m->regs[AD_CP_RPTR]=0U;}
	else if(m->power_votes)m->power_votes--;
	return 0;
}
static int secure(void*context){
	model*m=context;
	if(m->exec.firmware_started||m->exec.oob)m->bad++;
	m->secure_calls++;
	return m->reject_secure?EACCES:0;
}
static int zap(void*context,bool on){
	model*m=context;
	if(on){if(m->exec.zap_on)m->zap_resumes++;else m->zap_calls++;}else{
		m->zap_stops++;
		if(!m->allow_zap_stop){m->bad++;return EPERM;}
	}
	return 0;
}
static int reset(void*context){model*m=context;m->regs[AD_GMU_PWR_STATUS]=3U;m->resets++;return 0;}
static int release(void*context){((model*)context)->releases++;return 0;}
static void report_faults(void*context){
	model*m=context;
	if(!m->power_votes||m->exec.irq_error)m->bad++;
	m->fault_reports++;
}
static uint64_t now(void*context){return ((model*)context)->time;}
static void sleep_on(void*context,wait_queue*queue,uint64_t ms){
	model*m=context;
	(void)queue;
	m->sleeps++,m->time+=ms;
	if(m->sleep_action&&m->sleeps==m->sleep_at){
		__atomic_store_n((uint32_t*)m->cfg.memstore.cpu,m->sleep_fence,__ATOMIC_RELEASE);
		if(m->sleep_action==1U)__atomic_fetch_or(&m->regs[AD_RBBM_INT_STATUS],BIT(20),__ATOMIC_RELAXED);
		if(m->sleep_action!=2U)m->irq_told=adreno_exec_irq(&m->exec);
	}
}
static void progress(void*context){
	model*m=context;
	m->spins++;
	m->time++;
	if(m->dma_visibility&&!(m->time&63U))task_yield();
	if(m->fault_on_progress){
		m->fault_on_progress=false;
		m->regs[m->cfg.info->backend->int_status]=BIT(9);
		(void)adreno_exec_irq(&m->exec);
	}
}

static void hfi(model*m){
	volatile adreno_hfi_queue_header*cmd=m->exec.hfi.queues[0].header;
	volatile adreno_hfi_queue_header*reply=m->exec.hfi.queues[1].header;
	volatile uint32_t*data=m->exec.hfi.queues[0].data;
	volatile uint32_t*response=m->exec.hfi.queues[1].data;
	uint32_t header=data[cmd->read_index],size=(header>>8)&255U,id=header&255U;
	if(!size||size>cmd->size){m->bad++;return;}
	m->commands++;
	cmd->read_index=(cmd->read_index+((size+3U)&~3U))%cmd->size;
	if(m->drop_ack)return;
	uint32_t index=reply->write_index;
	response[index]=(m->ack_mode==1U?0U:1U<<16)|((m->ack_mode==2U?2U:3U)<<8)|id;
	uint32_t returned=header|BIT(19);
	if(m->ack_mode==3U)returned^=1U;
	if(m->ack_mode==4U)returned^=BIT(8);
	if(m->ack_mode==5U||m->ack_mode==6U)returned^=BIT(20);
	response[(index+1U)%reply->size]=returned;
	response[(index+2U)%reply->size]=m->reject_ack?1U:0U;
	response[(index+3U)%reply->size]=0xfafafafaU;
	reply->write_index=(index+4U)%reply->size;
	if(m->ack_mode==6U){
		index=reply->write_index;
		response[index]=(1U<<16)|(3U<<8)|id;
		response[(index+1U)%reply->size]=header;
		response[(index+2U)%reply->size]=0U;
		response[(index+3U)%reply->size]=0xfafafafaU;
		reply->write_index=(index+4U)%reply->size;
	}
	m->regs[AD_GMU_INTR_INFO]|=1U;
	if(id==30U)m->regs[AD_GMU_PWR_STATUS]=0U;
	if(id==33U)m->regs[AD_GMU_PWR_STATUS]=3U;
}
static uint8_t*model_pixel(model*m,uint64_t base,unsigned x,unsigned y,unsigned pitch,unsigned bpp){
	uint64_t offset=(uint64_t)y*pitch+(uint64_t)x*bpp;
	if(offset>sizeof(m->source)-bpp){m->bad++;return NULL;}
	if(base==0x70000000U)return m->source+offset;
	if(base==0x71000000U)return m->destination+offset;
	m->bad++;return NULL;
}
static void a2d(model*m){
	uint32_t*r=m->regs;
	unsigned dx=r[0x8505U]&0xffffU,dy=r[0x8505U]>>16;
	unsigned dw=(r[0x8506U]&0xffffU)-dx+1U,dh=(r[0x8506U]>>16)-dy+1U;
	unsigned sx=r[0x8501U]>>8,sy=r[0x8503U]>>8;
	unsigned sw=(r[0x8502U]>>8)-sx+1U,sh=(r[0x8504U]>>8)-sy+1U;
	unsigned db=(r[0x8c17U]&255U)==0x30U?4U:2U;
	unsigned sb=(r[0xb2c0U]&255U)==0x30U?4U:2U;
	uint64_t dst=r[0x8c18U]|((uint64_t)r[0x8c19U]<<32);
	uint64_t src=r[0xb2c2U]|((uint64_t)r[0xb2c3U]<<32);
	if(dw>32U||dh>16U){m->bad++;return;}
	for(unsigned y=0;y<dh;y++)for(unsigned x=0;x<dw;x++){
		unsigned red,green,blue,alpha;
		if(r[0x8c00U]&BIT(7)){
			red=r[0x8c2cU],green=r[0x8c2dU],blue=r[0x8c2eU],alpha=r[0x8c2fU];
		}else{
			uint8_t*p=model_pixel(m,src,sx+x*sw/dw,sy+y*sh/dh,r[0xb2c4U]>>3,sb);
			if(!p)return;
			if(sb==4U)red=p[0],green=p[1],blue=p[2],alpha=p[3];
			else{
				unsigned v=p[0]|((unsigned)p[1]<<8);
				red=((v&31U)*255U+15U)/31U;
				green=(((v>>5)&63U)*255U+31U)/63U;
				blue=((v>>11)*255U+15U)/31U,alpha=255U;
			}
		}
		uint8_t*p=model_pixel(m,dst,dx+x,dy+y,r[0x8c1aU]<<6,db);
		if(!p)return;
		if(db==4U)p[0]=red,p[1]=green,p[2]=blue,p[3]=alpha;
		else{
			unsigned v=(blue>>3)<<11|(green>>2)<<5|(red>>3);
			p[0]=v,p[1]=v>>8;
		}
	}
}
static uint32_t packets(model*m,const volatile uint32_t*ring,uint32_t pointer,uint32_t target,unsigned size,unsigned depth){
	unsigned budget=size+1U;
	while(pointer!=target&&budget){
		uint32_t header=ring[pointer];
		uint32_t type=header>>28,count,reg=0,op=0;
		pointer=(pointer+1U)%size;
		if(type==4U){
			count=header&127U,reg=(header>>8)&0x3ffffU;
			if(((header>>7)&1U)!=parity(count)||((header>>27)&1U)!=parity(reg))m->bad++;
		}else if(type==7U){
			count=header&0x3fffU,op=(header>>16)&127U;
			if(((header>>15)&1U)!=parity(count)||((header>>23)&1U)!=parity(op))m->bad++;
		}else{m->bad++;break;}
		if(count>255U){m->bad++;break;}
		if(type==4U){
			if(reg+count>0xa0000U/4U){m->bad++;break;}
			if(depth&&reg<0x8f00U&&reg+count>0x8e00U){m->bad++;break;}
			for(unsigned i=0;i<count;i++)m->regs[reg+i]=ring[(pointer+i)%size];
		}
		if(type==7U&&op==0x3fU){
			if(m->stale_ib)m->bad++;
			uint64_t address=ring[pointer]|((uint64_t)ring[(pointer+1U)%size]<<32);
			unsigned words=ring[(pointer+2U)%size];
			uint64_t offset=address-m->indirect.iova;
			if(count!=3U||depth||offset>m->indirect.size||(offset&3U)||!words||
				words>(m->indirect.size-offset)/4U)m->bad++;
			else (void)packets(m,(uint32_t*)((uint8_t*)m->indirect.cpu+offset),0,words,words+1U,depth+1U);
		}
		if(type==7U&&op==AD_CP_BLIT){
			if(count!=1U||ring[pointer]!=3U)m->bad++;
			else{a2d(m);m->dirty_2d=true;}
		}
		if(type==7U&&op==AD_CP_EVENT){
			unsigned event=ring[pointer]&255U;
			bool gen6=m->cfg.info->backend->paint_isa==6U;
			bool uche=event==(gen6?0x31U:0x33U);
			if(uche)m->stale_ib=false;
			if(event==0x21U||event==0x1dU)m->dirty_2d=false;
			if(event==0x20U||event==0x1cU)m->dirty_depth=false;
			if(event==4U||(event==0x31U&&!gen6)){
				if(m->dirty_2d||m->dirty_depth)m->bad++;
				m->dirty_uche=false;
			}
			if((event==0x19U&&m->dirty_2d)||(event==0x18U&&m->dirty_depth)||
				(uche&&m->dirty_uche))m->bad++;
			if(uche)m->dirty_uche=false;
		}
		if(type==7U&&op==0x3eU){
			uint64_t address=ring[(pointer+1U)%size]|((uint64_t)ring[(pointer+2U)%size]<<32);
			unsigned reg=m->cfg.info->backend->paint_isa==6U?0x982U:0x8e9U;
			if(count!=3U||ring[pointer]!=(reg|(2U<<18)|BIT(30))||
				address!=m->cfg.memstore.iova+24U)m->bad++;
			else m->prefetch=false;
		}
		if(type==7U&&op==AD_CP_EVENT&&count==4U&&(ring[pointer]&BIT(31))&&
			!m->drop_fence){
			uint64_t address=ring[(pointer+1U)%size]|((uint64_t)ring[(pointer+2U)%size]<<32);
			uint32_t event=ring[pointer];
			/* Exact family words: kernel/drivers/gpu/adreno/a6xx.c:156,
			 * kernel/drivers/gpu/adreno/a8xx.c:90. */
			bool opcode=m->cfg.info->backend->paint_isa==6U?event==0x80000004U:
				event==0x88000031U;
			if(!opcode||address!=m->cfg.memstore.iova||m->dirty_2d||m->dirty_depth||
				m->dirty_uche||m->prefetch)m->bad++;
			else{
				__atomic_store_n((uint32_t*)m->cfg.memstore.cpu,ring[(pointer+3U)%size],__ATOMIC_RELEASE);
				if(!m->mute_fence_irq)__atomic_fetch_or(&m->regs[AD_RBBM_INT_STATUS],BIT(20),__ATOMIC_RELAXED);
			}
		}
		unsigned used=count+1U;
		uint32_t next=pointer+count;
		if(next==target){pointer=target;break;}
		if(budget<used){budget=0;break;}
		budget-=used;
		pointer=next%size;
	}
	if(pointer!=target){
		m->bad++;
	}
	return pointer;
}
static void command_processor(model*m,uint32_t target){
	unsigned size=m->cfg.ring.size/4U;
	target%=size;
	if(target==m->regs[AD_CP_RPTR])return;
	m->regs[AD_CP_RPTR]=packets(m,m->cfg.ring.cpu,m->regs[AD_CP_RPTR],target,size,0U);
}
static void published(void*context,const adreno_mem*mem,size_t offset,size_t size,bool synced){
	model*m=context;
	if(mem!=&m->cfg.ring&&mem!=&m->cfg.memstore&&size)m->stale_ib=true;
	if(m->fault_on_start&&mem==&m->cfg.memstore){
		bool gmu=m->fault_on_start==2U;
		m->fault_on_start=0U;
		m->regs[gmu?AD_GMU_AO_STATUS:AD_RBBM_INT_STATUS]=gmu?BIT(0):BIT(9);
		m->fault_masked=(gmu?adreno_exec_gmu_irq(&m->exec,false):adreno_exec_irq(&m->exec))&&
			m->regs[AD_GMU_AO_MASK]==UINT32_MAX;
	}
	if(mem!=m->watch)return;
	unsigned i=m->publications++;
	if(i>=ARRAY_SIZE(m->publish_sizes)||!synced||
		m->publish_offsets[i]!=offset||m->publish_sizes[i]!=size)m->bad++;
}
static void read_register(void*context,uint32_t reg,uint32_t value){
	model*m=context;
	(void)reg;(void)value;
	if(!m->reporting)return;
	m->report_reads++;
	if(m->latch_on_read)m->exec.irq_error=BIT(9);
}
static void written(void*context,uint32_t reg,uint32_t value){
	model*m=context;
	if(m->reporting)m->report_writes++;
	m->writes++;
	if(reg==AD_CP_WPTR&&m->watch&&m->publications!=m->expected_publications)m->bad++;
	if(reg==AD_GMU_RESET&&!value){
		m->vrb_at_boot=m->regs[AD_GMU_VRB],m->log_wptr_at_boot=m->regs[AD_GMU_LOG_WPTR];
		if(!m->regs[AD_GMU_ITCM]||!m->regs[AD_GMU_QTBL_ADDR])m->bad++;
		for(unsigned i=0;i<4U;i++)if(m->regs[0x3c03U+i]!=0x71e20U)m->bad++;
		if(m->regs[AD_GBIF_CONFIG]!=0x20023000U||m->regs[AD_GMU_QOS]!=0x33U)m->bad++;
		if(!m->bus_halted)m->regs[AD_GMU_INIT_RESULT]=0x100U;
	}
	if(reg==AD_GMU_HFI_INIT)m->regs[AD_GMU_HFI_STATUS]=value;
	if(reg==AD_GMU_INTR_SET){
		if(value==1U)hfi(m);
		if(value==BIT(30))m->regs[AD_GMU_INTR_INFO]|=BIT(31);
	}
	if(reg==AD_GMU_INTR_CLR)m->regs[AD_GMU_INTR_INFO]&=~value;
	if(reg==AD_GMU_RSCC_REQ){
		if(value==1U&&m->bus_halted)m->bad++;
		if(value&1U)m->rscc_sleep=true;
		if(value&2U){
			m->rscc_wakes++;
			if(!m->rscc_sleep)return;
			m->rscc_sleep=false;
		}
		m->regs[AD_GMU_RSCC_ACK]=value;
		if(value==1U)m->regs[AD_RSCC_STATUS]=m->cfg.info->rscc_sleep;
	}
	if(reg==AD_GBIF_HALT){
		if((value&3U)&&m->exec.firmware_started&&!m->rscc_sleep)m->bad++;
		m->bus_halted=!!(value&3U);
		if(m->bus_halted)m->regs[AD_GBIF_ACK]=value&3U;
		if(value==BIT(3)&&m->regs[AD_GMU_RESET])m->bus_clears++;
	}
	if(reg==AD_RBBM_GBIF_HALT)m->regs[AD_RBBM_GBIF_ACK]=value;
	if(reg==AD_RBBM_CGC_TRIG)m->regs[AD_RBBM_CGC_STATUS]=value;
	if(reg==m->cfg.info->backend->int_clear)
		__atomic_fetch_and(&m->regs[m->cfg.info->backend->int_status],~value,__ATOMIC_RELAXED);
	if(reg==AD_CP_WPTR&&!m->hold_ring)command_processor(m,value);
}
static const adreno_exec_ops ops={.power=power,.secure_init=secure,.zap=zap,.reset=reset,
	.release=release,.report_faults=report_faults,.now=now,.progress=progress,.sleep=sleep_on,
	.read=read_register,.written=written,.published=published};
static int memory(adreno_mem*mem,size_t size,uint64_t iova){
	mem->cpu=vmalloc(size);
	if(!mem->cpu)return ENOMEM;
	memzero(mem->cpu,size);
	mem->size=size,mem->iova=iova,mem->cpu_coherent=true;
	return 0;
}
static void free_model(model*m){
	adreno_mem*mem[]={&m->cfg.hfi,&m->cfg.icache,&m->cfg.dummy,&m->cfg.debug,&m->cfg.log,
		&m->cfg.ring,&m->cfg.memstore,&m->cfg.pwrup,&m->cfg.sqe,&m->cfg.aqe};
	for(unsigned i=0;i<ARRAY_SIZE(mem);i++)if(mem[i]->cpu)vfree(mem[i]->cpu);
	if(m->regs)vfree(m->regs);
	free(m);
}
static void pixels(model*m){
	adreno_2d_op op={.dst={.iova=0x71000000U,.size=2048U,.width=16U,.height=16U,.stride=128U},
		.src={.iova=0x70000000U,.size=2048U,.width=16U,.height=16U,.stride=128U},
		.sx=2U,.sy=3U,.sw=4U,.sh=3U,.dx=1U,.dy=2U,.dw=4U,.dh=3U,.argb=0x9a12bc56U};
	for(unsigned mode=0;mode<6U;mode++){
		op.opcode=mode==0U?ADRENO_2D_FILL:mode==1U?ADRENO_2D_COPY:
			mode==2U?ADRENO_2D_SCALE:ADRENO_2D_CONVERT;
		op.src.format=mode==4U?ADRENO_2D_RGB565:ADRENO_2D_RGBA8888;
		op.dst.format=mode==3U||mode==5U?ADRENO_2D_RGB565:ADRENO_2D_RGBA8888;
		op.dw=mode==2U?8U:4U,op.dh=mode==2U?6U:3U;
		for(unsigned i=0;i<sizeof(m->source);i++)m->source[i]=(uint8_t)(i*29U+i/7U);
		memset(m->destination,0xa5U,sizeof(m->destination));
		memcpy(m->expected,m->destination,sizeof(m->expected));
		for(unsigned y=0;y<op.dh;y++)for(unsigned x=0;x<op.dw;x++){
			uint32_t color=op.argb;
			unsigned sb=op.src.format==ADRENO_2D_RGBA8888?4U:2U;
			unsigned db=op.dst.format==ADRENO_2D_RGBA8888?4U:2U;
			if(mode){
				const uint8_t*p=m->source+(op.sy+y*op.sh/op.dh)*128U+(op.sx+x*op.sw/op.dw)*sb;
				if(sb==4U)color=((uint32_t)p[3]<<24)|((uint32_t)p[0]<<16)|((uint32_t)p[1]<<8)|p[2];
				else{
					unsigned v=p[0]|((unsigned)p[1]<<8);
					unsigned rr=v&31U,gg=(v>>5)&63U,bb=(v>>11)&31U;
					rr=(rr*255U+15U)/31U,gg=(gg*255U+31U)/63U,bb=(bb*255U+15U)/31U;
					color=0xff000000U|(rr<<16)|(gg<<8)|bb;
				}
			}
			uint8_t*p=m->expected+(op.dy+y)*128U+(op.dx+x)*db;
			if(db==4U)p[0]=color>>16,p[1]=color>>8,p[2]=color,p[3]=color>>24;
			else{unsigned v=((color>>3)&31U)<<11|((color>>10)&63U)<<5|((color>>19)&31U);p[0]=v,p[1]=v>>8;}
		}
		check(!adreno_exec_blit_wait(&m->exec,&op,10U)&&!m->bad&&
			!memcmp(m->expected,m->destination,sizeof(m->expected)),
			"decode A2D packets and compare pixels, borders and stride padding");
	}
	uint32_t words[128];
	unsigned count;
	memset(words,0xa5U,sizeof(words));
	check(adreno_2d_emit(&op,words,1U,&count)==ENOSPC&&words[0]==0xa5a5a5a5U&&!count,
		"reject short command buffers without partial output");
	/* idle, then clean, then invalidate: compute waves leave their output in the cache */
	unsigned idle=0,clean=0,drop=0,blit=0;
	bool emitted=!adreno_2d_emit(&op,words,128U,&count);
	for(unsigned i=0;emitted&&i<count;i++){
		if(words[i]==adreno_pkt7(AD_CP_WAIT_IDLE,0U)&&!idle)idle=i+1U;
		if(words[i]==adreno_pkt7(AD_CP_BLIT,1U)&&!blit)blit=i+1U;
		if(i+1U<count&&words[i]==adreno_pkt7(AD_CP_EVENT,1U)){
			if(words[i+1U]==0x32U&&!clean)clean=i+1U;
			if(words[i+1U]==0x33U&&!drop)drop=i+1U;
		}
	}
	check(idle&&idle<clean&&clean<drop&&drop<blit,"what earlier compute work left in the cache is written out before a blit");
	op.dst.iova=op.src.iova;
	check(adreno_2d_emit(&op,words,128U,&count)==ENOTSUP,
		"reject overlapping source and destination buffers");
	op.dst.iova=0x71000000U,op.dx=15U;
	check(adreno_2d_emit(&op,words,128U,&count)==EINVAL,
		"reject destination rectangles outside the allocation");
	uint32_t indirect[256];
	unsigned first=0,second=0;
	memset(m->source,0x3c,sizeof(m->source));
	memset(m->destination,0xa5,sizeof(m->destination));
	memcpy(m->expected,m->destination,sizeof(m->expected));
	op=(adreno_2d_op){.opcode=ADRENO_2D_FILL,.dx=1,.dy=2,.dw=4,.dh=3,.argb=0xff123456,
		.dst={.iova=0x70000000U,.size=sizeof(m->source),.width=16,.height=16,.stride=128,
			.format=ADRENO_2D_RGBA8888}};
	int r=adreno_2d_emit(&op,indirect,ARRAY_SIZE(indirect),&first);
	op.opcode=ADRENO_2D_COPY,op.src=op.dst,op.dst.iova=0x71000000U;
	op.sx=1,op.sy=2,op.sw=4,op.sh=3,op.dx=5,op.dy=4;
	if(!r)r=adreno_2d_emit(&op,indirect+first,ARRAY_SIZE(indirect)-first,&second);
	for(unsigned y=4;y<7;y++)for(unsigned x=5;x<9;x++){
		uint8_t*p=m->expected+y*128U+x*4U;
		p[0]=0x12,p[1]=0x34,p[2]=0x56,p[3]=0xff;
	}
	m->indirect=(adreno_mem){.cpu=indirect,.iova=0x72000000U,
		.size=sizeof(indirect),.cpu_coherent=true};
	uint32_t before=m->exec.submitted;
	check(!r&&!adreno_exec_indirect_wait(&m->exec,&m->indirect,first+second,10U)&&
		!m->bad&&m->exec.submitted==before+1U&&!memcmp(m->expected,m->destination,sizeof(m->expected)),
		"indirect fill then copy observes GPU writes and emits one fence");
	m->indirect.iova++;
	check(adreno_exec_indirect_wait(&m->exec,&m->indirect,first+second,10U)==EINVAL&&
		m->exec.submitted==before+1U,"reject unaligned indirect buffers before publication");
	m->indirect.iova--;
	unsigned ends[]={first,first+second};
	memset(m->source,0x3c,sizeof(m->source));
	memset(m->destination,0xa5,sizeof(m->destination));
	adreno_exec_timing timing;
	check(!adreno_exec_indirects_timed(&m->exec,&m->indirect,ends,ARRAY_SIZE(ends),10U,&timing)&&
		!m->bad&&m->exec.submitted==before+2U&&!memcmp(m->expected,m->destination,sizeof(m->expected)),
		"multiple indirect buffers preserve dependencies with one final fence");
	check(timing.gx==m->cfg.gx_count-1U&&timing.khz==m->cfg.gx[timing.gx].khz,
		"timing records the active OPP before the idle vote");
	ends[1]=ends[0];
	check(adreno_exec_indirects_wait(&m->exec,&m->indirect,ends,ARRAY_SIZE(ends),10U)==EINVAL&&
		m->exec.submitted==before+2U,"reject empty indirect segments before publication");
	m->indirect=(adreno_mem){0};
}
static void cached_publication(model*m){
	device dev={0};
	adreno_mem rejected={0},ring=m->cfg.ring;
	uint32_t saved=m->exec.wptr,fence=0,tail[ADRENO_FENCE_WORDS];
	unsigned ends[]={2U,1026U};
	spinlock_init(&dev.lock);
	check(adreno_mem_alloc(&dev,&rejected,4096U)==ENOTSUP&&!rejected.cpu&&
		!dma_device_has_mappings(&dev),"native allocations reject a cacheable CPU view");
	m->indirect=(adreno_mem){.dev=&dev,.size=8192U};
	m->indirect.cpu=dma_alloc_coherent(&dev,m->indirect.size,&m->indirect.iova);
	if(!check(m->indirect.cpu!=NULL,"force a cacheable DMA allocation"))return;
	m->indirect.cpu_coherent=dma_coherent_is_cpu_coherent(&dev,m->indirect.cpu);
	check(!m->indirect.cpu_coherent,"cacheable DMA allocation reports noncoherent CPU access");
	for(unsigned i=0;i<ends[1];i+=2U){
		((uint32_t*)m->indirect.cpu)[i]=adreno_pkt7(AD_CP_NOP,1U);
		((uint32_t*)m->indirect.cpu)[i+1U]=0U;
	}
	m->watch=&m->indirect,m->publications=0,m->expected_publications=1U;
	m->publish_offsets[0]=0U,m->publish_sizes[0]=ends[1]*4U;
	check(!adreno_exec_indirects_wait(&m->exec,&m->indirect,ends,2U,10U)&&
		m->publications==1U&&!m->bad,"clean the complete multi-page IB before its doorbell");
	m->watch=NULL;
	check(!dma_free_coherent_checked(&dev,m->indirect.size,m->indirect.cpu,m->indirect.iova),
		"retire the cacheable IB after the fence");
	m->indirect=(adreno_mem){0};
	m->cfg.ring=(adreno_mem){.dev=&dev,.size=32768U};
	m->cfg.ring.cpu=dma_alloc_coherent(&dev,m->cfg.ring.size,&m->cfg.ring.iova);
	if(!check(m->cfg.ring.cpu!=NULL,"allocate a cacheable ring fixture"))goto out;
	m->cfg.ring.cpu_coherent=dma_coherent_is_cpu_coherent(&dev,m->cfg.ring.cpu);
	m->exec.wptr=m->regs[AD_CP_RPTR]=8190U;
	m->watch=&m->cfg.ring,m->publications=0,m->expected_publications=2U;
	m->publish_offsets[0]=32760U,m->publish_sizes[0]=8U;
	m->publish_offsets[1]=0U;
	m->publish_sizes[1]=(m->cfg.info->backend->begin(&m->exec,tail)+
		m->cfg.info->backend->fence(&m->exec,tail,m->exec.submitted+1U))*4U;
	check(!m->cfg.ring.cpu_coherent&&!adreno_exec_nop(&m->exec,&fence)&&
		!adreno_exec_wait(&m->exec,fence,10U)&&m->publications==2U&&!m->bad,
		"clean both wrapped ring spans before updating the MMIO write pointer");
	m->watch=NULL;
	check(!dma_free_coherent_checked(&dev,m->cfg.ring.size,m->cfg.ring.cpu,m->cfg.ring.iova),
		"retire the cacheable ring after the fence");
out:
	m->watch=NULL,m->cfg.ring=ring;
	m->exec.wptr=m->regs[AD_CP_RPTR]=saved;
	check(!dma_device_has_mappings(&dev),"publication tests release every DMA allocation");
}
static bool stream_reg(const uint32_t*words,unsigned count,unsigned reg,uint32_t*value){
	for(unsigned i=0;i<count;){
		uint32_t header=words[i++],type=header>>28;
		unsigned n=type==4U?header&127U:header&0x3fffU;
		if(n>count-i)return false;
		unsigned base=(header>>8)&0x3ffffU;
		if(type==4U&&reg>=base&&reg-base<n){*value=words[i+reg-base];return true;}
		i+=n;
	}
	return false;
}
static unsigned stream_packet(const uint32_t*words,unsigned count,unsigned opcode,uint32_t first){
	unsigned found=0;
	for(unsigned i=0;i<count;){
		uint32_t header=words[i++],type=header>>28;
		unsigned n=type==4U?header&127U:header&0x3fffU;
		if(n>count-i)return 0;
		if(type==7U&&((header>>16)&127U)==opcode&&n&&words[i]==first)found++;
		i+=n;
	}
	return found;
}
static void paint_generations(void){
	uint32_t*words=malloc((ADRENO_PAINT_WORDS+1U)*4U),pixel=0,source_pixel=0;
	if(!check(words!=NULL,"allocate generation command fixture"))return;
	gfx_bo bo={.cpu=&pixel,.width=16,.height=16,.stride=128,.size=4096,.writable=true},source=bo;
	source.cpu=&source_pixel;
	for(unsigned variant=0;variant<3;variant++){
		unsigned isa=variant==2?7U:6U;
		adreno_paint_addresses addresses={.source=0x74000000U,.destination=0x71000000U,
			.command=0x72000000U,.temporary=0x73000000U,.scratch=0x75000010U,.isa=isa,
			.lpac=variant==1};
		for(unsigned test=0;test<ARRAY_SIZE(paint_cases);test++){
			const paint_case*spec=&paint_cases[test];
			gfx2d_op op={.dst=&bo};
			bo.format=spec->destination,source.format=spec->source;
			paint_case_init(spec,&op.cmd);
			if(paint_case_has_source(&op.cmd))op.src=&source;
			adreno_compute_state state={0};
			unsigned count=0;
			words[ADRENO_PAINT_WORDS]=0xa5a5a5a5U;
			int error=adreno_paint_emit_cached(&op,0x70000000U,&addresses,
				words,ADRENO_PAINT_WORDS,&count,&state);
			check(!error&&count&&count<=ADRENO_PAINT_WORDS&&words[ADRENO_PAINT_WORDS]==0xa5a5a5a5U&&
				state.shader&&state.shader->isa==isa,"all paint reference cases select their own ISA within bounds");
			if(error)continue;
			uint32_t value=0;
			check(stream_reg(words,count,isa==6U?0xb987U:0xa9cdU,&value)&&(value&0x100U)&&
				stream_reg(words,count,isa==6U?0xbb08U:0xab1fU,&value)&&value==0xffU,
				"constants and UAV invalidation use the generation register map");
			check(stream_reg(words,count,isa==6U?0xb990U:0xa9d4U,&value)&&
				(value&3U)==3U&&stream_packet(words,count,0x33U,0U),
				"compute grid and dispatch are present");
			if(isa==6U){
				check(!stream_reg(words,count,0xa9cdU,&value)&&!stream_reg(words,count,0xa9d4U,&value)&&
					!stream_packet(words,count,AD_CP_THREAD,BIT(27)|1U)&&
					stream_reg(words,count,0xb998U,&value)&&value==(addresses.lpac?0xfcU:0x2fcU)&&
					stream_reg(words,count,0xb980U,&value)&&!value,
					"Gen6 avoids newer packets and selects 64-thread waves for its hardware");
				check(stream_reg(words,count,0xa9b0U,&value)&&!!(value&BIT(20))==!addresses.lpac&&
					stream_reg(words,count,0xa9c2U,&value)==addresses.lpac&&
					stream_reg(words,count,0xa9c3U,&value)==addresses.lpac&&
					(!addresses.lpac||value==0xfcU)&&
					stream_reg(words,count,0xb9d0U,&value)==addresses.lpac&&
					(!addresses.lpac||value==1U),"LPAC mirrors and shader thread size follow hardware capabilities");
				check(stream_packet(words,count,AD_CP_EVENT,4U|BIT(30))>=2U&&
					stream_packet(words,count,AD_CP_EVENT,0x31U)&&
					!stream_packet(words,count,AD_CP_EVENT,0x32U)&&
					!stream_packet(words,count,AD_CP_EVENT,0x33U),
					"Gen6 uses timestamped UCHE flushes and its own invalidate event");
			}
			bool large=state.shader->instrlen>(isa==6U?64U:127U);
			check(stream_reg(words,count,0xab05U,&value)==large&&
				(!large||(value==state.shader->instrlen&&stream_packet(words,count,AD_CP_EVENT,0x3fU))),
				"shaders exceeding instruction cache roll fragment length into both contexts");
			adreno_shader invalid=*state.shader;
			invalid.isa=5U;
			uint32_t params[16]={0};
			words[0]=0xa5a5a5a5U;
			check(adreno_compute_emit_cached(&invalid,state.address,addresses.scratch,params,1,1,
				words,ADRENO_PAINT_WORDS,&count,&state)==EINVAL&&!count&&words[0]==0xa5a5a5a5U&&
				state.shader!=&invalid,"unsupported ISA leaves commands and pipeline state untouched");
			adreno_compute_state saved=state;
			check(adreno_paint_emit_cached(&op,0x70000000U,&addresses,words,1U,&count,&state)==ENOSPC&&
				!count&&words[0]==0xa5a5a5a5U&&state.shader==saved.shader&&state.address==saved.address,
				"short generation paint buffers preserve output and cached state");
			if(isa==6U)check(adreno_compute_emit_cached(state.shader,state.address,0,params,1,1,
				words,ADRENO_PAINT_WORDS,&count,&state)==EINVAL&&!count&&words[0]==0xa5a5a5a5U,
				"Gen6 rejects a missing cache-flush timestamp address before emitting");
			if(!test){
				uint32_t constants[128]={0};
				adreno_shader maximum=*state.shader;
				maximum.constant_base=4,maximum.constlen=128,maximum.constant_count=128,maximum.constants=constants;
				words[ADRENO_COMPUTE_WORDS]=0xa5a5a5a5U;
				check(!adreno_compute_emit_grid_cached(&maximum,state.address,addresses.scratch,addresses.lpac,
					params,65535,65535,1,words,ADRENO_COMPUTE_WORDS,&count,NULL)&&count<=ADRENO_COMPUTE_WORDS&&
					words[ADRENO_COMPUTE_WORDS]==0xa5a5a5a5U,"maximum constants and grid fit the bounded emitter");
			}
		}
	}
	free(words);
}
static void paint_commands(void){
	uint32_t pixel=0;
	uint32_t*words=malloc((ADRENO_PAINT_WORDS*2U+2U)*sizeof(*words));
	if(!check(words!=NULL,"allocate paint command fixtures"))return;
	uint32_t*reference=words+ADRENO_PAINT_WORDS+2U;
	gfx_bo bo={.cpu=&pixel,.width=16,.height=16,.stride=64,.size=1024,
		.format=FORMAT_BGRA8888,.writable=true};
	gfx2d_op op={.dst=&bo,.cmd={.op=GFX2D_ROUND_RECT,.to={0,0,16,16},
		.argb=0xff123456,.alpha=255,.paint={.box={0,0,16*65536,16*65536}}}};
	adreno_paint_addresses addresses={.destination=0x71000000U,
		.command=0x72000000U,.temporary=0x73000000U};
	adreno_compute_state state={0};
	unsigned count=0,cold=0;
	for(unsigned pass=0;pass<2;pass++){
		adreno_compute_state saved=state;
		if(pass)op.cmd.op=GFX2D_SHADOW,op.cmd.paint.blur=2*65536;
		memset(words,0xa5,(ADRENO_PAINT_WORDS+2U)*sizeof(*words));
		int error=adreno_paint_emit_cached(&op,0x70000000U,&addresses,
			words+1,1,&count,&state);
		bool untouched=true;
		for(unsigned i=0;i<ADRENO_PAINT_WORDS+2U;i++)untouched&=words[i]==0xa5a5a5a5U;
		check(error==ENOSPC&&!count&&untouched&&state.shader==saved.shader&&state.address==saved.address,
			"a short paint buffer preserves output and the previously emitted pipeline state");
		error=adreno_paint_emit_cached(&op,0x70000000U,&addresses,
			words+1,ADRENO_PAINT_WORDS,&count,&state);
		adreno_compute_state fresh=saved;
		int retry=adreno_paint_emit_cached(&op,0x70000000U,&addresses,
			reference,ADRENO_PAINT_WORDS,&cold,&fresh);
		check(!error&&!retry&&count==cold&&!memcmp(words+1,reference,count*4U)&&
			words[0]==0xa5a5a5a5U&&words[ADRENO_PAINT_WORDS+1U]==0xa5a5a5a5U,
			"retrying a rejected paint emits the full original command stream within its bounds");
		if(pass)break;
		error=adreno_paint_emit_cached(&op,0x70000000U,&addresses,
			words,ADRENO_PAINT_WORDS+2U,&count,&state);
		check(!error&&count<cold&&count>=4U&&words[0]==adreno_pkt7(AD_CP_EVENT,1U)&&
			words[1]==0x33U&&words[2]==adreno_pkt7(AD_CP_WAIT_IDLE,0U)&&
			words[count-4U]==adreno_pkt7(AD_CP_WAIT_IDLE,0U)&&
			words[count-3U]==adreno_pkt7(AD_CP_EVENT,1U)&&words[count-2U]==0x32U&&
			words[count-1U]==adreno_pkt7(AD_CP_WAIT_IDLE,0U),
			"cached paint omits pipeline reloads and retains dependency barriers");
	}
	adreno_shader invalid=*state.shader;
	adreno_compute_state saved=state;
	uint32_t params[16]={0};
	invalid.local_x=0;
	check(adreno_compute_emit_cached(&invalid,0x70000000U,0,params,1,1,words,
		ADRENO_PAINT_WORDS,&count,&state)==EINVAL&&!count&&
		state.shader==saved.shader&&state.address==saved.address,
		"reject missing local dimensions without changing cached pipeline state");
	check(adreno_compute_emit_grid_cached(state.shader,state.address,0,false,params,1,1,0,words,
		ADRENO_PAINT_WORDS,&count,&state)==EINVAL&&!count&&
		state.shader==saved.shader&&state.address==saved.address,
		"an empty third grid dimension preserves the emitted pipeline state");
	free(words);
}

static int submission_caches(model*m){
	const uint32_t chips[]={0x06030001U,0x06090000U,0x44050001U};
	const adreno_info*saved=m->cfg.info;
	adreno_mem indirect=m->indirect;
	uint32_t nop[]={adreno_pkt7(AD_CP_NOP,1U),0U};
	uint32_t words[ADRENO_BEGIN_WORDS+4U];
	int error=0;
	m->indirect=(adreno_mem){.cpu=nop,.iova=0x10000U,.size=sizeof(nop)};
	for(unsigned i=0;i<ARRAY_SIZE(chips);i++){
		m->cfg.info=adreno_info_lookup(chips[i]);
		words[ADRENO_BEGIN_WORDS]=0xa5a5a5a5U;
		unsigned count=m->cfg.info->backend->begin(&m->exec,words);
		if(!count||count>ADRENO_BEGIN_WORDS||words[ADRENO_BEGIN_WORDS]!=0xa5a5a5a5U){error=E2BIG;break;}
		words[count]=adreno_pkt7(0x3fU,3U);
		words[count+1U]=0x10000U,words[count+2U]=0U,words[count+3U]=2U;
		words[count+4U]=0xa5a5a5a5U;
		m->stale_ib=true;
		unsigned bad=m->bad;
		(void)packets(m,words,count,count+4U,count+5U,0U);
		if(m->bad!=bad+1U){error=EPROTO;break;}
		m->bad=bad;
		(void)packets(m,words,0U,count+4U,count+5U,0U);
		if(m->bad||m->stale_ib||words[count+4U]!=0xa5a5a5a5U){error=EIO;break;}
	}
	m->cfg.info=saved,m->indirect=indirect;
	return error;
}
static int retirement_caches(model*m){
	const uint32_t chips[]={0x06030001U,0x06090000U,0x44050001U};
	const adreno_info*saved=m->cfg.info;
	uint32_t status=m->regs[AD_RBBM_INT_STATUS],words[ADRENO_BEGIN_WORDS+ADRENO_FENCE_WORDS+1U];
	int error=0;
	for(unsigned i=0;i<ARRAY_SIZE(chips);i++){
		m->cfg.info=adreno_info_lookup(chips[i]);
		m->dirty_2d=false,m->dirty_depth=false,m->dirty_uche=false,m->prefetch=false;
		m->stale_ib=false;
		unsigned begin=0;
		if(m->cfg.info->backend->begin)
			begin=m->cfg.info->backend->begin(&m->exec,words);
		if(begin>ADRENO_BEGIN_WORDS){error=E2BIG;break;}
		unsigned start=m->bad;
		uint32_t end=packets(m,words,0U,begin,begin+1U,0U);
		if(m->bad!=start||m->stale_ib||end!=begin){error=EIO;break;}
		unsigned tail=m->cfg.info->backend->fence(&m->exec,words+begin,m->exec.submitted);
		if(!tail||begin+tail>ADRENO_BEGIN_WORDS+ADRENO_FENCE_WORDS){error=E2BIG;break;}
		unsigned count=begin+tail;
		m->dirty_2d=true,m->dirty_depth=true,m->dirty_uche=true,m->prefetch=true,m->stale_ib=true;
		start=m->bad;
		end=packets(m,words,begin,count,count+1U,0U);
		if(m->bad!=start||m->dirty_2d||m->dirty_depth||m->dirty_uche||m->prefetch||
			m->stale_ib||end!=count){error=EIO;break;}
		bool gen6=m->cfg.info->backend->paint_isa==6U;
		uint32_t marker=gen6?0x80000004U:0x88000031U;
		uint32_t other=gen6?0x88000031U:0x80000004U;
		uint32_t alias=(marker&~255U)|(other&255U);
		for(unsigned bad_marker=0;bad_marker<2U;bad_marker++){
			words[count-4U]=bad_marker?alias:other;
			m->dirty_2d=true,m->dirty_depth=true,m->dirty_uche=true,m->prefetch=true,m->stale_ib=true;
			m->bad=start;
			(void)packets(m,words,begin,count,count+1U,0U);
			if(m->bad==start){error=EIO;break;}
		}
		m->bad=start;
		words[count-4U]=marker;
		if(error)break;
	}
	m->cfg.info=saved,m->regs[AD_RBBM_INT_STATUS]=status;
	return error;
}

typedef struct visibility{
	model*m;
	uint32_t wptr,pixels[64];
	bool stop;
}visibility;
static int publish_pixels(void*context){
	visibility*v=context;
	model*m=v->m;
	uint32_t previous=v->wptr;
	unsigned size=m->cfg.ring.size/4U;
	while(!__atomic_load_n(&v->stop,__ATOMIC_ACQUIRE)){
		uint32_t wptr=mmio_read32(&m->regs[AD_CP_WPTR]);
		if(wptr==previous){task_yield();continue;}
		adreno_barrier();
		if(wptr>=size)return EPROTO;
		uint32_t fence=((volatile uint32_t*)m->cfg.ring.cpu)[(wptr+size-1U)%size];
		for(unsigned i=0;i<ARRAY_SIZE(v->pixels);i++)v->pixels[i]=fence^(0x9e3779b9U+i);
		command_processor(m,wptr);
		previous=wptr;
	}
	return 0;
}
static int completion_visibility(model*m){
	visibility v={.m=m,.wptr=m->exec.wptr};
	task*producer=task_create_kernel_ex("adreno-dma-pixels",publish_pixels,&v,TASK_PRIORITY_DEFAULT,false);
	int error=0;
	if(!producer)return ENOMEM;
	m->hold_ring=true,m->dma_visibility=true;
	if((error=task_start(producer))){
		m->hold_ring=false,m->dma_visibility=false;
		task_free(producer);return error;
	}
	for(unsigned frame=0;frame<256U&&!error;frame++){
		uint32_t fence;
		memset(v.pixels,0xa5,sizeof(v.pixels));
		if((error=adreno_exec_nop(&m->exec,&fence)))break;
		if((error=adreno_exec_wait(&m->exec,fence,10000U)))break;
		for(unsigned i=0;i<ARRAY_SIZE(v.pixels);i++)
			if(v.pixels[i]!=(fence^(0x9e3779b9U+i))){error=EIO;break;}
	}
	__atomic_store_n(&v.stop,true,__ATOMIC_RELEASE);
	int code=0,joined=task_join(producer,&code);
	m->hold_ring=false,m->dma_visibility=false;
	return error?:joined?:code;
}

static int adreno_exec_selftest(void){
	static const uint8_t fw[]={0U,0U,0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0x42U,0U,0U,0U};
	static const uint32_t bw[160]={0U,1U,1U,3U,1U,7U};
	model*m=zalloc(sizeof(*m));
	uint32_t fence=0,other=0;
	int error=EIO;
	passed=failed=0;
	if(!m)return ENOMEM;
	#define REQUIRE(c,s) do{if(!check(c,s))goto out;}while(0)
	m->regs=vmalloc(0xa0000U);
	REQUIRE(m->regs,"allocate bounded fake MMIO");
	memzero(m->regs,0xa0000U);
	m->regs[AD_GMU_DTCM+0xff8U]=0x20010005U;
	m->regs[AD_GBIF_HALT]=m->regs[AD_GBIF_ACK]=3U;
	m->bus_halted=true;
	/* what a kexec leaves: the previous driver's bank address and log index */
	m->regs[AD_GMU_VRB]=0x60012000U,m->regs[AD_GMU_LOG_WPTR]=0xef8U;
	m->cfg=(adreno_exec_config){.info=adreno_info_lookup(0x44050001U),.ops=&ops,.context=m,.mmio_count=1U,
		.mmio={{.base=(void*)m->regs,.size=0xa0000U}},.firmware=fw,.firmware_size=sizeof(fw),
		.gx_count=2U,.cx_count=2U,.gx={{0U,UINT32_MAX,0U},{1U,1U,160000U}},
		.cx={{0U,0U,0U},{1U,0U,500000U}},.bw_table=bw,.bw_words=ARRAY_SIZE(bw),
		.chipid=0x8000100U,.gbif_halt_clear=BIT(3),.emulated=true,.zap=true,
		.gbif=adreno_gen8_gbif,.gbif_count=ARRAY_SIZE(adreno_gen8_gbif)};
	REQUIRE(!memory(&m->cfg.hfi,16384U,0x61000000U)&&!memory(&m->cfg.icache,0xffc000U,0x4000U)&&
		!memory(&m->cfg.dummy,16384U,0x60000000U)&&!memory(&m->cfg.debug,7U*4096U,0x60400000U)&&
		!memory(&m->cfg.log,16384U,0x61010000U)&&!memory(&m->cfg.ring,32768U,0x62000000U)&&
		!memory(&m->cfg.memstore,4096U,0x62010000U)&&!memory(&m->cfg.pwrup,8192U,0x62011000U)&&
		!memory(&m->cfg.sqe,4096U,0x62020000U)&&
		!memory(&m->cfg.aqe,4096U,0x62030000U),"allocate real-sized coherent-memory fixtures");
	REQUIRE(adreno_pkt7(AD_CP_NOP,1U)==0x70100001U&&adreno_pkt4(0U,1U)==0x48000001U,
		"match independently specified PM4 parity vectors");
	REQUIRE(!adreno_exec_init(&m->exec,&m->cfg),"validate MMIO and IOVA extents before boot");
	error=adreno_exec_start(&m->exec);
	if(error||m->exec.state!=ADRENO_EXEC_RUNNING||m->bad||m->commands!=6U)
		log_error("start=%d state=%d bad=%u commands=%u",error,m->exec.state,m->bad,m->commands);
	REQUIRE(!error&&m->exec.state==ADRENO_EXEC_RUNNING&&!m->bad&&m->commands==6U,
		"load firmware before CM3 reset release and complete six HFI handshakes");
	check(!m->vrb_at_boot&&!m->log_wptr_at_boot,
		"the GMU boots with no bank address or log index the previous system left");
	REQUIRE(m->secure_calls==1U&&m->zap_calls==1U&&m->power_votes==1U,
		"hold power and secure firmware ownership through CP start");
	REQUIRE(!m->rscc_wakes,"cold boot does not request a wake from an awake RSC");
	m->reporting=true,m->latch_on_read=true;
	m->cfg.info->backend->fault_state(&m->exec);
	REQUIRE(!m->report_reads&&!m->report_writes&&!m->exec.irq_error,
		"Gen8 reporter cannot race a newly latched IRQ through live MMIO");
	m->latch_on_read=false,m->exec.irq_error=BIT(9);
	m->cfg.info->backend->fault_state(&m->exec);
	REQUIRE(!m->report_reads&&!m->report_writes,"Gen8 reporter performs no MMIO with a latched fault");
	m->reporting=false,m->exec.irq_error=0U;
	REQUIRE(m->bus_clears==1U&&!m->bus_halted&&m->regs[AD_GBIF_ACK]==3U,
		"clear a retained bus halt before starting firmware");
	{
		const int errors[]={EPROTO,EPROTO,EPROTO,EPROTO,ETIMEDOUT,0};
		const char*names[]={"reject non-ACK messages","reject short ACKs",
			"reject a different returned command","reject a different returned size",
			"bound stale ACK sequences","consume a stale ACK before the matching reply"};
		uint32_t message[]={0U};
		for(unsigned i=0;i<ARRAY_SIZE(errors);i++){
			m->ack_mode=i+1U;
			REQUIRE(adreno_hfi_command(&m->exec,10U,message,1U)==errors[i],names[i]);
		}
		m->ack_mode=0U;
	}
	{
		volatile uint32_t*ring=m->cfg.ring.cpu,*list=m->cfg.pwrup.cpu;
		REQUIRE(ring[2]==adreno_pkt7(AD_CP_ME_INIT,7U)&&ring[3]==0x14bU&&
			ring[4]==3U&&ring[5]==0x20000000U&&ring[6]==2U&&
			ring[7]==(uint32_t)m->cfg.pwrup.iova&&ring[8]==0U&&ring[9]==BIT(31)&&
			list[3]==(48U<<8)&&list[4]==0xe01U&&list[5]==m->regs[0xe01U],
			"encode the A8xx CP init with a populated power-up register list");
	}
	REQUIRE(!adreno_exec_nop(&m->exec,&fence)&&!adreno_exec_wait(&m->exec,fence,10U)&&fence==1U,
		"complete NOP only from the GPU-written memstore fence");
	REQUIRE(!retirement_caches(m),
		"drain caches and command prefetch before Gen6/Gen8 retirement fences");
	REQUIRE(!submission_caches(m),
		"invalidate stale IB data before fetching a reused indirect address");
	m->regs[AD_GMU_BUSY]=BIT(23);
	REQUIRE(adreno_exec_drain(&m->exec)==ETIMEDOUT&&m->exec.completed==fence&&m->exec.retired<fence,
		"a signalled fence cannot retire mappings while asynchronous DMA remains busy");
	m->regs[AD_GMU_BUSY]=0U;
	REQUIRE(!adreno_exec_drain(&m->exec)&&m->exec.retired==fence,
		"advance DMA retirement only after the command processor and GMU drain");
	m->hold_ring=true;
	REQUIRE(!adreno_exec_nop(&m->exec,&other)&&adreno_exec_drain(&m->exec)==EBUSY&&m->exec.retired<other,
		"a long asynchronous submission holds the previous retirement watermark");
	m->hold_ring=false;
	command_processor(m,m->exec.wptr);
	REQUIRE(!adreno_exec_wait(&m->exec,other,10U)&&!adreno_exec_drain(&m->exec)&&m->exec.retired==other,
		"retire a delayed submission after its completion and DMA drain");
	pixels(m);
	cached_publication(m);
	paint_commands();
	paint_generations();
	for(unsigned i=0;i<1200U;i++){
		if(adreno_exec_nop(&m->exec,&fence)||adreno_exec_wait(&m->exec,fence,10U)){m->bad++;break;}
	}
	REQUIRE(!m->bad,"wrap the real 32 KiB ring without corrupting packet boundaries");
	m->hold_ring=true;
	m->regs[AD_CP_RPTR]=(m->exec.wptr+1U)%8192U;
	uint32_t saved=m->exec.wptr,submitted=m->exec.submitted;
	REQUIRE(adreno_exec_nop(&m->exec,&fence)==EBUSY&&m->exec.wptr==saved&&m->exec.submitted==submitted,
		"reject a full ring without advancing pointers or fence sequence");
	m->hold_ring=false,m->regs[AD_CP_RPTR]=saved;
	m->mute_fence_irq=true;
	check(!adreno_exec_nop(&m->exec,&other)&&!adreno_exec_wait(&m->exec,other,5U),
		"retire a fence the memstore records though its IRQ never latched");
	m->mute_fence_irq=false;
	m->drop_fence=true;
	REQUIRE(!adreno_exec_nop(&m->exec,&other)&&adreno_exec_wait(&m->exec,other,5U)==ETIMEDOUT,
		"time out an unretired fence without manufacturing completion");
	m->drop_fence=false;
	REQUIRE(!adreno_exec_recover(&m->exec)&&m->resets&&m->exec.recoveries==1U&&m->bus_clears==2U,
		"collapse and reboot the GMU during task-context recovery");
	REQUIRE(m->rscc_wakes==1U,"wake the RSC after an acknowledged sleep during recovery");
	REQUIRE(m->zap_calls==1U&&m->zap_resumes==1U&&!m->zap_stops,
		"resume the authenticated zap PAS across forced recovery without shutdown");
	REQUIRE(adreno_exec_wait(&m->exec,other,1U)==EIO,"keep the failed fence failed after recovery");
	REQUIRE(!adreno_exec_nop(&m->exec,&fence)&&!adreno_exec_wait(&m->exec,fence,10U)&&fence>other,
		"use a new sequence after recovery");
	REQUIRE(!adreno_exec_stop(&m->exec)&&!m->power_votes&&m->regs[AD_GMU_RESET]==1U,
		"halt CP and CM3 and observe GX collapse before dropping power");
	m->allow_zap_stop=true;
	REQUIRE(!adreno_exec_handoff(&m->exec)&&m->releases==1U,
		"release translation only after hardware stop");
	m->allow_zap_stop=false;
	REQUIRE(!adreno_exec_start(&m->exec)&&!adreno_exec_stop(&m->exec)&&m->bus_clears==3U,
		"repeat the full boot-to-stop sequence after a retained bus halt");
	{	/* a new driver after a kexec: the RSC sleeps, its record says awake */
		unsigned wakes=m->rscc_wakes;
		m->exec.sleeping=false;
		int started=adreno_exec_start(&m->exec);
		check(!started&&m->rscc_wakes==wakes+1U,
			"wake an RSC a previous system left asleep before booting the GMU");
		if(!started)(void)adreno_exec_stop(&m->exec);
	}
	{	/* A840 reports RSC sleep with BIT(30), not the A830 BIT(16) */
		const adreno_info*saved=m->cfg.info;
		const adreno_info*a840=adreno_info_lookup(0x44050a01U);
		unsigned wakes=m->rscc_wakes;
		check(a840!=NULL,"look up the A840 Gen8 model");
		if(a840){
			m->cfg.info=a840;
			m->rscc_sleep=true;
			m->regs[AD_RSCC_STATUS]=BIT(30);
			m->exec.sleeping=false;
			int started=adreno_exec_start(&m->exec);
			check(!started&&m->rscc_wakes==wakes+1U&&!m->rscc_sleep,
				"wake an A840 RSC left asleep with its BIT(30) status before booting the GMU");
			if(!started)(void)adreno_exec_stop(&m->exec);
			m->cfg.info=saved;
		}
	}
	{	/* the memstore fence runs ahead of what was submitted while a waiter polls */
		REQUIRE(!adreno_exec_start(&m->exec),"start for the bad memstore fence");
		uint32_t imask=m->exec.config->info->backend->int_mask,bad_fence_id;
		m->drop_fence=true;
		REQUIRE(!adreno_exec_nop(&m->exec,&bad_fence_id),"submit a fence whose memstore record then goes bad");
		m->regs[imask]=0xffffU,m->regs[AD_GMU_INTR_MASK]=0U,m->regs[AD_GMU_AO_MASK]=0U;
		__atomic_store_n((uint32_t*)m->cfg.memstore.cpu,m->exec.submitted+5U,__ATOMIC_RELEASE);
		check(adreno_exec_wait(&m->exec,bad_fence_id,5U)==EIO&&
			__atomic_load_n(&m->exec.irq_error,__ATOMIC_ACQUIRE)==EPROTO,
			"fail a wait whose memstore fence is beyond submitted with a protocol error");
		check(!m->regs[imask]&&m->regs[AD_GMU_INTR_MASK]==UINT32_MAX&&m->regs[AD_GMU_AO_MASK]==UINT32_MAX,
			"mask every interrupt source when polling finds a fence beyond submitted");
		check(adreno_exec_wait(&m->exec,bad_fence_id,5U)==EIO,"keep failing waits after the bad fence");
		m->drop_fence=false;
		REQUIRE(!adreno_exec_recover(&m->exec)&&!adreno_exec_stop(&m->exec),
			"recover from the bad memstore fence and stop");
	}
	{	/* the GPU, then the GMU, faults while the command processor starts */
		for(unsigned gmu=0;gmu<2U;gmu++){
			m->fault_on_start=gmu?2U:1U,m->fault_masked=false;
			check(adreno_exec_start(&m->exec)==EIO&&m->fault_masked&&!m->power_votes&&
				m->exec.state==ADRENO_EXEC_STOPPED,
				gmu?"mask a GMU fault during a start and fail it":"mask a GPU fault during a start and fail it");
			if(m->exec.power_on)(void)adreno_exec_abort(&m->exec);
			m->fault_on_start=0U;
			m->regs[AD_RBBM_INT_STATUS]=0U,m->regs[AD_GMU_AO_STATUS]=0U;
		}
	}
	{	/* the fence IRQ is wired: waiters sleep instead of spinning a core */
		uint32_t sf;
		REQUIRE(!adreno_exec_start(&m->exec),"start for sleeping fence waits");
		m->exec.irq_wake=true;
		m->drop_fence=true;
		REQUIRE(!adreno_exec_nop(&m->exec,&sf),"submit a fence that retires only after the waiter sleeps");
		m->sleeps=m->spins=0,m->sleep_action=1U,m->sleep_at=2U,m->sleep_fence=sf;
		check(!adreno_exec_wait(&m->exec,sf,50U)&&m->sleeps==2U&&!m->spins,
			"sleep a fence waiter and finish it on the wake after the fence IRQ");
		REQUIRE(!adreno_exec_nop(&m->exec,&sf),"submit a fence whose IRQ comes with an empty status");
		unsigned missed=m->exec.fence_missed;
		/* the model clears nothing by itself: no status is left from the fence before */
		m->regs[AD_RBBM_INT_STATUS]=0U;
		m->sleeps=m->spins=0,m->sleep_action=3U,m->sleep_at=1U,m->sleep_fence=sf,m->irq_told=false;
		check(!adreno_exec_wait(&m->exec,sf,50U)&&m->sleeps==1U&&m->irq_told&&m->exec.fence_missed==missed,
			"a fence IRQ with an empty status publishes the record and ends the sleep");
		check(!adreno_exec_irq(&m->exec),"leave an IRQ with an empty status and no new fence unhandled");
		REQUIRE(!adreno_exec_nop(&m->exec,&sf),"submit a fence whose IRQ never latches");
		m->sleeps=m->spins=0,m->sleep_action=2U,m->sleep_at=1U,m->sleep_fence=sf;
		check(!adreno_exec_wait(&m->exec,sf,50U)&&m->sleeps==1U&&!m->spins,
			"catch a missed fence IRQ from the record when the sleep ends");
		check(m->exec.fence_missed==missed+1U,"count the fence no IRQ told of");
		REQUIRE(!adreno_exec_nop(&m->exec,&sf),"submit a fence whose IRQ lands as the waiter queues");
		m->sleeps=m->spins=0,m->sleep_action=1U,m->sleep_at=1U,m->sleep_fence=sf;
		check(!adreno_exec_wait(&m->exec,sf,50U)&&m->sleeps==1U&&!m->spins,
			"a fence IRQ between the completion check and the enqueue still ends the first sleep");
		REQUIRE(!adreno_exec_nop(&m->exec,&sf),"submit a fence that retires as the budget runs out");
		m->sleeps=m->spins=0,m->sleep_action=2U,m->sleep_at=3U,m->sleep_fence=sf;
		check(!adreno_exec_wait(&m->exec,sf,6U)&&m->sleeps==3U&&!m->exec.irq_error,
			"look once more after the last sleep: a fence retired at the timeout is not a hang");
		REQUIRE(!adreno_exec_nop(&m->exec,&sf),"submit a fence that never retires");
		m->sleeps=m->spins=0,m->sleep_action=0U;
		uint32_t imask=m->exec.config->info->backend->int_mask;
		m->regs[imask]=0xffffU,m->regs[AD_GMU_INTR_MASK]=0U,m->regs[AD_GMU_AO_MASK]=0U;
		check(adreno_exec_wait(&m->exec,sf,6U)==ETIMEDOUT&&m->sleeps>=2U&&!m->spins&&
			__atomic_load_n(&m->exec.irq_error,__ATOMIC_ACQUIRE)==ETIMEDOUT,
			"time out a sleeping waiter by re-checking and flag the hang");
		check(!m->regs[imask]&&m->regs[AD_GMU_INTR_MASK]==UINT32_MAX&&m->regs[AD_GMU_AO_MASK]==UINT32_MAX,
			"mask every interrupt source of a hung GPU");
		m->drop_fence=false;
		REQUIRE(!adreno_exec_recover(&m->exec)&&adreno_exec_wait(&m->exec,sf,1U)==EIO,
			"recover from the hang a sleeping waiter reported");
		REQUIRE(!adreno_exec_nop(&m->exec,&sf)&&!adreno_exec_wait(&m->exec,sf,10U),
			"wait on a new fence after recovering");
		m->exec.irq_wake=false;
		REQUIRE(!adreno_exec_stop(&m->exec),"stop after the sleeping fence waits");
	}
	REQUIRE(!adreno_exec_start(&m->exec),"restart the command processor for timeout retirement");
	uint32_t timeout_words[]={adreno_pkt7(AD_CP_NOP,1U),0U};
	unsigned timeout_ends[]={ARRAY_SIZE(timeout_words)};
	m->indirect=(adreno_mem){.cpu=timeout_words,.iova=0x62040000U,
		.size=sizeof(timeout_words),.cpu_coherent=true};
	m->drop_fence=true;
	int timeout=adreno_exec_indirects_wait(&m->exec,&m->indirect,timeout_ends,1U,5U);
	m->drop_fence=false,m->indirect=(adreno_mem){0};
	REQUIRE(timeout==ETIMEDOUT&&!m->exec.power_on&&!m->power_votes&&
		m->exec.state==ADRENO_EXEC_STOPPED,
		"force a missing batch fence and prove the command processor is powered off");
	REQUIRE(!m->fault_reports,"skip live reporter MMIO on a failed batch");
	m->fault_reports=0;
	m->reject_secure=true;
	REQUIRE(adreno_exec_start(&m->exec)==EACCES&&!m->power_votes&&!m->exec.power_on,
		"unwind a secure initialization failure without restarting the GPU");
	REQUIRE(!m->fault_reports&&!m->bad,"skip live reporter MMIO during failed startup");
	m->reject_secure=false,m->reject_ack=true;
	REQUIRE(adreno_exec_start(&m->exec)==EIO&&!m->power_votes&&!m->exec.power_on,
		"unwind a negative HFI acknowledgment");
	m->reject_ack=false,m->drop_ack=true;
	REQUIRE(adreno_exec_start(&m->exec)==ETIMEDOUT&&!m->power_votes&&!m->exec.power_on,
		"bound a missing HFI acknowledgment and release power after reset");
	m->drop_ack=false;
	m->regs[AD_GMU_BUSY]=BIT(23);
	REQUIRE(adreno_exec_start(&m->exec)==ETIMEDOUT&&!m->power_votes&&!m->exec.power_on,
		"refuse to consider the ring idle while the GMU reports busy");
	m->regs[AD_GMU_BUSY]=0U;
	REQUIRE(!adreno_exec_start(&m->exec)&&!adreno_exec_stop(&m->exec),
		"boot again after each failed-start cleanup");
	REQUIRE(!adreno_exec_start(&m->exec),"start for a fault with an empty status");
	m->regs[m->cfg.info->backend->int_status]=0U;
	REQUIRE(!adreno_exec_irq(&m->exec)&&!m->exec.irq_error,"take no fault from an empty status and record");
	m->regs[AD_CP_FAULT_RECORD]=BIT(16);
	REQUIRE(adreno_exec_irq(&m->exec)&&m->exec.irq_error==BIT(16)&&m->exec.fault_count&&
		m->exec.fault_regs[0].reg==AD_CP_FAULT_RECORD&&m->exec.fault_regs[0].value==BIT(16)&&
		!m->regs[m->cfg.info->backend->int_mask],"find a fault whose status is empty by the CP's own record");
	/* nothing clears the record: it still says so after the recovery */
	uint32_t after_fault;
	REQUIRE(!adreno_exec_recover(&m->exec)&&!m->exec.irq_error&&m->regs[AD_CP_FAULT_RECORD]==BIT(16)&&
		!adreno_exec_nop(&m->exec,&after_fault)&&!adreno_exec_wait(&m->exec,after_fault,10U)&&
		!adreno_exec_irq(&m->exec)&&!m->exec.irq_error,"run on after recovering, whatever the record keeps");
	m->regs[AD_CP_FAULT_RECORD]|=BIT(17);
	REQUIRE(adreno_exec_irq(&m->exec)&&m->exec.irq_error==BIT(17)&&m->exec.fault_regs[0].value==BIT(17),
		"find another fault beside the old one");
	REQUIRE(!adreno_exec_recover(&m->exec)&&!adreno_exec_stop(&m->exec),"recover from that too and stop");
	m->regs[AD_CP_FAULT_RECORD]=BIT(0);
	REQUIRE(!adreno_exec_start(&m->exec)&&!adreno_exec_nop(&m->exec,&after_fault)&&
		!adreno_exec_wait(&m->exec,after_fault,10U)&&!adreno_exec_irq(&m->exec)&&!m->exec.irq_error&&
		!adreno_exec_stop(&m->exec),"a record left by the system before is no fault of this one");
	m->regs[AD_CP_FAULT_RECORD]=0U;
	REQUIRE(!adreno_exec_start(&m->exec),"start a fault containment fixture");
	m->regs[m->cfg.info->backend->int_status]=BIT(9);
	REQUIRE(adreno_exec_irq(&m->exec)&&m->exec.irq_error==BIT(9)&&
		!m->regs[m->cfg.info->backend->int_mask]&&
		m->regs[AD_GMU_INTR_MASK]==UINT32_MAX&&m->regs[AD_GMU_AO_MASK]==UINT32_MAX,
		"mask the GPU interrupt source immediately on a hardware fault");
	m->regs[m->cfg.info->backend->int_status]=BIT(23);
	REQUIRE(!adreno_exec_irq(&m->exec)&&m->exec.irq_error==BIT(9)&&
		!m->regs[m->cfg.info->backend->int_mask],
		"retain the first fault when the hanging command asserts another IRQ");
	unsigned recovered=m->exec.recoveries;
	REQUIRE(!adreno_exec_recover(&m->exec)&&m->exec.recoveries==recovered+1U&&
		!m->exec.irq_error&&m->regs[AD_RBBM_INT_MASK],
		"perform recovery only through the explicit reset API");
	uint32_t fault_words[]={adreno_pkt7(AD_CP_NOP,1U),0U};
	unsigned fault_ends[]={ARRAY_SIZE(fault_words)},fault_submitted=m->exec.submitted;
	unsigned recoveries=m->exec.recoveries;
	uint32_t fault_fence=0;
	unsigned writes=m->writes;
	m->drop_fence=true;
	m->fault_on_progress=true;
	REQUIRE(adreno_exec_indirects_fenced(&m->exec,
		&(adreno_mem){.cpu=fault_words,.iova=0x62050000U,
			.size=sizeof(fault_words),.cpu_coherent=true},
		fault_ends,1U,10U,NULL,&fault_fence)==EIO&&fault_fence==fault_submitted+1U&&
		m->exec.state==ADRENO_EXEC_STOPPED&&!m->exec.power_on&&
		m->exec.irq_error==BIT(9)&&m->exec.recoveries==recoveries&&m->writes>writes,
		"retire a faulted batch to stopped state without an implicit restart");
	REQUIRE(!m->fault_reports,"latched GPU faults never invoke a live MMIO reporter");
	REQUIRE(m->exec.fault_ib_count==ARRAY_SIZE(fault_words)&&
		!memcmp(m->exec.fault_ib,fault_words,sizeof(fault_words))&&!m->exec.active_ib,
		"retain submitted command evidence after the caller's buffer is released");
	m->drop_fence=false;
	writes=m->writes,submitted=m->exec.submitted;
	uint32_t rejected_fence=UINT32_MAX;
	REQUIRE(adreno_exec_indirects_fenced(&m->exec,
		&(adreno_mem){.cpu=fault_words,.iova=0x62050000U,
			.size=sizeof(fault_words),.cpu_coherent=true},
		fault_ends,1U,10U,NULL,&rejected_fence)==EIO&&!rejected_fence&&m->writes==writes&&
		m->exec.submitted==submitted&&m->exec.state==ADRENO_EXEC_STOPPED,
		"fail later GPU submissions before MMIO until an explicit restart");
	REQUIRE(!adreno_exec_recover(&m->exec)&&!m->exec.irq_error&&
		adreno_exec_wait(&m->exec,fault_fence,1U)==EIO,
		"allow explicit recovery while retaining the failed fence result");
	REQUIRE(!adreno_exec_nop(&m->exec,&fence)&&!adreno_exec_wait(&m->exec,fence,10U)&&
		!adreno_exec_stop(&m->exec),"accept work after an explicit restart and stop cleanly");
	m->allow_zap_stop=true;
	REQUIRE(!adreno_exec_zap_release(&m->exec),
		"release PAS before constructing a device without zap firmware");
	m->allow_zap_stop=false;
	m->cfg.zap=false;
	m->regs[AD_RBBM_SECVID_TRUST_CNTL]=UINT32_MAX;
	unsigned zap_calls=m->zap_calls,zap_stops=m->zap_stops;
	REQUIRE(!adreno_exec_start(&m->exec)&&!m->exec.zap_on&&m->regs[AD_RBBM_SECVID_TRUST_CNTL]==0U,
		"leave secure mode through SECVID_TRUST_CNTL without zap firmware");
	REQUIRE(!completion_visibility(m),"publish ring words and acquire pixels across 256 asynchronous DMA fences");
	REQUIRE(!adreno_exec_stop(&m->exec)&&m->zap_calls==zap_calls&&m->zap_stops==zap_stops,
		"skip zap load and shutdown when the device tree names no zap firmware");
	error=failed?EIO:0;
out:
	log_info("=== Adreno execution self test: %u passed, %u failed ===",passed,failed);
	free_model(m);
	#undef REQUIRE
	return failed?EIO:error;
}
REGISTER_DRIVER_SELFTEST(adreno_exec,"adreno-exec","Adreno GMU CP and ring execution",adreno_exec_selftest,SELFTEST_DEFAULT);
