/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC power, clock, and bus-state control. */

#include "sdhci-msm.h"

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
	(void)irq;
	return qcom_sdhci_handle_power_irq(arg);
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
	qcom_write8(sdhci,SDHCI_SOFTWARE_RESET,mask);
	while(tries&&(qcom_read8(sdhci,SDHCI_SOFTWARE_RESET)&mask)){
		tries--;
		cpu_relax();
	}
	if(qcom_read8(sdhci,SDHCI_SOFTWARE_RESET)&mask)return ETIMEDOUT;
	if(mask&SDHCI_RESET_CMD)qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_RESPONSE);
	return 0;
}

static int qcom_enable_card_clock(qcom_sdhci *sdhci)
{
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+750U:0;
	unsigned spins=QCOM_SDCC_TIMEOUT;
	qcom_write16(sdhci,SDHCI_CLOCK_CONTROL,SDHCI_CLOCK_INT_EN);
	while(!(qcom_read16(sdhci,SDHCI_CLOCK_CONTROL)&SDHCI_CLOCK_INT_STABLE)){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	qcom_write16(sdhci,SDHCI_CLOCK_CONTROL,SDHCI_CLOCK_INT_EN|SDHCI_CLOCK_CARD_EN);
	return 0;
}

static int qcom_set_clock(qcom_sdhci *sdhci,unsigned clock)
{
	uint64_t actual;
	int r;
	qcom_write16(sdhci,SDHCI_CLOCK_CONTROL,0);
	sdhci->current_clock=0;
	if(!clock)return 0;
	if(clock<QCOM_SDCC_MIN_CLOCK)clock=QCOM_SDCC_MIN_CLOCK;
	if((r=clk_set_rate(sdhci->clocks[QCOM_CLK_CORE],clock)))return r;
	actual=clk_get_rate(sdhci->clocks[QCOM_CLK_CORE]);
	if(!actual)return ERANGE;
	if(actual>clock)dev_warn(sdhci->dev,"card clock over target: %" FMT_U64 " Hz requested %u Hz",actual,clock);
	if((r=qcom_enable_card_clock(sdhci)))return r;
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
	return qcom_set_clock(sdhci,clock);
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
