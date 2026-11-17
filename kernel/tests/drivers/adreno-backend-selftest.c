/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/platform.h"
#include<kernel/tests/selftest.h>

typedef struct backend_model{
	adreno_exec exec;
	uint32_t regs[32];
	unsigned starts,idles,power;
}backend_model;
static unsigned passed,failed;
static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}
static int validate(const adreno_exec_config*cfg){(void)cfg;return 0;}
static int cp_start(adreno_exec*exec){((backend_model*)exec->config->context)->starts++;return 0;}
static int idle(adreno_exec*exec){((backend_model*)exec->config->context)->idles++;return 0;}
static int power(void*context,bool on){((backend_model*)context)->power=on;return 0;}
static int secure(void*context){(void)context;return 0;}
static int zap(void*context,bool on){(void)context;(void)on;return 0;}
static uint32_t packet(unsigned opcode,unsigned words){return 0xc0000000U|(opcode<<16)|words;}
static unsigned fence(adreno_exec*exec,uint32_t*words,uint32_t sequence){
	(void)exec;
	words[0]=0x12345678U,words[1]=sequence;
	return 2U;
}
static void written(void*context,uint32_t reg,uint32_t value){
	backend_model*m=context;
	if(reg==0x11U){
		m->regs[0x10U]=value;
		*(uint32_t*)m->exec.config->memstore.cpu=m->exec.submitted;
		m->regs[0x12U]|=BIT(6);
	}
	if(reg==0x13U)m->regs[0x12U]&=~value;
}
static const adreno_exec_ops ops={
	.power=power,.secure_init=secure,.zap=zap,.reset=secure,.release=secure,.written=written,
};
static const uint32_t required[]={0x10U,0x11U,0x12U,0x13U};
static const adreno_backend backend={
	.required=required,.required_count=ARRAY_SIZE(required),
	.rptr=0x10U,.wptr=0x11U,.int_status=0x12U,.int_clear=0x13U,.int_mask=0x14U,
	.irq_fence=BIT(6),.irq_fault=BIT(9),.packet=packet,
	.validate=validate,.cp_start=cp_start,.idle=idle,.fence=fence,
};
static const adreno_info info={.family=ADRENO_3XX,.gmu=ADRENO_GMU_NONE,.backend=&backend};

static bool gen6_paint_packets(uint32_t chipid){
	const adreno_info*chip=adreno_info_lookup(chipid);
	if(!chip||!chip->backend)return false;
	gfx_bo surface={.size=4096U,.width=16U,.height=16U,.stride=128U,
		.format=FORMAT_BGRA8888,.writable=true};
	gfx2d_op op={.dst=&surface,.cmd={.op=GFX2D_FILL,.to={1,1,4,3},
		.argb=0xff123456U,.alpha=255U}};
	adreno_paint_addresses addresses={.destination=0x200000U,.command=0x210000U,
		.scratch=0x220000U,.isa=chip->backend->paint_isa,.lpac=chip->has_lpac};
	adreno_compute_state state={0};
	uint32_t*words=malloc(ADRENO_PAINT_WORDS*sizeof(*words));
	unsigned count=0,at=0,mirrors=0,workgroup=0;
	bool good=false,dispatch=false,wave=false;
	surface.cpu=zalloc(surface.size);
	if(!surface.cpu||!words)goto out;
	if(adreno_paint_emit_cached(&op,0x230000U,&addresses,words,ADRENO_PAINT_WORDS,&count,&state))goto out;
	while(at<count){
		uint32_t header=words[at++];
		unsigned length;
		if((header>>28)==7U){
			if(((header>>16)&0x7fU)==AD_CP_THREAD)goto out;
			length=header&0x3fffU;
		}else if((header>>28)==4U){
			length=header&0x7fU;
			unsigned reg=(header>>8)&0x7ffffU;
			if(reg==0xb990U&&length==7U)dispatch=true;
			if(length==1U&&at<count){
				if(reg==0xb997U)workgroup=words[at];
				if(reg==0xb998U)wave=words[at]==(chip->has_lpac?0xfcU:0x2fcU);
				if(reg==0xa9c2U){if(words[at]!=workgroup)goto out;mirrors|=1U;}
				if(reg==0xa9c3U){if(words[at]!=0xfcU)goto out;mirrors|=2U;}
				if(reg==0xb9d0U){if(words[at]!=1U)goto out;mirrors|=4U;}
			}
		}else goto out;
		if(length>count-at)goto out;
		at+=length;
	}
	if(!count||!dispatch||!wave||!chip->backend->paint||mirrors!=(chip->has_lpac?7U:0U))goto out;
	unsigned first=count;
	if(adreno_paint_emit_cached(&op,0x230000U,&addresses,words,ADRENO_PAINT_WORDS,&count,&state)||
		count>=first)goto out;
	unsigned cached=count;
	addresses.lpac=!addresses.lpac;
	if(adreno_paint_emit_cached(&op,0x230000U,&addresses,words,ADRENO_PAINT_WORDS,&count,&state)||
		count<=cached||state.lpac!=addresses.lpac)goto out;
	good=true;
out:
	free(surface.cpu),free(words);
	return good;
}

static bool gen7_paint_packets(void){
	const adreno_info*chip=adreno_info_lookup(0x43050a01U);
	if(!chip||!chip->backend)return false;
	gfx_bo surface={.size=4096U,.width=16U,.height=16U,.stride=128U,
		.format=FORMAT_BGRA8888,.writable=true};
	gfx2d_op op={.dst=&surface,.cmd={.op=GFX2D_FILL,.to={1,1,4,3},
		.argb=0xff123456U,.alpha=255U}};
	adreno_paint_addresses addresses={.destination=0x200000U,.command=0x210000U,
		.scratch=0x220000U,.isa=chip->backend->paint_isa,.lpac=chip->has_lpac};
	uint32_t*words=malloc(ADRENO_PAINT_WORDS*sizeof(*words));
	unsigned count=0,at=0;
	bool good=false,dispatch=false,thread=false;
	surface.cpu=zalloc(surface.size);
	if(!surface.cpu||!words||adreno_paint_emit(&op,0x230000U,&addresses,words,ADRENO_PAINT_WORDS,&count))goto out;
	while(at<count){
		uint32_t header=words[at++];
		unsigned length=(header>>28)==4U?header&0x7fU:header&0x3fffU;
		if(length>count-at)goto out;
		if((header>>28)==4U){
			unsigned reg=(header>>8)&0x7ffffU;
			if(reg==0xa9d4U&&length==7U)dispatch=true;
			if(reg==0xb990U)goto out;
		}else if((header>>28)==7U){
			if(((header>>16)&0x7fU)==AD_CP_THREAD&&length==1U&&words[at]==(BIT(27)|1U))thread=true;
		}else goto out;
		at+=length;
	}
	good=dispatch&&thread&&chip->backend->paint_isa==7U;
out:
	free(surface.cpu),free(words);
	return good;
}
static int adreno_backend_selftest(void){
	backend_model*m=zalloc(sizeof(*m));
	adreno_exec_config cfg={.info=&info,.ops=&ops,.context=m,.mmio_count=1U,
		.firmware=&info,.firmware_size=sizeof(info)};
	const adreno_info*gen8=adreno_info_lookup(0x44050001U);
	const adreno_info*gen6=adreno_info_lookup(0x06030001U);
	uint32_t sequence=0;
	int error=0;
	passed=failed=0;
	if(!m)return ENOMEM;
	check(gen8&&gen8->backend==&adreno_gen8_backend&&gen8->gmu_chipid==0x8000100U&&
		gen8->family==ADRENO_8XX_GEN1&&gen8->hfi_version==2U,
		"resolve Gen8 hardware and firmware data through the chip catalog");
	check(!adreno_info_lookup(0U)&&!adreno_info_lookup(UINT32_MAX),
		"reject unknown chip IDs before selecting hardware operations");
	check(gen6&&gen6->backend->paint&&gen6->backend->paint_isa==6U&&
		gen8&&gen8->backend->paint&&gen8->backend->paint_isa==7U,
		"paint binaries follow catalog backends without changing the Gen8 ISA");
	check(gen6_paint_packets(0x06030001U),
		"legacy GMU catalog emits Gen6 paint registers without newer thread packets");
	check(gen6_paint_packets(0x06090000U),
		"block GMU catalog emits Gen6 LPAC mirrors and invalidates cached pipeline changes");
	check(gen7_paint_packets(),"A740 catalog selects Gen7 paint on BR with Gen7 dispatch registers");
	cfg.mmio[0]=(adreno_mmio){.base=(void*)m->regs,.size=sizeof(m->regs)};
	cfg.ring=(adreno_mem){.cpu=zalloc(32768U),.size=32768U,.iova=0x100000U,.cpu_coherent=true};
	cfg.memstore=(adreno_mem){.cpu=zalloc(4096U),.size=4096U,.iova=0x110000U,.cpu_coherent=true};
	if(!cfg.ring.cpu||!cfg.memstore.cpu){error=ENOMEM;goto out;}
	cfg.info=NULL;
	check(adreno_exec_init(&m->exec,&cfg)==EINVAL&&!m->power,
		"reject absent backend identity without requesting power");
	cfg.info=&info;
	error=adreno_exec_init(&m->exec,&cfg);
	check(!error,"validate another register map without Gen8-only memory allocations");
	if(error)goto out;
	error=adreno_exec_start(&m->exec);
	check(!error&&m->power&&m->starts==1U,
		"dispatch CP startup without invoking an absent GMU or HFI");
	if(error)goto out;
	error=adreno_exec_nop(&m->exec,&sequence);
	const uint32_t*ring=cfg.ring.cpu;
	check(!error&&sequence==1U&&m->regs[0x11U]==4U&&ring[0]==0xc0100001U&&
		ring[2]==0x12345678U&&ring[3]==sequence,
		"use backend packet, fence length and ring registers for submission");
	check(!adreno_exec_wait(&m->exec,sequence,10U)&&m->exec.completed==sequence&&
		!m->regs[0x12U]&&m->regs[0x13U]==BIT(6),
		"retire fences through the selected interrupt map and acknowledgment");
	m->regs[0x12U]=BIT(9);
	check(adreno_exec_irq(&m->exec)&&m->exec.irq_error==BIT(9),
		"propagate backend fault bits to the shared submission state");
	check(adreno_exec_blit_wait(&m->exec,NULL,10U)==ENOTSUP&&
		adreno_gfx2d_register(&m->exec,NULL)==ENOTSUP&&
		adreno_gfx2d_prepare(&m->exec,NULL)==ENOTSUP&&
		adreno_gfx2d_test_batch(&m->exec,NULL,1U)==ENOTSUP,
		"reject rendering when the backend has no command or shader implementation");
	check(!adreno_exec_stop(&m->exec)&&!m->power&&m->idles==1U,
		"drain the selected backend and release its power vote");
out:
	free(cfg.ring.cpu),free(cfg.memstore.cpu),free(m);
	log_info("Adreno backend self test: %u passed, %u failed",passed,failed);
	return error?:failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_backend,"adreno-backend","Adreno backend dispatch",adreno_backend_selftest,SELFTEST_DEFAULT);
