// SPDX-License-Identifier: GPL-2.0-only
/*
 * Venus 4xx (SDM845) register sequences: power, boot, doorbell, interrupts,
 * power collapse and the AXI halt. Offsets and order: Linux venus
 * hfi_venus_io.h, hfi_venus.c (venus_run, venus_boot_core, venus_isr,
 * venus_halt_axi, venus_suspend_3xx) and pm_helpers.c (core_power_v4,
 * poweron_coreid, poweroff_coreid, vcodec_control_v4 without GDSC hardware
 * mode, which the power-domain API here does not offer).
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<kernel/core/log.h>
#include"vcodec-internal.h"

#define CPU_CS 0xd2000U
#define CPU_CS_A2HSOFTINTCLR (CPU_CS+0x1cU)
#define CTRL_INIT (CPU_CS+0x48U)
#define CPU_CS_SCIACMDARG0 (CPU_CS+0x4cU)
#define SCIACMDARG0_ERROR 0xfeU
#define SCIACMDARG0_UC_REGION_BAD 0x4U
#define SCIACMDARG0_PC_READY BIT(8)
#define SCIACMDARG0_IDLE_MSG BIT(30)
#define CPU_CS_SCIACMDARG1 (CPU_CS+0x50U)
#define CPU_CS_SCIACMDARG2 (CPU_CS+0x54U)
#define SFR_ADDR (CPU_CS+0x5cU)
#define UC_REGION_ADDR (CPU_CS+0x64U)
#define UC_REGION_SIZE (CPU_CS+0x68U)

#define CPU_IC 0xdf000U
#define CPU_IC_SOFTINT (CPU_IC+0x18U)
#define CPU_IC_SOFTINT_H2A BIT(15)

#define WRAPPER 0xe0000U
#define WRAPPER_HW_VERSION (WRAPPER+0x00U)
#define WRAPPER_INTR_STATUS (WRAPPER+0x0cU)
#define WRAPPER_INTR_A2H 0x4U
#define WRAPPER_INTR_WATCHDOG 0x10U
#define WRAPPER_INTR_MASK (WRAPPER+0x10U)
#define WRAPPER_INTR_MASK_A2HVCODEC 0x8U
#define WRAPPER_INTR_CLEAR (WRAPPER+0x14U)
#define WRAPPER_VCODEC0_MMCC_POWER_STATUS (WRAPPER+0x90U)
#define WRAPPER_VCODEC0_MMCC_POWER_CONTROL (WRAPPER+0x94U)
#define WRAPPER_VCODEC1_MMCC_POWER_STATUS (WRAPPER+0x110U)
#define WRAPPER_VCODEC1_MMCC_POWER_CONTROL (WRAPPER+0x114U)
#define WRAPPER_CPU_AXI_HALT (WRAPPER+0x2008U)
#define WRAPPER_CPU_AXI_HALT_HALT BIT(16)
#define WRAPPER_CPU_AXI_HALT_STATUS (WRAPPER+0x200cU)
#define WRAPPER_CPU_AXI_HALT_IDLE BIT(24)
#define WRAPPER_CPU_STATUS (WRAPPER+0x2014U)
#define WRAPPER_CPU_STATUS_WFI BIT(0)

#define BOOT_TRIES 100U
#define AXI_HALT_TIMEOUT_US 500000U
#define COLLAPSE_POLLS 100U

static const char*const core_clocks[]={"core","iface","bus"};

typedef struct venus4_codec{
	const char*domain,*clocks[2];
	uint32_t control,status;
}venus4_codec;

static const venus4_codec codecs[]={
	{"vcodec0",{"vcodec0_core","vcodec0_bus"},WRAPPER_VCODEC0_MMCC_POWER_CONTROL,WRAPPER_VCODEC0_MMCC_POWER_STATUS},
	{"vcodec1",{"vcodec1_core","vcodec1_bus"},WRAPPER_VCODEC1_MMCC_POWER_CONTROL,WRAPPER_VCODEC1_MMCC_POWER_STATUS},
};

/* vcodec_control_v4: the host holds the codec power (0) or hands it to the firmware (1). */
static int codec_hold(vcodec_core*core,const venus4_codec*c,bool hold){
	uint32_t value;
	vcodec_writel(core,c->control,hold?0:1);
	return vcodec_poll(core,c->status,BIT(1),hold?BIT(1):0,1,100,&value);
}

static void codec_off(vcodec_core*core,const venus4_codec*c){
	(void)codec_hold(core,c,true);
	(void)vcodec_res_clock(core,c->clocks[1],false);
	(void)vcodec_res_clock(core,c->clocks[0],false);
	(void)codec_hold(core,c,false);
	(void)vcodec_res_domain(core,c->domain,false);
}

static int codec_on(vcodec_core*core,const venus4_codec*c){
	int r;
	if((r=vcodec_res_domain(core,c->domain,true)))return r;
	if((r=codec_hold(core,c,true)))goto off;
	if((r=vcodec_res_clock(core,c->clocks[0],true)))goto off;
	if((r=vcodec_res_clock(core,c->clocks[1],true)))goto off;
	if(!(r=codec_hold(core,c,false)))return 0;
off:
	codec_off(core,c);
	return r;
}

static void core_off(vcodec_core*core,size_t clocks){
	while(clocks--)(void)vcodec_res_clock(core,core_clocks[clocks],false);
	(void)vcodec_res_resets(core,true);
	(void)vcodec_res_resets(core,false);
	(void)vcodec_res_domain(core,"venus",false);
}

static int venus4_power_on(vcodec_core*core){
	size_t clocks=0,codec=0;
	int r;
	/* core_power_v4: the controller domain, its resets, then its clocks */
	if((r=vcodec_res_domain(core,"venus",true)))return r;
	(void)vcodec_res_resets(core,true);
	(void)vcodec_res_resets(core,false);
	for(;clocks<ARRAY_SIZE(core_clocks);clocks++)
		if((r=vcodec_res_clock(core,core_clocks[clocks],true)))goto fail;
	for(;codec<ARRAY_SIZE(codecs);codec++)
		if((r=codec_on(core,&codecs[codec])))goto fail;
	return 0;
fail:
	while(codec--)codec_off(core,&codecs[codec]);
	core_off(core,clocks);
	return r;
}

/* venus_halt_axi (Venus 4xx), then the codecs and the controller. */
static void venus4_power_off(vcodec_core*core){
	uint32_t value=vcodec_readl(core,WRAPPER_CPU_AXI_HALT);
	vcodec_writel(core,WRAPPER_CPU_AXI_HALT,value|WRAPPER_CPU_AXI_HALT_HALT);
	if(vcodec_poll(core,WRAPPER_CPU_AXI_HALT_STATUS,WRAPPER_CPU_AXI_HALT_IDLE,WRAPPER_CPU_AXI_HALT_IDLE,1,AXI_HALT_TIMEOUT_US,&value))
		dev_warn(core->dev,"AXI halt timed out (status %#x)",value);
	for(size_t codec=0;codec<ARRAY_SIZE(codecs);codec++)codec_off(core,&codecs[codec]);
	core_off(core,ARRAY_SIZE(core_clocks));
}

static int venus4_boot(vcodec_core*core){
	uint32_t status=0,version;
	unsigned tries;
	if(!core->queue_iova||core->queue_iova>UINT32_MAX||core->sfr_iova>UINT32_MAX)return EINVAL;
	/* venus_run */
	vcodec_writel(core,UC_REGION_ADDR,(uint32_t)core->queue_iova);
	vcodec_writel(core,UC_REGION_SIZE,vcodec_uc_region_size(core->soc));
	vcodec_writel(core,CPU_CS_SCIACMDARG2,(uint32_t)core->queue_iova);
	vcodec_writel(core,CPU_CS_SCIACMDARG1,1);
	if(core->sfr_iova)vcodec_writel(core,SFR_ADDR,(uint32_t)core->sfr_iova);
	/* venus_boot_core */
	vcodec_writel(core,WRAPPER_INTR_MASK,WRAPPER_INTR_MASK_A2HVCODEC);
	vcodec_writel(core,CTRL_INIT,1);
	for(tries=0;tries<BOOT_TRIES;tries++){
		status=vcodec_readl(core,CPU_CS_SCIACMDARG0);
		if((status&SCIACMDARG0_ERROR)==SCIACMDARG0_UC_REGION_BAD){
			dev_warn(core->dev,"firmware rejected the UC region (status %#x)",status);
			return EINVAL;
		}
		if(status)break;
		vcodec_delay_us(core,500);
	}
	if(!status){
		dev_warn(core->dev,"VPU did not come up after %u polls",BOOT_TRIES);
		return ETIMEDOUT;
	}
	version=vcodec_readl(core,WRAPPER_HW_VERSION);
	dev_debug(core->dev,"Venus hardware %u.%u.%u",(version>>28)&0x7U,(version>>16)&0xfffU,version&0xffffU);
	return 0;
}

static void venus4_doorbell(vcodec_core*core){
	vcodec_writel(core,CPU_IC_SOFTINT,CPU_IC_SOFTINT_H2A);
}

static uint32_t venus4_irq_status(vcodec_core*core){
	uint32_t status=vcodec_readl(core,WRAPPER_INTR_STATUS),bits=0;
	if(status&(WRAPPER_INTR_A2H|SCIACMDARG0_IDLE_MSG))bits|=VCODEC_IRQ_MSG;
	if(status&WRAPPER_INTR_WATCHDOG)bits|=VCODEC_IRQ_WATCHDOG;
	vcodec_writel(core,CPU_CS_A2HSOFTINTCLR,1);
	vcodec_writel(core,WRAPPER_INTR_CLEAR,status);
	return bits;
}

/* venus_suspend_3xx after SYS_PC_PREP went out: WFI and PC_READY together. */
static int venus4_prepare_collapse(vcodec_core*core){
	for(unsigned polls=0;polls<=COLLAPSE_POLLS;polls++){
		if((vcodec_readl(core,WRAPPER_CPU_STATUS)&WRAPPER_CPU_STATUS_WFI)&&
			(vcodec_readl(core,CPU_CS_SCIACMDARG0)&SCIACMDARG0_PC_READY))return 0;
		if(polls<COLLAPSE_POLLS)vcodec_delay_us(core,1500);
	}
	return EAGAIN;
}

const vcodec_vpu_ops vcodec_vpu_venus4={
	.name="venus4",
	.regs_min=WRAPPER_CPU_STATUS+4U,
	.power_on=venus4_power_on,
	.power_off=venus4_power_off,
	.boot=venus4_boot,
	.raise_doorbell=venus4_doorbell,
	.irq_status=venus4_irq_status,
	.prepare_collapse=venus4_prepare_collapse,
};
