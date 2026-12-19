/* Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>, SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-geni-private.h"
#include<errno.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define MSM_GENI_S_RX_ERRORS (S_CMD_OVERRUN_EN|S_ILLEGAL_CMD_EN|S_CMD_FAILURE_EN|S_RX_FIFO_RD_ERR_EN|S_RX_FIFO_WR_ERR_EN)
#define MSM_GENI_M_RX_ERRORS (M_RX_FIFO_RD_ERR_EN|M_RX_FIFO_WR_ERR_EN)
#define MSM_GENI_S_RX_IRQS   (S_COMMON_GENI_S_IRQ_EN|S_RX_FIFO_WATERMARK_EN|S_RX_FIFO_LAST_EN)
#define MSM_GENI_M_RX_IRQS   (MSM_GENI_M_RX_ERRORS|M_RX_FIFO_WATERMARK_EN|M_RX_FIFO_LAST_EN)
#define MSM_GENI_M_RX_STATUS (MSM_GENI_M_RX_IRQS|M_SEC_IRQ_EN)
#define MSM_GENI_TOP_IRQS    (BIT(2)|BIT(3))
#define MSM_GENI_IRQ_RETRY_MS 1000U
#define MSM_GENI_RX_POLL_MS   5U

static void msm_geni_uart_rx_restart_locked(geni_port*port){
	if(port->dma_mode){
		port->rx_dma_active=false;
		(void)msm_geni_uart_dma_start_rx(port);
		return;
	}
	uint32_t status=mmio_read32(port->se.base+SE_GENI_STATUS);
	if(status&S_GENI_CMD_ACTIVE)return;
	if(port->rx_recovering){
		mmio_write32(port->se.base+GENI_FORCE_DEFAULT_REG,FORCE_DEFAULT);
		port->rx_recovering=false;
	}
	geni_se_setup_s_cmd(
		&port->se,MSM_GENI_UART_START_READ,
		port->rfr_open?MSM_GENI_UART_PARAM_RFR_OPEN:0
	);
	mem_barrier();
}

static bool msm_geni_uart_drain_rx_locked(geni_port*port,bool*received){
	uint32_t status=mmio_read32(port->se.base+SE_GENI_RX_FIFO_STATUS);
	unsigned words=(unsigned)(status&RX_FIFO_WC_MSK);
	unsigned last=(status&RX_LAST_BYTE_VALID_MSK)>>RX_LAST_BYTE_VALID_SHFT;
	if(!words)return false;
	words=MIN(words,port->rx_fifo_depth?:MSM_GENI_UART_FIFO_DEPTH);
	for(unsigned word=0;word<words;word++){
		uint32_t value=mmio_read32(port->se.base+SE_GENI_RX_FIFOn);
		unsigned bytes=MSM_GENI_UART_FIFO_BYTES;
		if(word+1U==words&&(status&RX_LAST)&&last)bytes=last;
		for(unsigned byte=0;byte<bytes;byte++){
			if(msm_geni_uart_store_rx_locked(port,(uint8_t)value))*received=true;
			value>>=8;
		}
	}
	return true;
}

static bool msm_geni_uart_service_rx_locked(geni_port*port,bool*wake){
	if(port->lent||port->changing)return false;
	if(port->dma_mode)
		return msm_geni_uart_dma_service_rx_locked(port,wake);
	uint32_t master=mmio_read32(port->se.base+SE_GENI_M_IRQ_STATUS)&MSM_GENI_M_RX_STATUS;
	uint32_t secondary=mmio_read32(port->se.base+SE_GENI_S_IRQ_STATUS)&MSM_GENI_S_RX_IRQS;
	uint32_t engine=mmio_read32(port->se.base+SE_GENI_STATUS);
	bool received=false;
	bool drained;
	bool handled;
	bool error=(master&MSM_GENI_M_RX_ERRORS)||(secondary&MSM_GENI_S_RX_ERRORS);
	if(error&&port->io_active){port->io_error=EIO;port->rx_overruns++;}
	if(master)mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,master);
	if(secondary)mmio_write32(port->se.base+SE_GENI_S_IRQ_CLEAR,secondary);
	mem_barrier();
	drained=msm_geni_uart_drain_rx_locked(port,&received);
	handled=master||secondary||drained;
	if(error&&(engine&S_GENI_CMD_ACTIVE)&&!port->rx_recovering){
		port->rx_recovering=true;
		geni_se_abort_s_cmd(&port->se);
		mem_barrier();
	}else if(error&&!(engine&S_GENI_CMD_ACTIVE)){
		port->rx_recovering=true;
	}
	msm_geni_uart_rx_restart_locked(port);
	if(received)*wake=true;
	return handled;
}

static void msm_geni_uart_irq_mask(geni_port*port,bool enable){
	mmio_write32(port->se.base+SE_GENI_M_IRQ_EN,enable?MSM_GENI_M_RX_IRQS:0);
	mmio_write32(port->se.base+SE_GENI_S_IRQ_EN,enable?MSM_GENI_S_RX_IRQS:0);
	mem_barrier();
}

static void msm_geni_uart_rx_events_enable_locked(geni_port*port){
	if(port->rx_events_enabled||port->lent)return;
	if(port->dma_mode){
		port->rx_events_enabled=true;
		return;
	}
	msm_geni_uart_irq_mask(port,true);
	port->rx_events_enabled=true;
}

void msm_geni_uart_rx_events_enable(geni_port*port){
	uintn_t flags;
	if(!port||!port->se.base)return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	msm_geni_uart_rx_events_enable_locked(port);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

void msm_geni_uart_irq_quiesce(geni_port*port){
	if(!port||!port->se.base)return;
	mmio_write32(port->se.base+SE_GENI_M_IRQ_EN,0);
	mmio_write32(port->se.base+SE_GENI_S_IRQ_EN,0);
	mmio_write32(port->se.base+SE_DMA_TX_IRQ_EN,0);
	mmio_write32(port->se.base+SE_DMA_RX_IRQ_EN,0);
	mmio_write32(port->se.base+SE_GSI_EVENT_EN,0);
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,UINT32_MAX);
	mmio_write32(port->se.base+SE_GENI_S_IRQ_CLEAR,UINT32_MAX);
	mmio_write32(port->se.base+SE_DMA_TX_IRQ_CLR,UINT32_MAX);
	mmio_write32(port->se.base+SE_DMA_RX_IRQ_CLR,UINT32_MAX);
	mmio_write32(port->se.base+SE_IRQ_EN,MSM_GENI_TOP_IRQS);
	port->rx_recovering=false;
	port->rx_events_enabled=false;
	mem_barrier();
}

static bool msm_geni_uart_irq_handler(unsigned irq,void*arg){
	geni_port*port=arg;
	bool wake=false,tx_wake=false;
	uintn_t flags;
	(void)irq;
	if(unlikely(!port||!port->se.base))return true;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	for(unsigned pass=0;pass<16U;pass++){
		bool pass_wake=false;
		bool pass_handled=msm_geni_uart_service_tx_locked(port,&tx_wake);
		pass_handled|=msm_geni_uart_dma_service_tx_locked(port,&tx_wake);
		pass_handled|=msm_geni_uart_service_rx_locked(port,&pass_wake);
		if(!pass_handled)break;
		wake|=pass_wake;
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(wake||tx_wake)wait_queue_wake_all(&port->rx_event);
	if(wake&&port->serdev)schedule_delayed_work(&port->receive_work,0);
	if(tx_wake&&port->serdev)serdev_controller_write_wakeup(port->serdev);
	/* A false return permanently masks this dedicated IRQ in the IRQ core. */
	return true;
}

bool msm_geni_uart_irq_start(geni_port*port){
	unsigned irq;
	irq_type type;
	bool newly_armed=false,wake=false;
	uint64_t now;
	uintn_t flags;
	int r=0;
	if(
		!port->se.dev||
		(!__atomic_load_n(&port->runtime_ready,__ATOMIC_ACQUIRE)&&!port->early_configured)||!irq_is_ready()||
		!sched_is_enabled()
	)return false;
	flags=spinlock_lock_irqsave(&port->control_lock);
	now=timer_read_milliseconds();
	if(port->irq_error&&now<port->irq_retry_at)goto fail;
	if(!port->irq_claimed){
		if((r=of_irq_get(&port->se.dev->of,0,&irq,&type))!=0)goto fail;
		if((r=irq_register(irq,msm_geni_uart_irq_handler,port,"msm-geni-uart"))!=0)goto fail;
		port->irq=irq,port->irq_type=type,port->irq_claimed=true;
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0){
			irq_unregister_handler(irq,msm_geni_uart_irq_handler,port);
			port->irq=IRQ_SPURIOUS,port->irq_claimed=false;
			goto fail;
		}
	}
	if(!port->irq_armed){
		uintn_t rx_flags=spinlock_lock_irqsave(&port->rx_lock);
		msm_geni_uart_rx_events_enable_locked(port);
		(void)msm_geni_uart_service_rx_locked(port,&wake);
		spinlock_unlock_irqrestore(&port->rx_lock,rx_flags);
		irq_enable(port->irq);
		port->irq_armed=true;
		newly_armed=true;
	}
	port->irq_error=0;
	port->irq_retry_at=0;
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	if(newly_armed)dev_debug(port->se.dev,"GENI UART RX interrupt %u enabled",port->irq);
	if(wake)wait_queue_wake_all(&port->rx_event);
	if(wake&&port->serdev)schedule_delayed_work(&port->receive_work,0);
	return true;
	fail:
	if(r){
		if(port->irq_error!=r)dev_debug(port->se.dev,"RX interrupt setup failed: %d",r);
		port->irq_error=r;
		port->irq_retry_at=now+MSM_GENI_IRQ_RETRY_MS;
	}
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return false;
}

static bool msm_geni_uart_rx_poll(geni_port*port){
	bool ready,wake=false,report=false;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	msm_geni_uart_rx_events_enable_locked(port);
	(void)msm_geni_uart_service_rx_locked(port,&wake);
	if(
		wake&&__atomic_load_n(&port->irq_armed,__ATOMIC_ACQUIRE)&&
		!port->rx_poll_fallback_reported
	){
		port->rx_poll_fallback_reported=true;
		report=true;
	}
	ready=!serial_ring_empty(&port->rx);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(wake)wait_queue_wake_all(&port->rx_event);
	if(report)dev_debug(
		port->se.dev,
		"RX data recovered by %u ms polling fallback while interrupt %u was armed",
		MSM_GENI_RX_POLL_MS,port->irq
	);
	return ready;
}

static int msm_geni_uart_irq_wait(device*dev,geni_port*port,bool nonblock){
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	int r=0;
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED){
			r=ENODEV;
			break;
		}
		if(!serial_ring_empty(&port->rx))break;
		bool wake=false;
		(void)msm_geni_uart_service_rx_locked(port,&wake);
		if(!serial_ring_empty(&port->rx))break;
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=wait_queue_wait_guarded_irqsave_timeout(
			&port->rx_event,&port->rx_lock,&flags,MSM_GENI_RX_POLL_MS
		))!=0)break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)r=ENODEV;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r;
}

void msm_geni_uart_runtime_init(geni_port*port){
	if(!port)return;
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	mutex_init(&port->tx_write_lock,"msm-geni-write");
	mutex_init(&port->configuration_lock,"msm-geni-configuration");
	port->baud_rate=115200;
	port->rts=true;
	port->rx_event=(wait_queue)wait_queue_initiator("msm-geni-rx");
	port->rx.head=port->rx.tail=0;
	port->irq=IRQ_SPURIOUS;
	port->irq_error=0;
	port->irq_retry_at=0;
}

void msm_geni_uart_runtime_remove(geni_port*port){
	uintn_t flags;
	if(!port)return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	/* The SE registers are reachable only while its resources are on. */
	if(port->se.base&&__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE))
		msm_geni_uart_irq_mask(port,false);
	port->rx_events_enabled=false;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(port->irq_armed){
		irq_disable(port->irq);
		port->irq_armed=false;
	}
	if(port->irq_claimed){
		(void)irq_unregister_handler(port->irq,msm_geni_uart_irq_handler,port);
		port->irq_claimed=false,port->irq=IRQ_SPURIOUS;
	}
	port->rx_poll_fallback_reported=false;
	port->irq_error=0;
	port->irq_retry_at=0;
}

void msm_geni_uart_rx_reset(geni_port*port){
	uintn_t flags;
	if(!port)return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->rx.head=port->rx.tail=0;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

int msm_geni_uart_rx_wait(device*dev,bool nonblock){
	geni_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->se.base))return EINVAL;
	if(__atomic_load_n(&port->runtime_setup,__ATOMIC_ACQUIRE))return EAGAIN;
	if(!__atomic_load_n(&port->runtime_ready,__ATOMIC_ACQUIRE)&&!port->early_configured)return EAGAIN;
	if(msm_geni_uart_rx_poll(port))return 0;
	if(nonblock)return EAGAIN;
	for(;;){
		if(__atomic_load_n(&port->runtime_setup,__ATOMIC_ACQUIRE))return EAGAIN;
		if(msm_geni_uart_rx_poll(port))return 0;
		cpu_relax();
	}
}

int msm_geni_uart_rx_event_wait(device*dev,bool nonblock){
	geni_port*port;
	int r;
	if(unlikely(!dev))return EINVAL;
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	if(unlikely(!(port=dev->data)||!port->se.base))return EINVAL;
	r=msm_geni_uart_prepare_runtime(dev,port);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	if(r!=0&&!port->early_configured)return r;
	if((r==0||port->early_configured)&&msm_geni_uart_irq_start(port)&&sched_can_block())
		return msm_geni_uart_irq_wait(dev,port,nonblock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
		if(!__atomic_load_n(&port->runtime_setup,__ATOMIC_ACQUIRE)&&msm_geni_uart_rx_poll(port)){
			if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
			return 0;
		}
		if(nonblock)return EAGAIN;
		r=msm_geni_uart_prepare_runtime(dev,port);
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
		if((r==0||port->early_configured)&&msm_geni_uart_irq_start(port)&&sched_can_block())return msm_geni_uart_irq_wait(dev,port,false);
		task_msleep(1);
	}
}

void msm_geni_uart_rx_event_cancel(device*dev){
	geni_port*port=dev?dev->data:NULL;
	if(!port)return;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

int msm_geni_uart_getc(device*dev,bool nonblock,uint8_t*character){
	geni_port*port;
	uint16_t value;
	uintn_t flags;
	int r;
	if(unlikely(!character))return -EINVAL;
	*character=0;
	if(unlikely(!dev||!(port=dev->data)||!port->se.base))return -EINVAL;
	if(port->serdev)return -EBUSY;
	if((r=msm_geni_uart_rx_wait(dev,nonblock))!=0){
		errno=r;
		return -r;
	}
	flags=spinlock_lock_irqsave(&port->rx_lock);
	if(!serial_ring_get(&port->rx,&value)){
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		errno=EAGAIN;
		return -EAGAIN;
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	*character=(uint8_t)value;
	errno=0;
	return 1;
}
