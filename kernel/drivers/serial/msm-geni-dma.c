/* Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>, SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-geni-private.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define GENI_UART_START_READ       1U
#define GENI_UART_START_TX         1U
#define GENI_UART_PARAM_RFR_OPEN   BIT(7)
#define GENI_UART_FRAME_BITS       10U
#define GENI_UART_TX_TIMEOUT_MS    20U
#define GENI_UART_DMA_RESET_MS     10U
#define GENI_UART_DMA_STATUS_MASK  (TX_DMA_DONE|RX_DMA_DONE)

bool msm_geni_uart_dma_enabled(
	const geni_uart_desc*desc,bool early,bool console
){
	return desc&&desc->mode==GENI_SE_DMA&&!desc->debug&&!desc->console&&
		!early&&!console;
}

bool msm_geni_uart_fifo_required(const geni_port*port){
	return !port||port->early_configured||(port->se.dev&&
		(port->se.dev->features.early||port->se.dev->features.console||
		port->se.dev->features.logger));
}

static int geni_uart_dma_alloc_default(
	geni_port*port,size_t size,uint8_t**cpu,dma_addr_t*address
){
	device*dev=geni_se_dma_device(&port->se);
	uint8_t*buffer;
	dma_addr_t mapped;
	if(!dev||!cpu||!address)return EINVAL;
	if(!(buffer=malloc(size)))return ENOMEM;
	mapped=dma_map_single(dev,buffer,size,DMA_FROM_DEVICE);
	if(mapped==UINT64_MAX){
		free(buffer);
		return EIO;
	}
	*cpu=buffer;
	*address=mapped;
	return 0;
}

static void geni_uart_dma_free_default(
	geni_port*port,size_t size,void*cpu,dma_addr_t address
){
	device*dev=geni_se_dma_device(&port->se);
	if(dev&&address!=UINT64_MAX)dma_unmap_single(dev,address,size,
		DMA_FROM_DEVICE);
	free(cpu);
}

static void geni_uart_dma_sync_default(
	geni_port*port,dma_addr_t address,size_t size,dma_direction dir
){
	device*dev=geni_se_dma_device(&port->se);
	if(dev&&address!=UINT64_MAX)dma_sync_single_for_cpu(dev,address,size,dir);
}

static int geni_uart_dma_map_tx_default(
	geni_port*port,void*buffer,size_t length,dma_addr_t*address
){
	return geni_se_tx_dma_prep(&port->se,buffer,length,address);
}

static void geni_uart_dma_unmap_tx_default(
	geni_port*port,dma_addr_t address,size_t length
){
	geni_se_tx_dma_unprep(&port->se,address,length);
}

static const geni_uart_dma_ops geni_uart_dma_default={
	.alloc_rx=geni_uart_dma_alloc_default,
	.free_rx=geni_uart_dma_free_default,
	.sync_rx=geni_uart_dma_sync_default,
	.map_tx=geni_uart_dma_map_tx_default,
	.unmap_tx=geni_uart_dma_unmap_tx_default,
};

static const geni_uart_dma_ops*geni_uart_dma_ops_get(geni_port*port){
	return port&&port->dma_ops?port->dma_ops:&geni_uart_dma_default;
}

static bool geni_uart_dma_poll(
	geni_port*port,unsigned offset,uint32_t mask,bool set,uint64_t timeout_ms
){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	for(;;){
		if((bool)(mmio_read32(port->se.base+offset)&mask)==set)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		if(sched_can_block())task_msleep(1);
		else cpu_relax();
	}
}

static void geni_uart_dma_deliver_locked(
	geni_port*port,size_t length,bool*wake
){
	const geni_uart_dma_ops*ops=geni_uart_dma_ops_get(port);
	length=MIN(length,port->rx_dma_size);
	if(!length||!port->rx_dma_buf)return;
	if(ops->sync_rx)
		ops->sync_rx(port,port->rx_dma_addr,port->rx_dma_size,DMA_FROM_DEVICE);
	for(size_t i=0;i<length;i++)
		if(msm_geni_uart_store_rx_locked(port,port->rx_dma_buf[i])&&wake)
			*wake=true;
	if(ops->sync_rx)
		ops->sync_rx(port,port->rx_dma_addr,port->rx_dma_size,DMA_TO_DEVICE);
}

static size_t geni_uart_dma_length(geni_port*port){
	return MIN((size_t)mmio_read32(port->se.base+SE_DMA_RX_LEN_IN),
		port->rx_dma_size);
}

static void geni_uart_dma_reset_rx(geni_port*port){
	mmio_write32(port->se.base+SE_DMA_RX_FSM_RST,1);
	mem_barrier();
	(void)geni_uart_dma_poll(port,SE_DMA_RX_IRQ_STAT,RX_RESET_DONE,true,
		GENI_UART_DMA_RESET_MS);
	mmio_write32(port->se.base+SE_DMA_RX_IRQ_CLR,UINT32_MAX);
	mem_barrier();
}

static void geni_uart_dma_reset_tx(geni_port*port){
	mmio_write32(port->se.base+SE_DMA_TX_FSM_RST,1);
	mem_barrier();
	(void)geni_uart_dma_poll(port,SE_DMA_TX_IRQ_STAT,TX_RESET_DONE,true,
		GENI_UART_DMA_RESET_MS);
	mmio_write32(port->se.base+SE_DMA_TX_IRQ_CLR,
		TX_RESET_DONE|TX_DMA_DONE|TX_EOT|TX_SBE);
	mem_barrier();
}

int msm_geni_uart_dma_init(geni_port*port){
	const geni_uart_dma_ops*ops;
	int r;
	if(!port||!port->se.base)return EINVAL;
	if(!port->dma_mode||msm_geni_uart_fifo_required(port))return 0;
	if(port->rx_dma_buf)return 0;
	if(!(ops=geni_uart_dma_ops_get(port))||!ops->alloc_rx||!ops->free_rx)
		return ENODEV;
	if((r=ops->alloc_rx(port,MSM_GENI_RX_DMA_SIZE,&port->rx_dma_buf,
		&port->rx_dma_addr))!=0)return r;
	port->rx_dma_size=MSM_GENI_RX_DMA_SIZE;
	return 0;
}

void msm_geni_uart_dma_release(geni_port*port){
	const geni_uart_dma_ops*ops;
	if(!port)return;
	ops=geni_uart_dma_ops_get(port);
	if(port->rx_dma_active)msm_geni_uart_dma_stop_rx(port,false);
	if(port->rx_dma_buf&&ops->free_rx)
		ops->free_rx(port,port->rx_dma_size,port->rx_dma_buf,
			port->rx_dma_addr);
	port->rx_dma_buf=NULL;
	port->rx_dma_addr=UINT64_MAX;
	port->rx_dma_size=0;
}

int msm_geni_uart_dma_start_rx(geni_port*port){
	int r;
	if(!port||!port->se.base)return EINVAL;
	if(!port->dma_mode||msm_geni_uart_fifo_required(port))return ENOTSUP;
	if(port->rx_dma_active)return 0;
	if((r=msm_geni_uart_dma_init(port))!=0)return r;
	mmio_write32(port->se.base+SE_DMA_RX_IRQ_CLR,UINT32_MAX);
	geni_se_setup_s_cmd(&port->se,GENI_UART_START_READ,
		port->rfr_open?GENI_UART_PARAM_RFR_OPEN:0);
	mem_barrier();
	geni_se_rx_init_dma(&port->se,port->rx_dma_addr,port->rx_dma_size);
	port->rx_dma_active=true;
	return 0;
}

void msm_geni_uart_dma_stop_rx(geni_port*port,bool flush){
	uintn_t flags;
	bool wake=false;
	size_t length=0;
	if(!port||!port->se.base)return;
	if(port->rx_dma_active){
		if(mmio_read32(port->se.base+SE_GENI_STATUS)&S_GENI_CMD_ACTIVE){
			geni_se_cancel_s_cmd(&port->se);
			mem_barrier();
			if(!geni_uart_dma_poll(port,SE_DMA_RX_IRQ_STAT,RX_EOT,
				true,GENI_UART_DMA_RESET_MS)){
				geni_se_abort_s_cmd(&port->se);
				mem_barrier();
				(void)geni_uart_dma_poll(port,SE_DMA_RX_IRQ_STAT,
					RX_RESET_DONE,true,GENI_UART_DMA_RESET_MS);
			}
		}
		if(flush)length=geni_uart_dma_length(port);
		geni_uart_dma_reset_rx(port);
		port->rx_dma_active=false;
	}else if(flush)length=geni_uart_dma_length(port);
	mmio_write32(port->se.base+SE_DMA_RX_IRQ_EN,0);
	mmio_write32(port->se.base+SE_GENI_S_IRQ_CLEAR,UINT32_MAX);
	if(length){
		flags=spinlock_lock_irqsave(&port->rx_lock);
		geni_uart_dma_deliver_locked(port,length,&wake);
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
	}
	if(wake)wait_queue_wake_all(&port->rx_event);
}

bool msm_geni_uart_dma_service_rx_locked(geni_port*port,bool*wake){
	uint32_t status;
	size_t length;
	if(!port||!port->dma_mode||!port->rx_dma_active||!port->rx_dma_buf)
		return false;
	status=mmio_read32(port->se.base+SE_DMA_RX_IRQ_STAT);
	if(!status)return false;
	mmio_write32(port->se.base+SE_DMA_RX_IRQ_CLR,status);
	mem_barrier();
	if(status&RX_RESET_DONE)return true;
	if(status&RX_DMA_PARITY_ERR)port->rx_parity_errors++;
	if(status&RX_DMA_BREAK)port->rx_breaks++;
	if(status&RX_SBE){
		port->rx_overruns++;
		if(port->io_active)port->io_error=EIO;
		port->rx_dma_active=false;
		geni_se_abort_s_cmd(&port->se);
		mem_barrier();
		geni_uart_dma_reset_rx(port);
		if(msm_geni_uart_dma_start_rx(port))port->rx_dma_active=false;
		return true;
	}
	if(status&(RX_DMA_DONE|RX_EOT)){
		length=geni_uart_dma_length(port);
		geni_uart_dma_deliver_locked(port,length,wake);
		geni_se_rx_init_dma(&port->se,port->rx_dma_addr,port->rx_dma_size);
	}
	return true;
}

bool msm_geni_uart_dma_service_tx_locked(geni_port*port,bool*wake){
	uint32_t status;
	if(!port||!port->dma_mode||!port->se.base)return false;
	status=mmio_read32(port->se.base+SE_DMA_TX_IRQ_STAT);
	if(!status)return false;
	mmio_write32(port->se.base+SE_DMA_TX_IRQ_CLR,status);
	mem_barrier();
	if(port->tx_dma_active)
		__atomic_fetch_or(&port->tx_dma_status,status,__ATOMIC_RELEASE);
	if(wake)*wake=true;
	return true;
}

int msm_geni_uart_dma_tx(
	geni_port*port,uint8_t*buffer,size_t length,size_t*completed
){
	const geni_uart_dma_ops*ops;
	dma_addr_t address=UINT64_MAX;
	uint64_t timeout,deadline;
	uint32_t status=0;
	bool mapped=false;
	int r=0;
	if(completed)*completed=0;
	if(!port||!buffer||!length||!completed)return EINVAL;
	if(!port->dma_mode||!port->se.base||msm_geni_uart_fifo_required(port))
		return ENOTSUP;
	if(!sched_can_block())return EBUSY;
	if(length>UINT32_MAX)return ERANGE;
	if(!(ops=geni_uart_dma_ops_get(port))||!ops->map_tx||!ops->unmap_tx)
		return ENODEV;
	if(!msm_geni_uart_setup_tx(port,(uint32_t)length))return EIO;
	__atomic_store_n(&port->tx_dma_status,0,__ATOMIC_RELEASE);
	mmio_write32(port->se.base+SE_DMA_TX_IRQ_CLR,
		TX_RESET_DONE|TX_DMA_DONE|TX_EOT|TX_SBE);
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,M_CMD_DONE_EN);
	if((r=ops->map_tx(port,buffer,length,&address))!=0){
		(void)msm_geni_uart_cancel_tx(port);
		return r;
	}
	mapped=true;
	mmio_write32(port->se.base+SE_DMA_TX_IRQ_EN,0);
	port->tx_dma_active=true;
	port->tx_dma_generation++;
	timeout=GENI_UART_TX_TIMEOUT_MS+
		((uint64_t)length*GENI_UART_FRAME_BITS*1000U+
		(port->baud_rate?:115200U)-1U)/(port->baud_rate?:115200U);
	deadline=timer_read_milliseconds()+timeout;
	for(;;){
		status=__atomic_load_n(&port->tx_dma_status,__ATOMIC_ACQUIRE);
		if(!status)status=mmio_read32(port->se.base+SE_DMA_TX_IRQ_STAT);
		if(status&(TX_DMA_DONE|TX_EOT|TX_SBE))break;
		if(timer_read_milliseconds()>=deadline){
			r=ETIMEDOUT;
			break;
		}
		if(sched_can_block())task_msleep(1);
		else cpu_relax();
	}
	if(!r&&(status&TX_SBE))r=EIO;
	if(status)mmio_write32(port->se.base+SE_DMA_TX_IRQ_CLR,status);
	if(!r&&!geni_uart_dma_poll(port,SE_GENI_STATUS,M_GENI_CMD_ACTIVE,
		false,GENI_UART_TX_TIMEOUT_MS))r=ETIMEDOUT;
	if(r){
		geni_uart_dma_reset_tx(port);
		(void)msm_geni_uart_cancel_tx(port);
	}
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,M_CMD_DONE_EN);
	if(mapped)ops->unmap_tx(port,address,length);
	port->tx_dma_active=false;
	if(!r)*completed=length;
	return r;
}
