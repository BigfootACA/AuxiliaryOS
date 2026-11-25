/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC power, clock, and bus-state control. */

#include "sdhci-msm.h"

void qcom_sdhci_wait_pause(void)
{
	if(sched_is_enabled()&&timer_is_initialized()&&task_current()&&
		!cpu_get_current()->atomic_depth)
		task_msleep(1);
	else task_yield_if_safe();
}

#ifdef CONFIG_FULL_SELFTEST
void qcom_sdhci_test_set_reset_hook(qcom_sdhci *sdhci,
	int(*hook)(qcom_sdhci *sdhci,uint8_t mask)){
	if(sdhci)__atomic_store_n(&sdhci->test_reset_hook,hook,__ATOMIC_RELEASE);
}
#endif

static bool qcom_power_state_matches(qcom_sdhci *sdhci,uint32_t request)
{
	bool matches;
	uintn_t flags=spinlock_lock_irqsave(&sdhci->pwr_lock);
	matches=!!((request&sdhci->curr_pwr_state)||(request&sdhci->curr_io_level));
	spinlock_unlock_irqrestore(&sdhci->pwr_lock,flags);
	return matches;
}

void qcom_sdhci_update_pad_voltage(qcom_sdhci *sdhci,uint32_t io_level)
{
	uint32_t config;
	if(!(io_level&(REQ_IO_LOW|REQ_IO_HIGH)))return;
	config=qcom_core_read(sdhci,sdhci->offsets->vendor_spec);
	config|=CORE_IO_PAD_PWR_SWITCH_EN;
	if((io_level&REQ_IO_HIGH)&&sdhci->supports_3v)config&=~CORE_IO_PAD_PWR_SWITCH;
	else if((io_level&REQ_IO_LOW)||sdhci->supports_1v8)config|=CORE_IO_PAD_PWR_SWITCH;
	qcom_core_write(sdhci,sdhci->offsets->vendor_spec,config);
}

bool qcom_sdhci_handle_power_irq(qcom_sdhci *sdhci)
{
	uint32_t status;
	uint32_t ack=0;
	uint32_t pwr_state=0;
	uint32_t io_level=0;
	uintn_t flags;
	unsigned retry=10;
	if(!sdhci||!sdhci->core_base)return false;
	flags=spinlock_lock_irqsave(&sdhci->pwr_lock);
	status=qcom_core_read(sdhci,sdhci->offsets->pwrctl_status)&CORE_PWRCTL_INT_MASK;
	if(!status){
		spinlock_unlock_irqrestore(&sdhci->pwr_lock,flags);
		return false;
	}
	qcom_core_write(sdhci,sdhci->offsets->pwrctl_clear,status);
	while(retry--&&(qcom_core_read(sdhci,sdhci->offsets->pwrctl_status)&status)){
		qcom_core_write(sdhci,sdhci->offsets->pwrctl_clear,status);
		cpu_relax();
	}
	if(qcom_core_read(sdhci,sdhci->offsets->pwrctl_status)&status)
		dev_warn(sdhci->dev,"unable to clear power status 0x%x",status);
	if(status&CORE_PWRCTL_BUS_ON){
		pwr_state=REQ_BUS_ON;
		io_level=REQ_IO_HIGH;
	}
	if(status&CORE_PWRCTL_BUS_OFF){
		pwr_state=REQ_BUS_OFF;
		io_level=REQ_IO_LOW;
	}
	if(status&CORE_PWRCTL_IO_LOW)io_level=REQ_IO_LOW;
	if(status&CORE_PWRCTL_IO_HIGH)io_level=REQ_IO_HIGH;
	if(status&(CORE_PWRCTL_BUS_ON|CORE_PWRCTL_BUS_OFF))ack|=CORE_PWRCTL_BUS_SUCCESS;
	if(status&(CORE_PWRCTL_IO_LOW|CORE_PWRCTL_IO_HIGH|CORE_PWRCTL_BUS_ON|CORE_PWRCTL_BUS_OFF))ack|=CORE_PWRCTL_IO_SUCCESS;
	qcom_core_write(sdhci,sdhci->offsets->pwrctl_ctl,ack);
	if(pwr_state)sdhci->curr_pwr_state=pwr_state;
	if(io_level)sdhci->curr_io_level=io_level;
	qcom_sdhci_update_pad_voltage(sdhci,io_level);
	spinlock_unlock_irqrestore(&sdhci->pwr_lock,flags);
	return true;
}

bool qcom_sdhci_pwr_irq(unsigned irq,void *arg)
{
	/* The line is this controller's alone; as Linux, always claim it. */
	(void)irq;
	(void)qcom_sdhci_handle_power_irq(arg);
	return true;
}

static int qcom_wait_power(qcom_sdhci *sdhci,uint32_t request)
{
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+QCOM_SDCC_POWER_TIMEOUT_MS:0;
	unsigned spins=QCOM_SDCC_TIMEOUT;
	while(!qcom_power_state_matches(sdhci,request)){
		(void)qcom_sdhci_handle_power_irq(sdhci);
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--)){
			dev_warn(
				sdhci->dev,
				"power IRQ request 0x%x timed out (status 0x%x)",
				request,
				qcom_core_read(sdhci,sdhci->offsets->pwrctl_status)
			);
			return ETIMEDOUT;
		}
		cpu_relax();
	}
	return 0;
}

static int qcom_power_register_write(qcom_sdhci *sdhci,uint8_t value,uint32_t request)
{
	if(qcom_power_state_matches(sdhci,request)){
		qcom_write8(sdhci,SDHCI_POWER_CONTROL,value);
		return 0;
	}
	qcom_write8(sdhci,SDHCI_POWER_CONTROL,value);
	mem_barrier();
	return qcom_wait_power(sdhci,request);
}

static int qcom_set_supplies(qcom_sdhci *sdhci,bool on)
{
	int r;
	if(on){
		if(sdhci->vmmc){
			(void)regulator_set_load(sdhci->vmmc,800000);
			if((r=regulator_enable(sdhci->vmmc)))return r;
		}
		if(sdhci->vqmmc){
			if(sdhci->fixed_1v8)r=regulator_set_voltage(sdhci->vqmmc,1700000,1950000);
			else r=regulator_set_voltage(sdhci->vqmmc,2700000,3600000);
			if(r)goto disable_vmmc;
			(void)regulator_set_load(sdhci->vqmmc,325000);
			if((r=regulator_enable(sdhci->vqmmc)))goto disable_vmmc;
		}
		return 0;
	}
	if(sdhci->vqmmc){
		(void)regulator_set_load(sdhci->vqmmc,0);
		(void)regulator_disable(sdhci->vqmmc);
	}
	if(sdhci->vmmc){
		(void)regulator_set_load(sdhci->vmmc,0);
		(void)regulator_disable(sdhci->vmmc);
	}
	return 0;
	disable_vmmc:
	if(sdhci->vmmc)(void)regulator_disable(sdhci->vmmc);
	return r;
}

static int qcom_set_power(qcom_sdhci *sdhci,bool on)
{
	uint8_t voltage;
	int r;
	int pin_r;
	if(on==sdhci->powered)return 0;
	if(on){
		pin_r=pinctrl_apply_default(sdhci->dev);
		if(pin_r&&pin_r!=ENOENT)return pin_r;
		if((r=qcom_set_supplies(sdhci,true)))return r;
		if(sdhci->fixed_1v8)voltage=SDHCI_POWER_180;
		else if(sdhci->caps&SDHCI_CAN_VDD_300)voltage=SDHCI_POWER_300;
		else voltage=SDHCI_POWER_330;
		r=qcom_power_register_write(sdhci,voltage|SDHCI_POWER_ON,REQ_BUS_ON);
		if(r){
			(void)qcom_set_supplies(sdhci,false);
			return r;
		}
		sdhci->powered=true;
		return 0;
	}
	r=qcom_power_register_write(sdhci,0,REQ_BUS_OFF);
	(void)qcom_set_supplies(sdhci,false);
	sdhci->powered=false;
	pin_r=pinctrl_select_state(sdhci->dev,"sleep");
	if(!r&&pin_r&&pin_r!=ENOENT)r=pin_r;
	return r;
}

static int qcom_set_io_voltage(qcom_sdhci *sdhci,bool low)
{
	uint16_t control;
	uint32_t request=low?REQ_IO_LOW:REQ_IO_HIGH;
	bool changed;
	int r;
	if(low&&!sdhci->supports_1v8)return EINVAL;
	if(!low&&!sdhci->supports_3v)return EINVAL;
	if(sdhci->vqmmc){
		if(low)r=regulator_set_voltage(sdhci->vqmmc,1700000,1950000);
		else r=regulator_set_voltage(sdhci->vqmmc,2700000,3600000);
		if(r)return r;
	}
	control=qcom_read16(sdhci,SDHCI_HOST_CONTROL2);
	changed=!!(control&SDHCI_CTRL_VDD_180)!=low;
	if(low)control|=SDHCI_CTRL_VDD_180;
	else control&=~SDHCI_CTRL_VDD_180;
	qcom_write16(sdhci,SDHCI_HOST_CONTROL2,control);
	mem_barrier();
	if(!sdhci->powered||!changed){
		uintn_t flags=spinlock_lock_irqsave(&sdhci->pwr_lock);
		sdhci->curr_io_level=request;
		qcom_sdhci_update_pad_voltage(sdhci,request);
		spinlock_unlock_irqrestore(&sdhci->pwr_lock,flags);
	}else if((r=qcom_wait_power(sdhci,request)))return r;
	usleep(5000);
	control=qcom_read16(sdhci,SDHCI_HOST_CONTROL2);
	if(!!(control&SDHCI_CTRL_VDD_180)!=low)return EAGAIN;
	return 0;
}

int qcom_sdhci_set_signal_voltage(mmc_host *host,mmc_signal_voltage voltage)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	if(voltage==MMC_SIGNAL_VOLTAGE_180)return qcom_set_io_voltage(sdhci,true);
	if(voltage==MMC_SIGNAL_VOLTAGE_330)return qcom_set_io_voltage(sdhci,false);
	return ENOTSUP;
}

int qcom_sdhci_reset_controller(qcom_sdhci *sdhci,uint8_t mask)
{
	unsigned tries=QCOM_SDCC_TIMEOUT;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+100U:0;
#ifdef CONFIG_FULL_SELFTEST
	int(*hook)(qcom_sdhci*,uint8_t)=__atomic_load_n(
		&sdhci->test_reset_hook,__ATOMIC_ACQUIRE);
	if(hook)return hook(sdhci,mask);
#endif
	qcom_write8(sdhci,SDHCI_SOFTWARE_RESET,mask);
	while(qcom_read8(sdhci,SDHCI_SOFTWARE_RESET)&mask){
		if((deadline&&timer_read_milliseconds()>=deadline)||
			(!deadline&&!--tries))return ETIMEDOUT;
		qcom_sdhci_wait_pause();
	}
	if(mask&SDHCI_RESET_CMD)qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
	if(mask&SDHCI_RESET_ALL)qcom_sdhci_invalidate_tuning(sdhci);
	return 0;
}

/* Linux divides max_clk down to the card clock; older cores have 8 bits. */
uint32_t qcom_sdhci_card_clock_divisor(const qcom_sdhci *sdhci,uint64_t base,unsigned clock)
{
	uint32_t maximum=(sdhci->host_version&0xffU)>=3U?1023U:255U;
	uint32_t divisor;
	if(!base||!clock)return 1;
	divisor=(uint32_t)((base+clock-1)/clock);
	return MAX(MIN(divisor,maximum),1U);
}

uint16_t qcom_sdhci_card_clock_field(const qcom_sdhci *sdhci,uint32_t divisor)
{
	if((sdhci->host_version&0xffU)>=3U)
		return (uint16_t)(((divisor&0x3U)<<6)|((divisor>>2)<<8));
	return (uint16_t)(divisor<<8);
}

static int qcom_enable_card_clock(qcom_sdhci *sdhci,uint16_t field)
{
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+750U:0;
	unsigned spins=QCOM_SDCC_TIMEOUT;
	qcom_write16(sdhci,SDHCI_CLOCK_CONTROL,SDHCI_CLOCK_INT_EN|field);
	while(!(qcom_read16(sdhci,SDHCI_CLOCK_CONTROL)&SDHCI_CLOCK_INT_STABLE)){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		qcom_sdhci_wait_pause();
	}
	qcom_write16(sdhci,SDHCI_CLOCK_CONTROL,SDHCI_CLOCK_INT_EN|SDHCI_CLOCK_CARD_EN|field);
	return 0;
}

static int qcom_sdhci_icc_vote(qcom_sdhci *sdhci,uint64_t rate);

/* OPP requires a quiesced clock for its first vote. */
static int qcom_sdhci_opp_rate(qcom_sdhci *sdhci,uint64_t rate)
{
	bool enabled=!!(sdhci->clocks_enabled&BIT(QCOM_CLK_CORE));
	int r;
	if(enabled)clk_disable_unprepare(sdhci->clocks[QCOM_CLK_CORE]);
	r=device_opp_set_rate(sdhci->opp,rate);
	if(enabled){
		int re=clk_prepare_enable(sdhci->clocks[QCOM_CLK_CORE]);
		if(re)return r?r:re;
	}
	return r;
}

static int qcom_set_clock_rate(qcom_sdhci *sdhci,uint64_t rate,uint64_t *actual)
{
	uint64_t previous=sdhci->current_clock;
	bool increasing=rate>previous;
	int r;
	if(!rate){
		r=qcom_sdhci_icc_vote(sdhci,0);
		if(r)return r;
		if(sdhci->opp){
			r=qcom_sdhci_opp_rate(sdhci,0);
			if(r){
				dev_warn(sdhci->dev,"cannot clear the OPP rate: %s",strerror(r));
				r=clk_set_rate(sdhci->clocks[QCOM_CLK_CORE],0);
			}
		}else r=clk_set_rate(sdhci->clocks[QCOM_CLK_CORE],0);
		if(!r)*actual=0;
		return r;
	}
	if(sdhci->opp){
		r=device_opp_find_ceil(sdhci->opp,rate,&rate);
		if(r)return r;
	}
	if(increasing&&(r=qcom_sdhci_icc_vote(sdhci,rate)))return r;
	if(sdhci->opp)r=qcom_sdhci_opp_rate(sdhci,rate);
	else r=clk_set_rate(sdhci->clocks[QCOM_CLK_CORE],(unsigned)rate);
	if(r){
		if(increasing)(void)qcom_sdhci_icc_vote(sdhci,previous);
		return r;
	}
	if(!increasing&&(r=qcom_sdhci_icc_vote(sdhci,rate))){
		int rollback=sdhci->opp?qcom_sdhci_opp_rate(sdhci,previous):
			clk_set_rate(sdhci->clocks[QCOM_CLK_CORE],(unsigned)previous);
		if(rollback)dev_warn(sdhci->dev,"cannot restore the previous rate: %s",strerror(rollback));
		return r;
	}
	*actual=rate;
	return 0;
}

unsigned int qcom_sdhci_clock_multiplier(const qcom_sdhci *sdhci,
					 unsigned int clock)
{
	/* Linux doubles HS400 only at the HS200 rate or during tuning. */
	if (sdhci->host.timing == MMC_TIMING_UHS_DDR50 ||
	    sdhci->host.timing == MMC_TIMING_MMC_DDR52 ||
	    (sdhci->host.timing == MMC_TIMING_MMC_HS400 &&
	     (clock == 200000000U || sdhci->tuning_done)))
		return 2;
	return 1;
}

static int qcom_set_clock(qcom_sdhci *sdhci,unsigned clock)
{
	uint64_t actual,rate;
	unsigned int mult = qcom_sdhci_clock_multiplier(sdhci, clock);
	uint32_t divisor;
	int r;
	qcom_write16(sdhci,SDHCI_CLOCK_CONTROL,0);
	if(!clock){
		(void)qcom_set_clock_rate(sdhci,0,&actual);
		sdhci->current_clock=0;
		return 0;
	}
	if(clock<QCOM_SDCC_MIN_CLOCK)clock=QCOM_SDCC_MIN_CLOCK;
	rate=(uint64_t)clock*mult;
	if((r=qcom_set_clock_rate(sdhci,rate,&actual)))return r;
	divisor=qcom_sdhci_card_clock_divisor(sdhci,actual,rate);
	if((r=qcom_enable_card_clock(sdhci,qcom_sdhci_card_clock_field(sdhci,divisor))))return r;
	/* The divider can only lose the SDHCI resolution the core does not have. */
	if(actual/divisor>rate)
		dev_warn(sdhci->dev,"card clock over target: %" FMT_U64 " Hz requested %" FMT_U64 " Hz",
			actual/divisor,rate);
	sdhci->current_clock=actual;
	return 0;
}

int qcom_sdhci_set_ios(mmc_host *host,unsigned clock,unsigned width,bool power)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	mmc_signal_voltage voltage;
	uint8_t control;
	int r;
	if(width!=1&&width!=4&&width!=8)return EINVAL;
	if(!power){
		qcom_sdhci_invalidate_tuning(sdhci);
		if((r=qcom_set_clock(sdhci,0)))return r;
		return qcom_set_power(sdhci,false);
	}
	if((r=qcom_set_power(sdhci,true)))return r;
	voltage=sdhci->fixed_1v8?MMC_SIGNAL_VOLTAGE_180:host->signal_voltage;
	if((r=qcom_sdhci_set_signal_voltage(host,voltage)))return r;
	control=qcom_read8(sdhci,SDHCI_HOST_CONTROL);
	control&=~(SDHCI_CTRL_4BITBUS|SDHCI_CTRL_8BITBUS);
	if(width==8)control|=SDHCI_CTRL_8BITBUS;
	else if(width==4)control|=SDHCI_CTRL_4BITBUS;
	qcom_write8(sdhci,SDHCI_HOST_CONTROL,control);
	qcom_sdhci_select_hc_mode(sdhci);
	if((r=qcom_set_clock(sdhci,clock)))return r;
	if(host->timing==MMC_TIMING_MMC_HS400&&
	   sdhci->current_clock>QCOM_SDCC_TUNING_CLOCK&&
	   (sdhci->tuning_done||host->enhanced_strobe)&&
	   !sdhci->calibration_done){
		if((r=qcom_sdhci_hs400_calibrate(sdhci))){
			dev_warn(sdhci->dev,"HS400 DLL calibration failed: %s",
				 strerror(r));
			return r;
		}
		sdhci->calibration_done=true;
	}
	return 0;
}

int qcom_sdhci_get_cd(mmc_host *host)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	int present;
	if(sdhci->non_removable||sdhci->broken_cd)return 1;
	if(sdhci->cd_gpio)present=gpiod_get_value(sdhci->cd_gpio);
	else present=!!(qcom_read32(sdhci,SDHCI_PRESENT_STATE)&SDHCI_CARD_PRESENT);
	if(present>1)return present;
	return !!present^sdhci->cd_inverted;
}

int qcom_sdhci_get_ro(mmc_host *host)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	int read_only;
	if(sdhci->disable_wp)return 0;
	if(sdhci->wp_gpio)read_only=gpiod_get_value(sdhci->wp_gpio);
	else read_only=!(qcom_read32(sdhci,SDHCI_PRESENT_STATE)&SDHCI_WRITE_PROTECT);
	if(read_only>1)return read_only;
	return !!read_only^sdhci->wp_inverted;
}

static const char *const qcom_icc_names[2]={
	"sdhc-ddr",
	"cpu-sdhc",
};

int qcom_sdhci_get_icc_votes(device *dev,uint64_t rate,uint32_t *avg,uint32_t *peak,unsigned count)
{
	of_phandle_args args={0};
	of_node node;
	fdt tree;
	int child;
	int r;
	if(!dev||!avg||!peak||!count||count>2U)
		return EINVAL;
	r=of_parse_phandle_with_fixed_args(&dev->of,"operating-points-v2",0,0,&args);
	if(r)return r==ENOENT?ENOENT:r;
	if(!(tree=of_node_get_fdt(&args.node)))return EINVAL;
	for(child=fdt_first_subnode(tree,args.node.node);child>=0;
	    child=fdt_next_subnode(tree,child)){
		int peak_count,avg_count;
		uint64_t hz;
		node=args.node,node.node=child;
		if(of_read_u64(&node,"opp-hz",&hz)||hz!=rate)continue;
		peak_count=of_count_u32(&node,"opp-peak-kBps");
		avg_count=of_count_u32(&node,"opp-avg-kBps");
		if(peak_count<0&&peak_count!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(avg_count<0&&avg_count!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(peak_count>0&&(unsigned)peak_count!=count)return EINVAL;
		if(avg_count>0&&(unsigned)avg_count!=count)return EINVAL;
		for(unsigned i=0;i<count;i++){
			peak[i]=0;
			avg[i]=0;
			if(peak_count>0&&of_read_u32_index(&node,"opp-peak-kBps",i,&peak[i]))
				return EINVAL;
			if(avg_count>0&&of_read_u32_index(&node,"opp-avg-kBps",i,&avg[i]))
				return EINVAL;
		}
		return 0;
	}
	return ERANGE;
}

static int qcom_sdhci_icc_vote(qcom_sdhci *sdhci,uint64_t rate)
{
	uint32_t avg[2],peak[2];
	int r;
	if(!sdhci->icc[0]&&!sdhci->icc[1])return 0;
	if(rate){
		r=qcom_sdhci_get_icc_votes(sdhci->dev,rate,avg,peak,ARRAY_SIZE(sdhci->icc));
		if(r)return r;
	}else memset(avg,0,sizeof(avg)),memset(peak,0,sizeof(peak));
	for(unsigned i=0;i<ARRAY_SIZE(sdhci->icc);i++){
		if(!sdhci->icc[i])continue;
		r=icc_set_bw(sdhci->icc[i],avg[i],peak[i]);
		if(r){
			while(i--){
				(void)icc_set_bw(sdhci->icc[i],sdhci->icc_avg[i],sdhci->icc_peak[i]);
			}
			return r;
		}
	}
	memcpy(sdhci->icc_avg,avg,sizeof(avg));
	memcpy(sdhci->icc_peak,peak,sizeof(peak));
	return 0;
}

int qcom_sdhci_power_init(qcom_sdhci *sdhci)
{
	bool has_icc;
	int r;
	if(!sdhci||!sdhci->dev)return EINVAL;
	has_icc=qcom_sdhci_dt_bool(sdhci->dev,"interconnects");
	errno=0;
	r=device_opp_get(sdhci->dev,"core",&sdhci->opp);
	if(r==ENOENT)sdhci->opp=NULL;
	else if(r)return r;
	if(!has_icc)return 0;
	if(!sdhci->opp)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(sdhci->icc);i++){
		errno=0;
		sdhci->icc[i]=icc_get(sdhci->dev,qcom_icc_names[i]);
		if(!sdhci->icc[i])return errno?:ENOENT;
	}
	return 0;
}

void qcom_sdhci_power_release(qcom_sdhci *sdhci)
{
	int r;
	if(!sdhci)return;
	if(sdhci->icc[0]||sdhci->icc[1]){
		for(unsigned i=0;i<ARRAY_SIZE(sdhci->icc);i++){
			if(!sdhci->icc[i])continue;
			(void)icc_set_bw(sdhci->icc[i],0,0);
			icc_put(sdhci->icc[i]);
			sdhci->icc[i]=NULL;
		}
	}
	if(sdhci->opp&&(r=device_opp_put(&sdhci->opp)))
		dev_warn(sdhci->dev,"unable to release OPP: %s",strerror(r));
}
