/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip clock, power and host-state operations for DesignWare MMC. */

#include "dw-mmc-rockchip.h"

int rk_dw_reset_bits(rk_dwmmc *d,uint32_t bits)
{
	unsigned tries=DWMMC_TIMEOUT;
	uint32_t value=rk_dw_read(d,DWMMC_CTRL)|bits;
	rk_dw_write(d,DWMMC_CTRL,value);
	while(tries&&(rk_dw_read(d,DWMMC_CTRL)&bits)){
		tries--;
		cpu_relax();
	}
	return rk_dw_read(d,DWMMC_CTRL)&bits?ETIMEDOUT:0;
}

static int rk_dw_update_clock(rk_dwmmc *d)
{
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+DWMMC_CLOCK_TIMEOUT_MS:0;
	unsigned spins=DWMMC_TIMEOUT;
	rk_dw_write(d,DWMMC_CMD,DWMMC_CMD_START|DWMMC_CMD_UPDATE_CLK|DWMMC_CMD_PRV_WAIT);
	while(rk_dw_read(d,DWMMC_CMD)&DWMMC_CMD_START){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	if(rk_dw_read(d,DWMMC_RINTSTS)&DWMMC_INT_HLE){
		rk_dw_write(d,DWMMC_RINTSTS,DWMMC_INT_HLE);
		return EIO;
	}
	return 0;
}

int rk_dw_wait_idle(rk_dwmmc *d)
{
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+DWMMC_CLOCK_TIMEOUT_MS:0;
	unsigned spins=DWMMC_TIMEOUT;
	while(rk_dw_read(d,DWMMC_STATUS)&DWMMC_STATUS_BUSY){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int rk_dw_set_clock(rk_dwmmc *d,unsigned clock)
{
	uint64_t desired;
	uint64_t actual;
	uint64_t denominator;
	uint32_t divider;
	int r;
	rk_dw_write(d,DWMMC_CLKENA,0);
	if((r=rk_dw_update_clock(d)))return r;
	if(!clock)return 0;
	desired=(uint64_t)clock*d->cfg->clockgen_div;
	if(desired)(void)clk_set_rate(d->ciu,desired);
	actual=clk_get_rate(d->ciu);
	if(!actual)actual=d->source_hz;
	d->source_hz=actual;
	actual/=d->cfg->clockgen_div;
	if(!actual)return ERANGE;
	if(actual<=clock)divider=0;
	else{
		denominator=(uint64_t)clock*2U;
		divider=(uint32_t)((actual+denominator-1U)/denominator);
		if(divider>255U)return ERANGE;
	}
	rk_dw_write(d,DWMMC_CLKSRC,0);
	rk_dw_write(d,DWMMC_CLKDIV,divider);
	if((r=rk_dw_update_clock(d)))return r;
	rk_dw_write(d,DWMMC_CLKENA,DWMMC_CLK_ENABLE);
	return rk_dw_update_clock(d);
}

static void rk_dw_set_internal_phase(rk_dwmmc *d,bool sample,unsigned degrees)
{
	uint64_t rate=d->source_hz/d->cfg->clockgen_div;
	uint32_t nineties=(degrees/90U)&3U;
	uint32_t remainder=degrees%90U;
	uint32_t delay=0;
	uint32_t value;
	uint32_t mask;
	if(rate&&remainder){
		uint64_t divisor=(rate/1000U)*216U;
		if(divisor)delay=(uint32_t)MIN((10000000ULL*remainder+divisor/2U)/divisor,255ULL);
	}
	value=nineties|(delay<<RK_PHASE_DELAY_SHIFT);
	if(delay)value|=RK_PHASE_DELAY_SEL;
	mask=0xffeU<<16;
	rk_dw_write(d,sample?RK3576_TIMING_CON1:RK3576_TIMING_CON0,mask|((value<<1)&0xffeU));
}

static int rk_dw_set_power(rk_dwmmc *d,bool on)
{
	int r;
	if(on==d->powered)return 0;
	if(on){
		if(d->vmmc&&(r=regulator_enable(d->vmmc)))return r;
		if(d->vqmmc&&(r=regulator_enable(d->vqmmc))){
			if(d->vmmc)(void)regulator_disable(d->vmmc);
			return r;
		}
		rk_dw_write(d,DWMMC_PWREN,1);
	}else{
		rk_dw_write(d,DWMMC_PWREN,0);
		if(d->vqmmc)(void)regulator_disable(d->vqmmc);
		if(d->vmmc)(void)regulator_disable(d->vmmc);
	}
	d->powered=on;
	return 0;
}

int rk_dw_set_ios(mmc_host *host,unsigned clock,unsigned width,bool power)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	uint32_t ctype;
	int r;
	if((r=rk_dw_set_power(d,power)))return r;
	if(!power)return rk_dw_set_clock(d,0);
	ctype=width==8?DWMMC_CTYPE_8BIT:(width==4?DWMMC_CTYPE_4BIT:0);
	rk_dw_write(d,DWMMC_CTYPE,ctype);
	if((r=rk_dw_set_clock(d,clock)))return r;
	if(d->cfg->internal_phase&&clock){
		uint32_t sample=0;
		(void)of_read_u32(&host->dev->of,"rockchip,default-sample-phase",&sample);
		rk_dw_set_internal_phase(d,true,sample%360U);
		rk_dw_set_internal_phase(d,false,90U);
	}
	return 0;
}

int rk_dw_get_cd(mmc_host *host)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	if(d->non_removable||d->broken_cd)return 1;
	if(d->cd_gpio)return gpiod_get_value(d->cd_gpio);
	return !(rk_dw_read(d,DWMMC_CDETECT)&1U);
}

int rk_dw_get_ro(mmc_host *host)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	if(d->disable_wp)return 0;
	if(d->wp_gpio)return gpiod_get_value(d->wp_gpio);
	return !!(rk_dw_read(d,DWMMC_WRTPRT)&1U);
}

void rk_dw_read_response(rk_dwmmc *d,mmc_command *cmd)
{
	if(!cmd||!(cmd->flags&MMC_RSP_PRESENT))return;
	if(cmd->flags&MMC_RSP_136){
		cmd->resp[0]=rk_dw_read(d,DWMMC_RESP3);
		cmd->resp[1]=rk_dw_read(d,DWMMC_RESP2);
		cmd->resp[2]=rk_dw_read(d,DWMMC_RESP1);
		cmd->resp[3]=rk_dw_read(d,DWMMC_RESP0);
	}else cmd->resp[0]=rk_dw_read(d,DWMMC_RESP0);
}

int rk_dw_error(uint32_t status,uint32_t idstatus)
{
	if(status&(DWMMC_INT_RTO|DWMMC_INT_DRTO|DWMMC_INT_HTO))return ETIMEDOUT;
	if(status&(DWMMC_INT_RESP_ERR|DWMMC_INT_RCRC|DWMMC_INT_DCRC|DWMMC_INT_SBE|DWMMC_INT_EBE))return EILSEQ;
	if((status&DWMMC_ALL_ERRORS)||(idstatus&DWMMC_IDMAC_ERRORS))return EIO;
	return 0;
}

void rk_dw_set_request_error(rk_dwmmc *d,int error)
{
	mmc_request *request=d->request;
	if(!request)return;
	if(d->interrupt_sum&DWMMC_CMD_ERRORS)
		request->cmd->error=rk_dw_error(d->interrupt_sum&DWMMC_CMD_ERRORS,0);
	if(request->data&&((d->interrupt_sum&DWMMC_DATA_ERRORS)||(d->idmac_sum&DWMMC_IDMAC_ERRORS)))
		request->data->error=rk_dw_error(d->interrupt_sum&DWMMC_DATA_ERRORS,d->idmac_sum);
	if(!request->cmd->error&&(!request->data||!request->data->error))request->cmd->error=error;
	if(request->stop&&request->data&&request->data->error)request->stop->error=error;
}
