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
	.rptr=0x10U,.wptr=0x11U,.int_status=0x12U,.int_clear=0x13U,
	.irq_fence=BIT(6),.irq_fault=BIT(9),.packet=packet,
	.validate=validate,.cp_start=cp_start,.idle=idle,.fence=fence,
};
static const adreno_info info={.family=ADRENO_3XX,.gmu=ADRENO_GMU_NONE,.backend=&backend};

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
		gen8&&gen8->backend->paint&&!gen8->backend->paint_isa,
		"paint binaries follow catalog backends without changing the Gen8 ISA");
	cfg.mmio[0]=(adreno_mmio){.base=(void*)m->regs,.size=sizeof(m->regs)};
	cfg.ring=(adreno_mem){.cpu=zalloc(32768U),.size=32768U,.iova=0x100000U};
	cfg.memstore=(adreno_mem){.cpu=zalloc(4096U),.size=4096U,.iova=0x110000U};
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
		adreno_gfx2d_register(&m->exec,NULL)==ENOTSUP,
		"reject rendering when the backend has no command or shader implementation");
	check(!adreno_exec_stop(&m->exec)&&!m->power&&m->idles==1U,
		"drain the selected backend and release its power vote");
out:
	free(cfg.ring.cpu),free(cfg.memstore.cpu),free(m);
	log_info("Adreno backend self test: %u passed, %u failed",passed,failed);
	return error?:failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_backend,"adreno-backend","Adreno backend dispatch",adreno_backend_selftest,SELFTEST_DEFAULT);
