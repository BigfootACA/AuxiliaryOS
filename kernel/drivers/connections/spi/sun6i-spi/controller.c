/* Allwinner sun6i/sun8i SPI controller. */

#include"sun6i-spi.h"

uint32_t sun6i_read(struct sun6i_spi_data*d,unsigned reg){
	return mmio_read32(d->base+reg);
}
void sun6i_write(struct sun6i_spi_data*d,unsigned reg,uint32_t v){
	mmio_write32(d->base+reg,v);
}

static void sun6i_fill_fifo(struct sun6i_spi_data*d){
	uint32_t count=sun6i_read(d,SUN6I_FIFO_STA);
	unsigned used=SUN6I_FIFO_TX_COUNT(count);
	unsigned room=used<d->cfg->fifo_depth?d->cfg->fifo_depth-used:0;
	while(d->tx_remaining&&room--){
		sun6i_write(d,SUN6I_TXDATA,d->tx?*d->tx++:0);
		d->tx_remaining--;
	}
}

static void sun6i_drain_fifo(struct sun6i_spi_data*d){
	unsigned count=SUN6I_FIFO_RX_COUNT(sun6i_read(d,SUN6I_FIFO_STA));
	while(d->rx_remaining&&count--){
		uint8_t value=(uint8_t)sun6i_read(d,SUN6I_RXDATA);
		if(d->rx)*d->rx++=value;
		d->rx_remaining--;
	}
}

static void sun6i_disable_interrupt(struct sun6i_spi_data*d,uint32_t mask){
	uint32_t value=sun6i_read(d,SUN6I_INT_CTL);
	sun6i_write(d,SUN6I_INT_CTL,value&~mask);
}

bool sun6i_spi_irq_handler(unsigned irq,void*arg){
	struct sun6i_spi_data*d=arg;
	uint32_t status;
	uintn_t flags;
	bool wake=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	status=sun6i_read(d,SUN6I_INT_STA)&SUN6I_INT_MASK;
	if(!status){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return false;
	}
	if(unlikely(!d->active)){
		sun6i_write(d,SUN6I_INT_CTL,0);
		sun6i_write(d,SUN6I_INT_STA,status);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return true;
	}
	if(status&(SUN6I_INT_RF_RDY|SUN6I_INT_RF_OVF|SUN6I_INT_TC))
		sun6i_drain_fifo(d);
	if(status&SUN6I_INT_RF_OVF)d->transfer_status=EIO;
	if((status&SUN6I_INT_TF_ERQ)&&!(status&SUN6I_INT_TC)){
		sun6i_fill_fifo(d);
		if(!d->tx_remaining)sun6i_disable_interrupt(d,SUN6I_INT_TF_ERQ);
	}
	if(status&SUN6I_INT_TC){
		sun6i_write(d,SUN6I_INT_CTL,0);
		if(d->tx_remaining||d->rx_remaining)d->transfer_status=EIO;
		d->active=false;
		wake=true;
	}
	/* Threshold sources must be serviced before their pending bits are cleared. */
	sun6i_write(d,SUN6I_INT_STA,status);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(wake)complete(&d->done);
	return true;
}

static bool sun6i_irq_can_run(struct sun6i_spi_data*d){
	int r;
	if(unlikely(!d->irq_claimed||!irq_is_ready()||!sched_is_enabled()||!timer_is_initialized()||!irq_enabled()))return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return irq_enabled();
}

static void sun6i_set_cs(spi_device*spi,bool active){
	struct sun6i_spi_data*d;
	uint32_t v;
	if(!spi||!(d=spi->controller->data))return;
	v=d->tfr_ctl|SUN6I_TFR_CS_MANUAL;
	v=(v&~SUN6I_TFR_CS_MASK)|((spi->chip_select&3U)<<SUN6I_TFR_CS_SHIFT);
	/* set_cs() receives a logical active state; CS_LEVEL is the physical
	 * pin level.  Active-low devices therefore need a low level here. */
	if(active==(!!(spi->mode&SPI_CS_HIGH)))v|=SUN6I_TFR_CS_LEVEL;
	else v&=~SUN6I_TFR_CS_LEVEL;
	d->tfr_ctl=v;
	sun6i_write(d,SUN6I_TFR_CTL,v);
}

static int sun6i_setup(spi_device*spi){
	return spi&&spi->chip_select<spi->controller->num_chipselect&&
		spi->max_speed_hz>=3000&&spi->max_speed_hz<=SUN6I_SPI_MAX_SPEED?
		0:EINVAL;
}

static int sun6i_set_clock(struct sun6i_spi_data*d,uint32_t speed){
	uint64_t rate,wanted,div;
	uint32_t control;
	unsigned shift;
	int r;
	if(unlikely(!d||!d->cfg||!d->mod_clock||!speed))return EINVAL;
	if(!d->cfg->has_clk_ctl){
		if((r=clk_set_rate(d->mod_clock,speed))!=0)return r;
		rate=clk_get_rate(d->mod_clock);
		if(!rate||rate>UINT32_MAX)return rate?ERANGE:EIO;
		d->mod_hz=(uint32_t)rate;
		control=d->tfr_ctl&~(SUN6I_TFR_SDM|SUN6I_TFR_SDC);
		if(rate<=24000000U)control|=SUN6I_TFR_SDM;
		else if(rate>=80000000U)control|=SUN6I_TFR_SDC;
		d->tfr_ctl=control;
		sun6i_write(d,SUN6I_TFR_CTL,control);
		return 0;
	}
	wanted=(uint64_t)speed*2U;
	rate=clk_get_rate(d->mod_clock);
	if(rate<wanted){
		if((r=clk_set_rate(d->mod_clock,wanted))!=0)return r;
		rate=clk_get_rate(d->mod_clock);
	}
	if(!rate||rate>UINT32_MAX)return rate?ERANGE:EIO;
	d->mod_hz=(uint32_t)rate;
	div=(rate+wanted-1U)/wanted;
	if(div<=SUN6I_CLK_CDR2_MASK+1U){
		if(!div)div=1;
		sun6i_write(
			d,SUN6I_CLK_CTL,
			SUN6I_CLK_DRS|((uint32_t)(div-1U)&SUN6I_CLK_CDR2_MASK)
		);
		return 0;
	}
	div=(rate+speed-1U)/speed;
	for(
		shift=0;shift<=SUN6I_CLK_CDR1_MASK&&(UINT64_C(1)<<shift)<div;
		shift++
	);
	if(shift>SUN6I_CLK_CDR1_MASK)return ERANGE;
	sun6i_write(d,SUN6I_CLK_CTL,(uint32_t)shift<<SUN6I_CLK_CDR1_SHIFT);
	return 0;
}

static int sun6i_transfer_one(spi_controller*ctlr,spi_device*spi,spi_transfer*t){
	struct sun6i_spi_data*d;
	const uint8_t*tx;
	uint8_t*rx;
	size_t sent=0,received=0;
	uint32_t v,burst,tx_length;
	uint8_t width;
	unsigned timeout=SUN6I_SPI_TIMEOUT;
	unsigned trigger;
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data)||t->len>0xffffff)return EINVAL;
	tx=t->tx_buf,rx=t->rx_buf;
	if(!t->len)return 0;
	trigger=d->cfg->fifo_depth/4U*3U;
	if((r=sun6i_set_clock(d,t->speed_hz?:spi->max_speed_hz))!=0)return r;
	v=d->tfr_ctl&~(SUN6I_TFR_CPHA|SUN6I_TFR_CPOL|SUN6I_TFR_FBS|SUN6I_TFR_DHB);
	if(spi->mode&SPI_CPHA)v|=SUN6I_TFR_CPHA;
	if(spi->mode&SPI_CPOL)v|=SUN6I_TFR_CPOL;
	if(spi->mode&SPI_LSB_FIRST)v|=SUN6I_TFR_FBS;
	/* Keep RX enabled for TX-only messages.  Both PIO paths drain received
	 * bytes even when rx_buf is NULL; DHB would otherwise make the polling
	 * completion condition impossible and hide FIFO overflow from the ISR. */
	d->tfr_ctl=v|SUN6I_TFR_CS_MANUAL;
	sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl);
	sun6i_write(d,SUN6I_INT_CTL,0);
	sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
	sun6i_write(d,SUN6I_FIFO_CTL,SUN6I_FIFO_RX_RST|SUN6I_FIFO_TX_RST);
	sun6i_write(
		d,SUN6I_FIFO_CTL,
		(trigger&SUN6I_FIFO_RX_TRIG_MASK)|
		((trigger<<SUN6I_FIFO_TX_TRIG_SHIFT)&SUN6I_FIFO_TX_TRIG_MASK)
	);
	tx_length=tx?(uint32_t)t->len:0;
	width=tx?(t->tx_nbits?:SPI_NBITS_SINGLE):
		(t->rx_nbits?:SPI_NBITS_SINGLE);
	burst=tx_length&SUN6I_BURST_CTL_STC_MASK;
	if(width==SPI_NBITS_DUAL)burst=SUN6I_BURST_CTL_DRM;
	else if(width==SPI_NBITS_QUAD)burst=SUN6I_BURST_CTL_QUAD;
	sun6i_write(d,SUN6I_BURST_CTL_CNT,burst);
	sun6i_write(d,SUN6I_BURST_CNT,t->len);
	sun6i_write(d,SUN6I_XMIT_CNT,tx_length);
	sun6i_write(d,SUN6I_GBL_CTL,sun6i_read(d,SUN6I_GBL_CTL)|SUN6I_GBL_BUS_ENABLE);
	if(sun6i_irq_can_run(d)){
		uint32_t interrupts=SUN6I_INT_RF_OVF|SUN6I_INT_TC;
		uintn_t flags;
		completion_reinit(&d->done);
		flags=spinlock_lock_irqsave(&d->state_lock);
		d->tx=tx,d->rx=rx;
		d->tx_remaining=t->len,d->rx_remaining=t->len;
		d->transfer_status=0;
		mem_barrier();
		d->active=true;
		sun6i_fill_fifo(d);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if(d->tx_remaining)interrupts|=SUN6I_INT_TF_ERQ;
		if(d->rx_remaining>d->cfg->fifo_depth)interrupts|=SUN6I_INT_RF_RDY;
		sun6i_write(d,SUN6I_INT_CTL,interrupts);
		sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl|SUN6I_TFR_XCH);
		do{
			r=wait_for_completion_timeout(&d->done,SUN6I_IRQ_TIMEOUT_MS);
		}while(r==EINTR);
		flags=spinlock_lock_irqsave(&d->state_lock);
		sun6i_write(d,SUN6I_INT_CTL,0);
		if(d->active)d->active=false;
		if(!r)r=d->transfer_status;
		d->tx=NULL,d->rx=NULL;
		d->tx_remaining=0,d->rx_remaining=0;
		sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return r;
	}
	/* Prime the FIFO before XCH.  Starting the exchange with an empty FIFO
	 * can make the first word underrun on real H3 silicon. */
	v=sun6i_read(d,SUN6I_FIFO_STA);
	while(sent<t->len&&SUN6I_FIFO_TX_COUNT(v)<d->cfg->fifo_depth){
		sun6i_write(d,SUN6I_TXDATA,tx?tx[sent]:0);
		sent++;
		v=sun6i_read(d,SUN6I_FIFO_STA);
	}
	sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl|SUN6I_TFR_XCH);
	while(received<t->len&&timeout--){
		v=sun6i_read(d,SUN6I_FIFO_STA);
		while(sent<t->len&&SUN6I_FIFO_TX_COUNT(v)<d->cfg->fifo_depth){
			sun6i_write(d,SUN6I_TXDATA,tx?tx[sent]:0);
			sent++;
			v=sun6i_read(d,SUN6I_FIFO_STA);
		}
		while(received<t->len&&SUN6I_FIFO_RX_COUNT(v)){
			uint8_t value=(uint8_t)sun6i_read(d,SUN6I_RXDATA);
			if(rx)rx[received]=value;
			received++;
			v=sun6i_read(d,SUN6I_FIFO_STA);
		}
		cpu_relax();
	}
	if(received<t->len)r=ETIMEDOUT;
	sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
	return r;
}

const spi_controller_ops sun6i_ops={
	.setup=sun6i_setup,
	.set_cs=sun6i_set_cs,
	.transfer_one=sun6i_transfer_one,
};
