/* Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>, SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/bluetooth/hci_qca.h>
#include<platform.h>
#include"msm-geni-private.h"
#include<stdlib.h>
#define SE_UART_TX_TRANS_CFG    0x25cU
#define SE_UART_TX_WORD_LEN     0x268U
#define SE_UART_TX_STOP_BIT_LEN 0x26cU
#define SE_UART_TX_TRANS_LEN    0x270U
#define SE_UART_RX_TRANS_CFG    0x280U
#define SE_UART_RX_WORD_LEN     0x28cU
#define SE_UART_RX_STALE_CNT    0x294U
#define SE_UART_TX_PARITY_CFG   0x2a4U
#define SE_UART_RX_PARITY_CFG   0x2a8U
#define UART_CTS_MASK           BIT(1)
#define UART_START_TX           1U
#define UART_BAUD_RATE          115200U
#define UART_OVERSAMPLING       32U
#define QUP_SE_VERSION_2_5      0x20050000U
#define UART_BITS_PER_CHAR      8U
#define UART_RX_STALE_COUNT     160U
#define UART_RX_WATERMARK       2U
#define UART_TX_WATERMARK       2U
#define UART_POLL_RETRIES       20000U
#define UART_POLL_TIMEOUT_MS    20U
#define UART_FRAME_BITS         10U
static const geni_uart_desc uart_msm_geni_uart={.name="Qualcomm QUP GENI UART",.mode=GENI_SE_DMA};
static const geni_uart_desc uart_msm_geni_legacy_uart={
	.name="Qualcomm MSM GENI UART",.rfr_open=true,.mode=GENI_SE_FIFO,
};
static const geni_uart_desc uart_msm_geni_debug={
	.name="Qualcomm QUP GENI Debug UART",.debug=true,.mode=GENI_SE_FIFO,
};
static const geni_uart_desc uart_msm_geni_console={
	.name="Qualcomm QUP GENI Console",.console=true,.rfr_open=true,.mode=GENI_SE_FIFO,
};
static bool geni_poll_bit_timeout(geni_port*port,unsigned offset,uint32_t field,bool set,uint64_t timeout_ms){
	uint64_t frequency=arm_read_cntfrq();
	uint64_t timeout_ticks=frequency*timeout_ms/1000U,start=arm_read_cntpct();
	uint32_t value;
	unsigned timeout=UART_POLL_RETRIES;
	for(;;){
		value=mmio_read32(port->se.base+offset);
		if((bool)(value&field)==set)return true;
		if(frequency){
			if(arm_read_cntpct()-start>=timeout_ticks)return false;
		}else if(!timeout--)return false;
		cpu_relax();
	}
}
static bool geni_poll_bit(geni_port*port,unsigned offset,uint32_t field,bool set){
	return geni_poll_bit_timeout(port,offset,field,set,UART_POLL_TIMEOUT_MS);
}
bool msm_geni_uart_setup_tx(geni_port*port,uint32_t size){
	if(!port||!port->se.base)return false;
	mmio_write32(port->se.base+SE_UART_TX_TRANS_LEN,size);
	geni_se_setup_m_cmd(&port->se,UART_START_TX,0);
	mem_barrier();
	return true;
}
bool msm_geni_uart_cancel_tx(geni_port*port){
	bool stopped;
	uint32_t clear=M_CMD_CANCEL_EN;
	if(!(mmio_read32(port->se.base+SE_GENI_STATUS)&M_GENI_CMD_ACTIVE))return true;
	geni_se_cancel_m_cmd(&port->se);
	mem_barrier();
	stopped=geni_poll_bit(port,SE_GENI_M_IRQ_STATUS,M_CMD_CANCEL_EN,true);
	if(stopped)mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,M_CMD_CANCEL_EN);
	stopped=geni_poll_bit(port,SE_GENI_STATUS,M_GENI_CMD_ACTIVE,false);
	if(!stopped){
		geni_se_abort_m_cmd(&port->se);
		mem_barrier();
		(void)geni_poll_bit(port,SE_GENI_M_IRQ_STATUS,M_CMD_ABORT_EN,true);
		clear|=M_CMD_ABORT_EN;
		stopped=geni_poll_bit(port,SE_GENI_STATUS,M_GENI_CMD_ACTIVE,false);
	}
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,clear);
	mem_barrier();
	return stopped;
}
static bool geni_finish_tx(geni_port*port,uint32_t length){
	unsigned baud=port->baud_rate?:UART_BAUD_RATE;
	uint64_t timeout=UART_POLL_TIMEOUT_MS+((uint64_t)length*UART_FRAME_BITS*1000U+baud-1U)/baud;
	bool completed=geni_poll_bit_timeout(port,SE_GENI_M_IRQ_STATUS,M_CMD_DONE_EN,true,timeout);
	if(completed){
		mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,M_CMD_DONE_EN);
		mem_barrier();
		completed=geni_poll_bit(port,SE_GENI_STATUS,M_GENI_CMD_ACTIVE,false);
	}
	if(completed)return true;
	(void)msm_geni_uart_cancel_tx(port);
	return false;
}
bool msm_geni_uart_abort_rx(geni_port*port){
	bool command_stopped,engine_stopped;
	uint32_t clear=S_CMD_DONE_EN|S_CMD_CANCEL_EN|S_CMD_ABORT_EN;
	if(unlikely(!port||!port->se.base))return false;
	geni_se_abort_s_cmd(&port->se);
	mem_barrier();
	command_stopped=geni_poll_bit(port,SE_GENI_S_IRQ_STATUS,S_CMD_ABORT_EN,true);
	mmio_write32(port->se.base+SE_GENI_S_IRQ_CLEAR,clear);
	mmio_write32(port->se.base+GENI_FORCE_DEFAULT_REG,FORCE_DEFAULT);
	mem_barrier();
	engine_stopped=geni_poll_bit(port,SE_GENI_STATUS,S_GENI_CMD_ACTIVE,false);
	return command_stopped&&engine_stopped;
}
static int geni_config_baud(geni_port*port,unsigned baud){
	unsigned sampling=UART_OVERSAMPLING,index,divider;
	uint64_t requested,source;
	int r;
	if(geni_se_get_qup_hw_version(&port->se)>=QUP_SE_VERSION_2_5)sampling/=2U;
	if(baud<300||baud>8000000)return EINVAL;
	requested=(uint64_t)baud*sampling;
	if((r=geni_se_clk_freq_match(&port->se,requested,&index,&source,false))!=0)return r;
	uint64_t divisor=source/requested+(source%requested!=0);
	if(!divisor||divisor>(CLK_DIV_MSK>>CLK_DIV_SHFT)||index>CLK_SEL_MSK)return ERANGE;
	divider=divisor;
	unsigned actual=source/divider/sampling;
	if((uint64_t)(baud-actual)*100U>(uint64_t)baud*2U)return ERANGE;
	r=clk_set_rate(port->se.clock,source);
	if(r&&(r!=ENOTSUP||clk_get_rate(port->se.clock)!=source))return r;
	r=geni_se_icc_set_bw(&port->se,0,baud>115200U?25000U:9600U,baud>115200U?25000U:9600U);
	if(r)return r;
	r=geni_se_icc_set_bw(&port->se,1,(baud+999U)/1000U,(baud+999U)/1000U);
	if(r)return r;
	port->clock_config=((uint32_t)divider<<CLK_DIV_SHFT)|SER_CLK_EN;
	port->clock_index=index;
	port->baud_rate=actual;
	return 0;
}
static int geni_setup(geni_port*port){
	uint32_t status;
	unsigned rx_depth;
	int r;
	if(geni_se_read_proto(&port->se)!=GENI_SE_UART)return ENXIO;
	if(port->rx_dma_active)msm_geni_uart_dma_stop_rx(port,false);
	port->dma_mode=port->dma_capable&&!port->serdev&&
		!msm_geni_uart_fifo_required(port);
	/*
	 * Before anything forces the engine's outputs: doing that on the clock
	 * selection a previous system left can reset the whole machine.
	 */
	if(port->clock_config){
		mmio_write32(port->se.base+GENI_SER_M_CLK_CFG,port->clock_config);
		mmio_write32(port->se.base+GENI_SER_S_CLK_CFG,port->clock_config);
		mmio_write32(port->se.base+SE_GENI_CLK_SEL,port->clock_index&CLK_SEL_MSK);
		mem_barrier();
	}
	status=mmio_read32(port->se.base+SE_GENI_STATUS);
	if((status&M_GENI_CMD_ACTIVE)&&!msm_geni_uart_cancel_tx(port))return ETIMEDOUT;
	if((status&S_GENI_CMD_ACTIVE)&&!msm_geni_uart_abort_rx(port))return ETIMEDOUT;
	if((r=geni_se_config_packing(&port->se,UART_BITS_PER_CHAR,4U,false,true,true))!=0)return r;
	rx_depth=geni_se_get_rx_fifo_depth(&port->se);
	if(rx_depth<2U||rx_depth>MSM_GENI_UART_FIFO_MAX_DEPTH)rx_depth=MSM_GENI_UART_FIFO_DEPTH;
	port->rx_fifo_depth=rx_depth;
	unsigned watermark=port->serdev?MIN(rx_depth/2U,63U):UART_RX_WATERMARK;
	if((r=geni_se_init(&port->se,watermark,MIN(rx_depth-2U,63U)))!=0)return r;
	if((r=geni_se_select_mode(&port->se,
		port->dma_mode?GENI_SE_DMA:GENI_SE_FIFO))!=0)return r;
	port->tx_fifo_depth=geni_se_get_tx_fifo_depth(&port->se);
	if(port->tx_fifo_depth<=UART_TX_WATERMARK||port->tx_fifo_depth>MSM_GENI_UART_FIFO_MAX_DEPTH)
		port->tx_fifo_depth=MSM_GENI_UART_FIFO_DEPTH;
	mmio_write32(port->se.base+SE_UART_TX_TRANS_CFG,port->flow?0:UART_CTS_MASK);
	mmio_write32(port->se.base+SE_UART_TX_PARITY_CFG,0);
	mmio_write32(port->se.base+SE_UART_RX_TRANS_CFG,0);
	mmio_write32(port->se.base+SE_UART_RX_PARITY_CFG,0);
	mmio_write32(port->se.base+SE_UART_TX_WORD_LEN,UART_BITS_PER_CHAR);
	mmio_write32(port->se.base+SE_UART_RX_WORD_LEN,UART_BITS_PER_CHAR);
	mmio_write32(port->se.base+SE_UART_TX_STOP_BIT_LEN,0);
	mmio_write32(port->se.base+SE_UART_RX_STALE_CNT,UART_RX_STALE_COUNT);
	msm_geni_uart_irq_quiesce(port);
	if(port->dma_mode){
		if((r=msm_geni_uart_dma_start_rx(port))!=0)return r;
		return 0;
	}
	geni_se_setup_s_cmd(
		&port->se,MSM_GENI_UART_START_READ,
		port->rfr_open?MSM_GENI_UART_PARAM_RFR_OPEN:0
	);
	mem_barrier();
	/* RX stale/last generation is required by polling even without a routed IRQ. */
	msm_geni_uart_rx_events_enable(port);
	if(port->serdev)msm_geni_uart_update_rfr_locked(port);
	return 0;
}
static int geni_late_setup(geni_port*port){
	int r;
	if(!port||!port->se.dev)return EINVAL;
	if(__atomic_load_n(&port->runtime_ready,__ATOMIC_ACQUIRE))return 0;
	if((r=msm_geni_uart_prepare_resources(port))!=0)return r;
	if((r=geni_config_baud(port,UART_BAUD_RATE))!=0)goto fail;
	if((r=geni_setup(port))!=0)goto fail;
	__atomic_store_n(&port->runtime_ready,true,__ATOMIC_RELEASE);
	return 0;
	fail:
	if(!port->early_configured||!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE))
		msm_geni_uart_release_resources(port);
	return r;
}

static int geni_runtime_setup_claim(geni_port*port,bool*claimed){
	bool expected=false;
	uint64_t now;
	if(unlikely(!port||!claimed))return EINVAL;
	*claimed=false;
	if(__atomic_load_n(&port->runtime_setup,__ATOMIC_ACQUIRE))return EAGAIN;
	if(__atomic_load_n(&port->runtime_ready,__ATOMIC_ACQUIRE))return 0;
	now=timer_read_milliseconds();
	if(port->runtime_error&&now<port->runtime_retry_at)return port->runtime_error;
	if(!__atomic_compare_exchange_n(
		&port->runtime_setup,&expected,true,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	))return EAGAIN;
	*claimed=true;
	return 0;
}

static int geni_runtime_setup_finish(geni_port*port,int r,const char*stage){
	uint64_t now=timer_read_milliseconds();
	if(r&&port->runtime_error!=r)
		dev_debug(port->se.dev,"runtime setup %s failed: %d",stage?:"unknown",r);
	else if(!r&&port->runtime_error)
		dev_debug(port->se.dev,"runtime setup recovered");
	port->runtime_error=r;
	port->runtime_retry_at=r?now+1000U:0;
	__atomic_store_n(&port->runtime_setup,false,__ATOMIC_RELEASE);
	return r;
}
static bool geni_output_next(
	const uint8_t*str,size_t len,size_t*offset,uint32_t flags,bool*pending_lf,uint8_t*character
){
	if(*pending_lf){
		*pending_lf=false;
		*character='\n';
		(*offset)++;
		return true;
	}
	if(*offset>=len)return false;
	*character=str[*offset];
	if(
		has_bit(flags,SERIAL_WRITE_ONLCR)&&*character=='\n'&&
		(*offset==0||str[*offset-1]!='\r')
	){
		*character='\r';
		*pending_lf=true;
	}else (*offset)++;
	return true;
}
#define GENI_HELD_BYTES (64U*1024U)

static void geni_hold(geni_port*port,const uint8_t*str,size_t len,uint32_t flags){
	size_t offset=0;
	bool pending_lf=false;
	uint8_t character;
	while(geni_output_next(str,len,&offset,flags,&pending_lf,&character)){
		if(port->held&&port->held_length<GENI_HELD_BYTES)port->held[port->held_length++]=character;
		else port->held_dropped++;
	}
}

static const unsigned geni_clock_registers[]={GENI_SER_M_CLK_CFG,GENI_SER_S_CLK_CFG,SE_GENI_CLK_SEL};

static ssize_t geni_write(device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags);

/* Firmware drives the port natively and may reprogram any of it. */
static int geni_lend(device*dev,bool lent){
	geni_port*port;
	uint8_t*held=NULL;
	size_t length=0,dropped=0;
	uintn_t flags;
	bool flush=false;
	int r=0;
	if(unlikely(!dev||!(port=dev->data)||!port->se.base))return EINVAL;
	if(port->serdev)return EBUSY;
	if(lent&&!(held=malloc(GENI_HELD_BYTES)))return ENOMEM;
	if((r=mutex_lock(&port->tx_write_lock))){
		free(held);
		return r;
	}
	spinlock_lock(&dev->tx_lock);
	if(port->lent==lent){
		r=lent?EBUSY:0;
		goto unlock;
	}
	if(lent){
		/* Both engines idle and no SE interrupt for the next owner. */
		(void)msm_geni_uart_cancel_tx(port);
		for(size_t i=0;i<ARRAY_SIZE(geni_clock_registers);i++)
			port->lent_clock[i]=mmio_read32(port->se.base+geni_clock_registers[i]);
		flags=spinlock_lock_irqsave(&port->rx_lock);
		msm_geni_uart_irq_quiesce(port);
		(void)msm_geni_uart_abort_rx(port);
		port->held=held,held=NULL;
		port->held_length=port->held_dropped=0;
		port->lent=true;
		/* Not yet running: output still goes straight out. */
		port->borrower_active=false;
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		if(port->irq_armed)irq_disable(port->irq);
		goto unlock;
	}
	for(size_t i=0;i<ARRAY_SIZE(geni_clock_registers);i++)
		mmio_write32(port->se.base+geni_clock_registers[i],port->lent_clock[i]);
	r=geni_setup(port);
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->lent=false;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	msm_geni_uart_rx_events_enable(port);
	if(port->irq_armed)irq_enable(port->irq);
	held=port->held,length=port->held_length,dropped=port->held_dropped;
	port->held=NULL;
		flush=!r&&length;
unlock:
	spinlock_unlock(&dev->tx_lock);
	if(flush)(void)geni_write(dev,false,held,length,0);
	mutex_unlock(&port->tx_write_lock);
	if(dropped)dev_warn(dev,"%zu bytes of output dropped while lent to firmware",dropped);
	free(held);
	return r;
}

int msm_geni_uart_prepare_runtime(device*dev,geni_port*port){
	bool claimed;
	int r;
	if(unlikely(!dev||!port))return EINVAL;
	if((r=geni_runtime_setup_claim(port,&claimed))!=0||!claimed)return r;
	if((r=msm_geni_uart_prepare_resources(port))!=0)
		return geni_runtime_setup_finish(port,r,"resources");
	/* The early console is already live. Only take ownership of its resources;
	 * reprogramming it here can discard input received during the handoff. */
	if(!port->early_configured){
		/* Writers now back off on runtime_setup; let one that saw it clear finish. */
		spinlock_lock(&dev->tx_lock);
		spinlock_unlock(&dev->tx_lock);
		/* The clock and interconnect providers may block. */
		if((r=geni_config_baud(port,UART_BAUD_RATE))!=0)
			return geni_runtime_setup_finish(port,r,"baud rate");
	}
	spinlock_lock(&dev->tx_lock);
	if(!port->early_configured)r=geni_setup(port);
	if(r==0)__atomic_store_n(&port->runtime_ready,true,__ATOMIC_RELEASE);
	spinlock_unlock(&dev->tx_lock);
	if (!r && port->early_configured)
		dev_debug(dev, "early console resources acquired");
	return geni_runtime_setup_finish(port,r,"hardware");
}
static ssize_t geni_write_error(int error){
	errno=error;
	return -error;
}
static ssize_t geni_transmit(geni_port*port,uint8_t*str,size_t len,uint32_t flags);

static ssize_t geni_write(device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags){
	geni_port*port;
	(void)nonblock;
	if(unlikely(!dev||!(port=dev->data)||!port->se.base||!str||!len))return geni_write_error(EINVAL);
	if(port->serdev)return geni_write_error(EBUSY);
	if(port->lent&&port->borrower_active){
		geni_hold(port,str,len,flags);
		errno=0;
		return len;
	}
	/* Like firmware's own console on a lent port: wait for the borrower's
	 * last command rather than cancel it, and leave its configuration. */
	if(port->lent&&!geni_poll_bit(port,SE_GENI_STATUS,M_GENI_CMD_ACTIVE,false))return geni_write_error(EBUSY);
	return geni_transmit(port,str,len,flags);
}

static ssize_t geni_task_write(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
){
	geni_port*port;
	ssize_t result;
	int r;
	if(unlikely(!dev||!(port=dev->data)||!port->se.base))
		return geni_write_error(EINVAL);
	r=nonblock?mutex_trylock(&port->tx_write_lock):
		mutex_lock(&port->tx_write_lock);
	if(r)return geni_write_error(nonblock?EAGAIN:r);
	result=geni_write(dev,nonblock,str,len,flags);
	mutex_unlock(&port->tx_write_lock);
	return result;
}

static int geni_lent_active(device*dev,bool active){
	geni_port*port;
	uint8_t*held=NULL;
	size_t held_length=0;
	int r=0;
	if(unlikely(!dev||!(port=dev->data)||!port->se.base))return EINVAL;
	if((r=mutex_lock(&port->tx_write_lock)))return r;
	spinlock_lock(&dev->tx_lock);
	if(!port->lent)r=EINVAL;
	else if(!active&&port->held_length)
		held=port->held,held_length=port->held_length;
	if(port->lent)port->borrower_active=active;
	spinlock_unlock(&dev->tx_lock);
	if(held_length){
		if(!geni_poll_bit(port,SE_GENI_STATUS,M_GENI_CMD_ACTIVE,false)||
			geni_transmit(port,held,held_length,0)<0)r=EBUSY;
		else{
			spinlock_lock(&dev->tx_lock);
			if(port->held==held&&port->held_length==held_length)
				port->held_length=0;
			spinlock_unlock(&dev->tx_lock);
		}
	}
	mutex_unlock(&port->tx_write_lock);
	return r;
}

static ssize_t geni_transmit(geni_port*port,uint8_t*str,size_t len,uint32_t flags){
	uint32_t word=0;
	size_t offset=0,wire_length=len;
	unsigned bytes,capacity,used,word_bytes=0;
	uint8_t*wire=str;
	size_t dma_done=0;
	bool pending_lf=false;
	uint8_t character;
	int r;
	if(
		__atomic_load_n(&port->runtime_setup,__ATOMIC_ACQUIRE)&&
		!port->early_configured
	){
		errno=EAGAIN;
		return -EAGAIN;
	}
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE)&&!port->early_configured)return geni_write_error(EIO);
	if(len>UINT32_MAX)return geni_write_error(ERANGE);
	if(!msm_geni_uart_cancel_tx(port))return geni_write_error(ETIMEDOUT);
	if(has_bit(flags,SERIAL_WRITE_ONLCR))for(size_t i=0;i<len;i++)if(str[i]=='\n'&&(i==0||str[i-1]!='\r')){
		if(wire_length==UINT32_MAX)return geni_write_error(ERANGE);
		wire_length++;
	}
	if(port->dma_mode&&!flags&&!msm_geni_uart_fifo_required(port)&&
		wire_length>=MSM_GENI_TX_DMA_MIN){
		r=msm_geni_uart_dma_tx(port,wire,wire_length,&dma_done);
		if(!r&&dma_done==wire_length){
			errno=0;
			return len;
		}
		if(r!=ENOTSUP&&r!=ENODEV&&r!=EBUSY)return geni_write_error(r);
	}
	mmio_write32(port->se.base+SE_GENI_TX_WATERMARK_REG,UART_TX_WATERMARK);
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,M_CMD_DONE_EN|M_TX_FIFO_WATERMARK_EN);
	msm_geni_uart_setup_tx(port,(uint32_t)wire_length);
	while(offset<len||pending_lf){
		if(!geni_poll_bit(port,SE_GENI_M_IRQ_STATUS,M_TX_FIFO_WATERMARK_EN,true))goto timeout;
		used=(unsigned)(mmio_read32(port->se.base+SE_GENI_TX_FIFO_STATUS)&TX_FIFO_WC);
		capacity=used<port->tx_fifo_depth?(port->tx_fifo_depth-used)*MSM_GENI_UART_FIFO_BYTES:0;
		for(bytes=0;bytes<capacity&&(offset<len||pending_lf);bytes++){
			if(!geni_output_next(str,len,&offset,flags,&pending_lf,&character))break;
			word|=(uint32_t)character<<(word_bytes*8U);
			if(++word_bytes<MSM_GENI_UART_FIFO_BYTES)continue;
			mmio_write32(port->se.base+SE_GENI_TX_FIFOn,word);
			word=0,word_bytes=0;
		}
		mem_barrier();
		mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,M_TX_FIFO_WATERMARK_EN);
	}
	if(word_bytes)mmio_write32(port->se.base+SE_GENI_TX_FIFOn,word);
	mem_barrier();
	if(!geni_finish_tx(port,(uint32_t)wire_length))goto failed;
	errno=0;
	return len;
timeout:
	(void)msm_geni_uart_cancel_tx(port);
failed:
	return geni_write_error(ETIMEDOUT);
}
static int geni_putc(device*dev,bool nonblock,uint8_t character){
	geni_port*port;
	bool task_writer;
	ssize_t result;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->se.base))ERET(EINVAL);
	task_writer=dev->driver->type==DRIVER_SERIAL&&
		((serial_driver*)dev->driver)->task_write!=NULL;
	if(task_writer&&mutex_trylock(&port->tx_write_lock))ERET(EAGAIN);
	result=geni_write(dev,nonblock,&character,1,0);
	if(task_writer)mutex_unlock(&port->tx_write_lock);
	if(result==1)return 1;
	return -(errno?:EIO);
}
int msm_geni_uart_attach(geni_port*port){
	device*dev=port->se.dev;
	unsigned index;
	bool serdev=!dev->features.console&&(serdev_controller_has_children(dev)||qca_serdev_has_controller(dev));
	/* One name for the UART, whichever path registers its tty; a serdev UART needs it. */
	int r=tty_reserve_index(dev,&index);
	if(r&&serdev){
		dev_err(dev,"no tty name reserved: %s",strerror(r));
		return r;
	}
	if(r)dev_warn(dev,"no tty name reserved: %s",strerror(r));
	if(!serdev||!(r=msm_geni_uart_serdev_add(port)))return 0;
	/* Another controller owns this host: it is not ours to make a tty. */
	if(r==EEXIST){
		dev_err(dev,"another serdev controller owns the UART");
		return r;
	}
	/*
	 * No client exists before the controller is published, so the UART stays a
	 * tty, root's only: the population registers it, or the probe's end when
	 * the population already ran.
	 */
	dev_warn(dev,"serdev setup failed: %s; the UART stays a tty, root's only",strerror(r));
	dev->features.tty_restricted=true;
	return 0;
}

static int geni_probe(device*dev){
	const geni_uart_desc*desc;
	geni_port*port;
	int r;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!dev->of.match||(desc=dev->of.match->data)==NULL))RET(EINVAL);
	if(unlikely(!dev->res||!dev->res->length))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<SE_GENI_RX_FIFO_STATUS+sizeof(uint32_t)))RET(ERANGE);
	port->se.dev=dev;
	port->se.base=(uint8_t*)(uintptr_t)dev->res->base;
	port->rfr_open=desc->rfr_open;
	bool serdev_port=!dev->features.early&&!desc->console&&!desc->debug&&
		(serdev_controller_has_children(dev)||qca_serdev_has_controller(dev));
	port->early_configured=dev->features.early;
	dev->features.console=dev->features.console||dev->features.early||
		desc->console||desc->debug||!serdev_port;
	dev->features.logger=dev->features.console;
	port->dma_capable=msm_geni_uart_dma_enabled(
		desc,dev->features.early,dev->features.console);
	msm_geni_uart_runtime_init(port);
	/*
	 * As Linux qcom_geni_serial: a port that serves a serdev client starts
	 * its SE when the client opens it, not at probe. After a kexec the
	 * client's chip is in whatever state the previous OS left, and starting
	 * RX on it at probe reset the SoC in some boots.
	 */
	if(dev->features.early)r=geni_setup(port);
	else if(serdev_port)r=0;
	else r=geni_late_setup(port);
	if(r!=0){
		msm_geni_uart_release_resources(port);
		return r;
	}
	if((r=msm_geni_uart_attach(port))){
		if(msm_geni_uart_stop_io(port)){
			dev->remove_pending=true;
			dev->remove_detach_only=false;
		}else msm_geni_uart_release_resources(port);
		return r;
	}
	dev_info(dev,"%s at 0x%"FMT_H64" (0x%"FMT_H64")",desc->name,dev->res->real,dev->res->base);
	return 0;
}
static int geni_remove(device*dev){
	geni_port*port;
	int r;
	if(!dev||!(port=dev->data))return EINVAL;
	if((r=msm_geni_uart_serdev_remove(port)))return r;
	if(!port->early_configured&&!dev->features.console){
		if((r=msm_geni_uart_stop_io(port)))return r;
	}else msm_geni_uart_runtime_remove(port);
	msm_geni_uart_release_resources(port);
	return 0;
}
#endif
static const of_match msm_geni_console_of_match[]={
	OF_MATCH("qcom,msm-geni-console",&uart_msm_geni_console),
	OF_MATCH("qcom,geni-debug-uart",&uart_msm_geni_debug),
	OF_MATCH("qcom,sa8255p-geni-debug-uart",&uart_msm_geni_debug),
	{NULL,NULL},
};
static const of_match msm_geni_uart_of_match[]={
	OF_MATCH("qcom,msm-geni-serial-hs",&uart_msm_geni_legacy_uart),
	OF_MATCH("qcom,geni-uart",&uart_msm_geni_uart),
	OF_MATCH("qcom,sa8255p-geni-uart",&uart_msm_geni_uart),
	{NULL,NULL},
};
#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(msm_geni_acpi,msm_geni_console_of_match,false);
ACPI_DRIVER_HOST(msm_geni_acpi,msm_geni_uart_of_match,false);
#else
extern const struct driver_acpi_ops msm_geni_acpi;

static serial_driver msm_geni_console={
	.driver={
		.acpi=&msm_geni_acpi,
		.id="msm-geni-console",
		.name="Qualcomm QUP GENI console driver",
		.type=DRIVER_SERIAL,
		.probe=geni_probe,
		.remove=geni_remove,
		.data_size=sizeof(geni_port),
		.of=(of_match*)msm_geni_console_of_match,
		.features={
			.mmio=true,
			.early=true,
			.console=true,
			.logger=true,
			.translatable=true,
		},
	},
	.tty={.name_prefix="ttyMSM",.major=204,.minor=213,.count=1},
	.putc=geni_putc,
	.getc=msm_geni_uart_getc,
	.write=geni_write,
	.lend=geni_lend,
	.lent_active=geni_lent_active,
	.rx_wait=msm_geni_uart_rx_wait,
	.rx_event_wait=msm_geni_uart_rx_event_wait,
	.rx_event_cancel=msm_geni_uart_rx_event_cancel,
};
static serial_driver msm_geni_uart={
	.driver={
		.acpi=&msm_geni_acpi,
		.id="msm-geni-uart",
		.name="Qualcomm QUP GENI UART driver",
		.type=DRIVER_SERIAL,
		.probe=geni_probe,
		.remove=geni_remove,
		.data_size=sizeof(geni_port),
		.of=(of_match*)msm_geni_uart_of_match,
		.features={.mmio=true,.early=true,.logger=true,.translatable=true},
	},
	.tty={.name_prefix="ttyHS",.major=204,.minor=214,.count=1},
	.putc=geni_putc,
	.getc=msm_geni_uart_getc,
	.task_write=geni_task_write,
	.lend=geni_lend,
	.lent_active=geni_lent_active,
	.rx_wait=msm_geni_uart_rx_wait,
	.rx_event_wait=msm_geni_uart_rx_event_wait,
	.rx_event_cancel=msm_geni_uart_rx_event_cancel,
	.tx_drain_ready = msm_geni_uart_state_ready,
	.get_configuration=msm_geni_uart_get_configuration,
	.set_configuration=msm_geni_uart_set_configuration,
	.get_control=msm_geni_uart_get_control,
	.set_control=msm_geni_uart_set_control,
};
REGISTER_DRIVER(msm_geni_console);
REGISTER_DRIVER(msm_geni_uart);

int msm_geni_uart_start_io(geni_port*port){
	int r=msm_geni_uart_prepare_runtime(port->se.dev,port);
	if(r)return r;
	if((r=geni_setup(port)))return r;
	return msm_geni_uart_irq_start(port)?0:port->irq_error?:EPROBE_DEFER;
}

int msm_geni_uart_stop_io(geni_port*port){
	msm_geni_uart_runtime_remove(port);
	/* A serdev port that was never opened has no SE running to stop. */
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE))return 0;
	msm_geni_uart_dma_stop_rx(port,true);
	if(!msm_geni_uart_cancel_tx(port))return ETIMEDOUT;
	if((mmio_read32(port->se.base+SE_GENI_STATUS)&S_GENI_CMD_ACTIVE)&&
		!msm_geni_uart_abort_rx(port))return ETIMEDOUT;
	return 0;
}

int msm_geni_uart_set_baud(geni_port*port,unsigned baud){
	int r,restart;
	bool armed;
	if(!port||port->early_configured||port->se.dev->features.console)return ENOTSUP;
	if(baud<300||baud>8000000)return EINVAL;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	if(port->lent||port->tx_active||geni_buffer_count(&port->tx_buffer)){
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		r=EBUSY;
		goto done;
	}
	port->changing=true;
	armed=port->irq_armed;
	unsigned old_baud=port->baud_rate;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	r=msm_geni_uart_stop_io(port);
	restart=r;
	if(!r){
		r=geni_config_baud(port,baud);
		if(r)restart=geni_config_baud(port,old_baud);
		if(!restart)restart=geni_setup(port);
	}
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->changing=false;
	if(restart)port->io_error=restart;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(!r)r=restart;
	if(!restart&&armed&&!msm_geni_uart_irq_start(port)&&!r)r=port->irq_error?:EPROBE_DEFER;
	if(port->io_active)schedule_delayed_work(&port->receive_work,0);
done:
	mutex_unlock(&port->configuration_lock);
	return r;
}
#endif
