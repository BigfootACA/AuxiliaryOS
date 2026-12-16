// SPDX-License-Identifier: GPL-2.0-only
/*
 * Iris VPU 3.0 (SM8550), 3.3 (SM8650) and 3.5 (SM8750) register sequences:
 * power, boot, doorbell, interrupts and power collapse. Offsets and order:
 * Linux iris_vpu_common.c, iris_vpu3x.c, iris_vpu_register_defines.h. The
 * generations differ only where the SoC table's quirks say:
 * VCODEC_Q_NOC_LPI_RETRY (3.3, 3.5) retries the MNoC low-power handshake
 * when the codec core powers off, VCODEC_Q_NOC_CORE_RESET (3.3) resets the
 * MVP NoC with the controller, VCODEC_Q_FREERUN_CLOCKS (3.5) runs from the
 * free-running clocks with the video-ctl NoC handshake, and
 * VCODEC_Q_VPU35_SPARE (3.5) sets WRAPPER_SPARE_0 before the boot.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<kernel/core/log.h>
#include"vcodec-internal.h"

#define CPU_CS 0xa0000U
#define CPU_CS_A2HSOFTINTCLR (CPU_CS+0x1cU)
#define CTRL_INIT (CPU_CS+0x48U)
#define CTRL_STATUS (CPU_CS+0x4cU)
#define CTRL_STATUS_ERROR 0xfeU
#define CTRL_STATUS_UC_REGION_BAD 0x4U
#define CTRL_STATUS_PC_READY BIT(8)
#define CTRL_STATUS_IDLE_MSG BIT(30)
#define QTBL_INFO (CPU_CS+0x50U)
#define QTBL_ADDR (CPU_CS+0x54U)
#define CPU_CS_SCIACMDARG3 (CPU_CS+0x58U)
#define SFR_ADDR (CPU_CS+0x5cU)
#define UC_REGION_ADDR (CPU_CS+0x64U)
#define UC_REGION_SIZE (CPU_CS+0x68U)
#define CPU_CS_H2XSOFTINTEN (CPU_CS+0x148U)
#define CPU_IC_SOFTINT (CPU_CS+0x150U)
#define CPU_CS_AHB_BRIDGE_SYNC_RESET (CPU_CS+0x160U)
#define CORE_BRIDGE_SW_RESET BIT(0)
#define CORE_BRIDGE_HW_RESET_DISABLE BIT(1)
#define CPU_CS_X2RPMH (CPU_CS+0x168U)
#define X2RPMH_MASK_ALL 0x3U

#define WRAPPER 0xb0000U
#define WRAPPER_INTR_STATUS (WRAPPER+0x0cU)
#define WRAPPER_INTR_A2H BIT(2)
#define WRAPPER_INTR_WATCHDOG BIT(3)
#define WRAPPER_INTR_MASK (WRAPPER+0x10U)
#define WRAPPER_DEBUG_BRIDGE_LPI_CONTROL (WRAPPER+0x54U)
#define WRAPPER_DEBUG_BRIDGE_LPI_STATUS (WRAPPER+0x58U)
#define WRAPPER_CPU_NOC_LPI_CONTROL (WRAPPER+0x5cU)
#define WRAPPER_CPU_NOC_LPI_STATUS (WRAPPER+0x60U)
#define WRAPPER_SPARE_0 (WRAPPER+0x78U)
#define WRAPPER_CORE_POWER_STATUS (WRAPPER+0x80U)
#define WRAPPER_CORE_CLOCK_CONFIG (WRAPPER+0x88U)

#define WRAPPER_TZ 0xc0000U
#define WRAPPER_TZ_CPU_STATUS (WRAPPER_TZ+0x10U)
#define WRAPPER_TZ_CTL_AXI_CLOCK_CONFIG (WRAPPER_TZ+0x14U)
#define CTL_AXI_CLK_HALT BIT(0)
#define CTL_CLK_HALT BIT(1)
#define WRAPPER_TZ_QNS4PDXFIFO_RESET (WRAPPER_TZ+0x18U)

#define AON 0xe0000U
#define AON_MVP_NOC_LPI_CONTROL (AON+0x00U)
#define AON_MVP_NOC_LPI_STATUS (AON+0x04U)
#define AON_MVP_NOC_CORE_SW_RESET (AON+0x18U)
#define AON_MVP_NOC_CORE_CLK_CONTROL (AON+0x20U)
#define AON_SPARE (AON+0x28U)
#define AON_VIDEO_CTL_NOC_LPI_CONTROL (AON+0x2cU)
#define AON_VIDEO_CTL_NOC_LPI_STATUS (AON+0x30U)
#define NOC_LPI_DONE BIT(0)
#define NOC_LPI_BUSY (BIT(1)|BIT(2))	/* denied or still active */

#define AON_MVP_NOC_RESET_REQ 0x1f000U
#define AON_MVP_NOC_RESET_ACK 0x1f004U
#define VCODEC_SS_IDLE_STATUSN 0x70U

#define BOOT_TRIES 1000U
#define LPI_TRIES 1000U

typedef struct iris_step{
	vcodec_res_kind kind;
	const char*name;
}iris_step;

/* Controller first, then the codec core (iris_vpu_power_on_controller, _hw). */
static const iris_step power_vpu3[]={
	{VCODEC_RES_DOMAIN,"venus"},
	{VCODEC_RES_RESET,NULL},
	{VCODEC_RES_CLOCK,"iface"},
	{VCODEC_RES_CLOCK,"core"},
	{VCODEC_RES_DOMAIN,"vcodec0"},
	{VCODEC_RES_CLOCK,"vcodec0_core"},
};
/* iris_vpu35_vpu4x_power_on_controller, iris_vpu35_power_on_hw */
static const iris_step power_vpu35[]={
	{VCODEC_RES_DOMAIN,"venus"},
	{VCODEC_RES_CLOCK,"iface1"},
	{VCODEC_RES_CLOCK,"core_freerun"},
	{VCODEC_RES_CLOCK,"core"},
	{VCODEC_RES_DOMAIN,"vcodec0"},
	{VCODEC_RES_CLOCK,"iface"},
	{VCODEC_RES_CLOCK,"vcodec0_core_freerun"},
	{VCODEC_RES_CLOCK,"vcodec0_core"},
};

static int step(vcodec_core*core,const iris_step*s,bool on){
	if(s->kind==VCODEC_RES_DOMAIN)return vcodec_res_domain(core,s->name,on);
	return vcodec_res_clock(core,s->name,on);
}

static void steps_off(vcodec_core*core,const iris_step*s,size_t n){
	while(n--)if(s[n].kind!=VCODEC_RES_RESET)(void)step(core,&s[n],false);
}

/* reset_control_bulk_reset() of the table's resets. */
static int pulse_resets(vcodec_core*core){
	int r=vcodec_res_resets(core,true);
	vcodec_delay_us(core,1);
	int d=vcodec_res_resets(core,false);
	return r?:d;
}

static int iris3_power_on(vcodec_core*core){
	bool vpu35=core->soc->quirks&VCODEC_Q_FREERUN_CLOCKS;
	const iris_step*s=vpu35?power_vpu35:power_vpu3;
	size_t n=vpu35?ARRAY_SIZE(power_vpu35):ARRAY_SIZE(power_vpu3);
	uint32_t mask;
	int r;
	for(size_t i=0;i<n;i++){
		if(s[i].kind==VCODEC_RES_RESET)r=pulse_resets(core);
		else r=step(core,&s[i],true);
		if(r){
			steps_off(core,s,i);
			return r;
		}
	}
	/* iris_vpu_set_preset_registers, iris_vpu_interrupt_init */
	vcodec_writel(core,WRAPPER_CORE_CLOCK_CONFIG,0);
	mask=vcodec_readl(core,WRAPPER_INTR_MASK);
	vcodec_writel(core,WRAPPER_INTR_MASK,mask&~(WRAPPER_INTR_WATCHDOG|WRAPPER_INTR_A2H));
	return 0;
}

static int poll_any(vcodec_core*core,uint32_t offset,uint32_t mask,unsigned interval_us,unsigned timeout_us){
	for(unsigned waited=0;;waited+=interval_us){
		if(vcodec_readl(core,offset)&mask)return 0;
		if(waited>=timeout_us)return ETIMEDOUT;
		vcodec_delay_us(core,interval_us);
	}
}

static void bridge_reset(vcodec_core*core){
	vcodec_writel(core,CPU_CS_AHB_BRIDGE_SYNC_RESET,CORE_BRIDGE_SW_RESET|CORE_BRIDGE_HW_RESET_DISABLE);
	vcodec_writel(core,CPU_CS_AHB_BRIDGE_SYNC_RESET,CORE_BRIDGE_HW_RESET_DISABLE);
	vcodec_writel(core,CPU_CS_AHB_BRIDGE_SYNC_RESET,0);
}

/* Ask a NoC port for low power until it is done or neither denies nor is busy. */
static void lpi_handshake(vcodec_core*core,uint32_t control,uint32_t status,unsigned settle_us){
	uint32_t value=0;
	for(unsigned tries=0;tries<LPI_TRIES;tries++){
		vcodec_writel(core,control,1);
		vcodec_delay_us(core,settle_us);
		value=vcodec_readl(core,status);
		if((value&NOC_LPI_DONE)||!(value&NOC_LPI_BUSY))return;
		vcodec_writel(core,control,0);
		vcodec_delay_us(core,settle_us);
	}
	dev_warn(core->dev,"NoC low-power handshake at %#x timed out (status %#x)",control,value);
}

/* The codec core: drain the pipes and quiesce its NoC unless firmware collapsed it already. */
static void power_off_hw(vcodec_core*core){
	bool vpu35=core->soc->quirks&VCODEC_Q_FREERUN_CLOCKS;
	uint32_t value;
	if(!(vcodec_readl(core,WRAPPER_CORE_POWER_STATUS)&BIT(1)))goto off;
	if(vcodec_readl(core,WRAPPER_CORE_CLOCK_CONFIG))vcodec_writel(core,WRAPPER_CORE_CLOCK_CONFIG,0);
	for(uint32_t i=0;i<core->soc->num_vpp;i++)
		if(vcodec_poll(core,VCODEC_SS_IDLE_STATUSN+4U*i,BIT(22),BIT(22),2000,20000,&value))goto off;
	if(core->soc->quirks&VCODEC_Q_NOC_LPI_RETRY){
		lpi_handshake(core,AON_MVP_NOC_LPI_CONTROL,AON_MVP_NOC_LPI_STATUS,15);
		if(vcodec_poll(core,AON_MVP_NOC_LPI_STATUS,NOC_LPI_DONE,NOC_LPI_DONE,200,2000,&value))goto off;
		vcodec_writel(core,AON_MVP_NOC_LPI_CONTROL,0);
	}else{
		vcodec_writel(core,AON_MVP_NOC_RESET_REQ,BIT(0)|BIT(1));
		if(poll_any(core,AON_MVP_NOC_RESET_ACK,0x3U,200,2000))goto off;
		vcodec_writel(core,AON_MVP_NOC_RESET_REQ,0);
		if(vcodec_poll(core,AON_MVP_NOC_RESET_ACK,0x3U,0,200,2000,&value))goto off;
	}
	bridge_reset(core);
off:
	(void)vcodec_res_clock(core,"vcodec0_core",false);
	(void)vcodec_res_domain(core,"vcodec0",false);
	if(vpu35){
		(void)vcodec_res_clock(core,"vcodec0_core_freerun",false);
		(void)vcodec_res_clock(core,"iface",false);
	}
}

static int axi_halt(vcodec_core*core){
	uint32_t value;
	int r;
	if((r=vcodec_poll(core,WRAPPER_CPU_NOC_LPI_STATUS,NOC_LPI_DONE,NOC_LPI_DONE,200,2000,&value)))return r;
	vcodec_writel(core,WRAPPER_DEBUG_BRIDGE_LPI_CONTROL,0);
	if((r=vcodec_poll(core,WRAPPER_DEBUG_BRIDGE_LPI_STATUS,~0U,0,200,2000,&value)))return r;
	vcodec_writel(core,WRAPPER_TZ_CTL_AXI_CLOCK_CONFIG,CTL_AXI_CLK_HALT|CTL_CLK_HALT);
	vcodec_writel(core,WRAPPER_TZ_QNS4PDXFIFO_RESET,1);
	vcodec_writel(core,WRAPPER_TZ_QNS4PDXFIFO_RESET,0);
	vcodec_writel(core,WRAPPER_TZ_CTL_AXI_CLOCK_CONFIG,0);
	return 0;
}

static void set_bits(vcodec_core*core,uint32_t offset,uint32_t set,uint32_t clear){
	vcodec_writel(core,offset,(vcodec_readl(core,offset)|set)&~clear);
}

/* VPU 3.3: halt and reset the MVP NoC around the controller (xo) reset. */
static void noc_core_reset(vcodec_core*core){
	uint32_t value;
	(void)pulse_resets(core);
	set_bits(core,AON_MVP_NOC_CORE_CLK_CONTROL,BIT(0),0);
	set_bits(core,AON_MVP_NOC_CORE_SW_RESET,BIT(0),0);
	if(vcodec_poll(core,AON_SPARE,BIT(0),0,1000,50000,&value))return;
	set_bits(core,AON_SPARE,BIT(1),0);
	(void)vcodec_res_controller_resets(core,true);
	set_bits(core,AON_MVP_NOC_CORE_SW_RESET,0,BIT(0));
	vcodec_delay_us(core,80);
	(void)vcodec_res_controller_resets(core,false);
	vcodec_writel(core,AON_SPARE,0);
	set_bits(core,AON_MVP_NOC_CORE_CLK_CONTROL,0,BIT(0));
}

static void power_off_controller(vcodec_core*core){
	uint32_t quirks=core->soc->quirks,value;
	vcodec_writel(core,CPU_CS_X2RPMH,X2RPMH_MASK_ALL);
	if(quirks&VCODEC_Q_FREERUN_CLOCKS){
		/* iris_vpu35_vpu4x_power_off_controller */
		vcodec_writel(core,WRAPPER_CPU_NOC_LPI_CONTROL,1);
		if(vcodec_poll(core,WRAPPER_CPU_NOC_LPI_STATUS,NOC_LPI_DONE,NOC_LPI_DONE,200,2000,&value))goto off;
		vcodec_writel(core,WRAPPER_CPU_NOC_LPI_CONTROL,0);
		lpi_handshake(core,AON_VIDEO_CTL_NOC_LPI_CONTROL,AON_VIDEO_CTL_NOC_LPI_STATUS,10);
		if(vcodec_poll(core,AON_VIDEO_CTL_NOC_LPI_STATUS,NOC_LPI_DONE,NOC_LPI_DONE,200,2000,&value))goto off;
		vcodec_writel(core,AON_VIDEO_CTL_NOC_LPI_CONTROL,0);
		vcodec_writel(core,WRAPPER_DEBUG_BRIDGE_LPI_CONTROL,0);
		(void)vcodec_poll(core,WRAPPER_DEBUG_BRIDGE_LPI_STATUS,~0U,0,200,2000,&value);
off:
		(void)vcodec_res_clock(core,"core",false);
		(void)vcodec_res_clock(core,"core_freerun",false);
		(void)vcodec_res_clock(core,"iface1",false);
		(void)vcodec_res_domain(core,"venus",false);
		(void)pulse_resets(core);
		return;
	}
	if(!(quirks&VCODEC_Q_NOC_CORE_RESET)){
		/* iris_vpu_power_off_controller: the MVP NoC goes to low power first. */
		vcodec_writel(core,AON_MVP_NOC_LPI_CONTROL,1);
		if(vcodec_poll(core,AON_MVP_NOC_LPI_STATUS,NOC_LPI_DONE,NOC_LPI_DONE,200,2000,&value))goto ctrl_off;
	}
	vcodec_writel(core,WRAPPER_CPU_NOC_LPI_CONTROL,1);
	if(axi_halt(core))goto ctrl_off;
	if(quirks&VCODEC_Q_NOC_CORE_RESET)noc_core_reset(core);
ctrl_off:
	(void)vcodec_res_clock(core,"core",false);
	if(quirks&VCODEC_Q_NOC_CORE_RESET){
		(void)vcodec_res_domain(core,"venus",false);
		(void)vcodec_res_clock(core,"iface",false);
	}else{
		(void)vcodec_res_clock(core,"iface",false);
		(void)vcodec_res_domain(core,"venus",false);
	}
}

static void iris3_power_off(vcodec_core*core){
	power_off_hw(core);
	power_off_controller(core);
}

static int iris3_boot(vcodec_core*core){
	uint32_t status=0;
	unsigned tries;
	if(!core->queue_iova||core->queue_iova>UINT32_MAX||core->sfr_iova>UINT32_MAX-1U)return EINVAL;
	/* iris_vpu_setup_ucregion_memory_map */
	vcodec_writel(core,UC_REGION_ADDR,(uint32_t)core->queue_iova);
	vcodec_writel(core,UC_REGION_SIZE,vcodec_uc_region_size(core->soc));
	vcodec_writel(core,QTBL_ADDR,(uint32_t)core->queue_iova);
	vcodec_writel(core,QTBL_INFO,1);
	/* The SFR address carries the firmware architecture, 1 for the gen2 LX core. */
	if(core->sfr_iova)vcodec_writel(core,SFR_ADDR,(uint32_t)core->sfr_iova+1U);
	if(core->soc->quirks&VCODEC_Q_VPU35_SPARE)vcodec_writel(core,WRAPPER_SPARE_0,1);
	/* iris_vpu_boot_firmware */
	vcodec_writel(core,CTRL_INIT,1);
	vcodec_writel(core,CPU_CS_SCIACMDARG3,1);
	for(tries=0;tries<BOOT_TRIES;tries++){
		status=vcodec_readl(core,CTRL_STATUS);
		if((status&CTRL_STATUS_ERROR)==CTRL_STATUS_UC_REGION_BAD){
			dev_warn(core->dev,"firmware rejected the UC region (status %#x)",status);
			return EINVAL;
		}
		if(status)break;
		vcodec_delay_us(core,50);
	}
	if(!status){
		dev_warn(core->dev,"VPU did not come up after %u polls",BOOT_TRIES);
		return ETIMEDOUT;
	}
	vcodec_writel(core,CPU_CS_H2XSOFTINTEN,1);
	vcodec_writel(core,CPU_CS_X2RPMH,0);
	/* iris_vpu_set_hwmode; the GDSC stays under software control here. */
	bridge_reset(core);
	return 0;
}

static void iris3_doorbell(vcodec_core*core){
	vcodec_writel(core,CPU_IC_SOFTINT,1);
}

static uint32_t iris3_irq_status(vcodec_core*core){
	uint32_t status=vcodec_readl(core,WRAPPER_INTR_STATUS),bits=0;
	if(status&(WRAPPER_INTR_A2H|CTRL_STATUS_IDLE_MSG))bits|=VCODEC_IRQ_MSG;
	if(status&WRAPPER_INTR_WATCHDOG)bits|=VCODEC_IRQ_WATCHDOG;
	vcodec_writel(core,CPU_CS_A2HSOFTINTCLR,1);
	return bits;
}

/* iris_vpu_prepare_pc after SYS_PC_PREP went out: PC_READY, then WFI. */
static int iris3_prepare_collapse(vcodec_core*core){
	uint32_t value;
	if(vcodec_readl(core,CTRL_STATUS)&CTRL_STATUS_PC_READY)return 0;
	if(vcodec_poll(core,CTRL_STATUS,CTRL_STATUS_PC_READY,CTRL_STATUS_PC_READY,250,2500,&value)||
		vcodec_poll(core,WRAPPER_TZ_CPU_STATUS,BIT(0),BIT(0),250,2500,&value))return EAGAIN;
	return 0;
}

const vcodec_vpu_ops vcodec_vpu_iris3={
	.name="iris3",
	.regs_min=AON_VIDEO_CTL_NOC_LPI_STATUS+4U,
	.power_on=iris3_power_on,
	.power_off=iris3_power_off,
	.boot=iris3_boot,
	.raise_doorbell=iris3_doorbell,
	.irq_status=iris3_irq_status,
	.prepare_collapse=iris3_prepare_collapse,
};
