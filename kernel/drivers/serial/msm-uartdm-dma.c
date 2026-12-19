/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-uartdm-private.h"
#include<errno.h>
#include<stdlib.h>
#include<libfdt.h>
#include<platform.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>

static void uartdm_dma_rx_work(work_struct*work);

static void uartdm_dma_tx_waits_free(uartdm_port*port){
	uartdm_dma_wait*wait;
	while((wait=port->tx_waits)){
		port->tx_waits=wait->next;
		free(wait);
	}
}

static void uartdm_dma_tx_wait_retire(uartdm_port*port,uartdm_dma_wait*wait){
	uintn_t flags;
	if(!wait)return;
	flags=spinlock_lock_irqsave(&port->tx_lock);
	wait->active=false;
	wait->next=port->tx_waits;
	port->tx_waits=wait;
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
}

static void uartdm_dma_waits_free(uartdm_port*port,bool all){
	uartdm_dma_wait*wait,**link;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	link=&port->rx_waits;
	while((wait=*link)){
		if(all||!wait->active){
			*link=wait->next;
			free(wait);
			continue;
		}
		link=&wait->next;
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static uartdm_dma_wait*uartdm_dma_wait_new(uartdm_port*port){
	uartdm_dma_wait*wait=zalloc(sizeof(*wait));
	uintn_t flags;
	if(!wait)return NULL;
	wait->port=port;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	wait->next=port->rx_waits;
	port->rx_waits=wait;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return wait;
}

static void uartdm_dma_wait_deactivate(uartdm_port*port,uint32_t generation){
	uartdm_dma_wait*wait;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	for(wait=port->rx_waits;wait;wait=wait->next)
		if(wait->generation==generation)wait->active=false;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

void uartdm_dma_port_init(uartdm_port*port){
	if(!port)return;
	INIT_WORK(&port->rx_dma_work,uartdm_dma_rx_work);
}

static dma_addr_t uartdm_map_default(
	uartdm_port*port,void*cpu,size_t len,dma_direction dir
){
	return dma_map_single(port->dev,cpu,len,dir);
}

static void*uartdm_alloc_default(uartdm_port*port,size_t size,dma_addr_t*addr){
	return dma_alloc_coherent(port->dev,size,addr);
}

static void uartdm_free_default(
	uartdm_port*port,size_t size,void*cpu,dma_addr_t addr
){
	dma_free_coherent(port->dev,size,cpu,addr);
}

static void uartdm_unmap_default(
	uartdm_port*port,dma_addr_t addr,size_t len,dma_direction dir
){
	dma_unmap_single(port->dev,addr,len,dir);
}

static dma_async_tx_descriptor*uartdm_prep_default(
	uartdm_port*port,dma_chan*chan,const dma_sg*sg,unsigned count,
	dma_transfer_direction direction,unsigned flags
){
	(void)port;
	return dmaengine_prep_slave_sg(chan,sg,count,direction,flags);
}

static dma_cookie_t uartdm_submit_default(
	uartdm_port*port,dma_async_tx_descriptor*desc
){
	(void)port;
	return dmaengine_submit(desc);
}

static void uartdm_issue_default(uartdm_port*port,dma_chan*chan){
	(void)port;
	dma_async_issue_pending(chan);
}

static int uartdm_terminate_default(uartdm_port*port,dma_chan*chan){
	(void)port;
	return dmaengine_terminate_all(chan);
}

static int uartdm_config_default(
	uartdm_port*port,dma_chan*chan,const dma_slave_config*configuration
){
	(void)port;
	return dmaengine_slave_config(chan,configuration);
}

static int uartdm_free_desc_default(
	uartdm_port*port,dma_async_tx_descriptor*desc
){
	(void)port;
	return dmaengine_desc_free(desc);
}

static int uartdm_status_default(
	uartdm_port*port,dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state
){
	(void)port;
	return dmaengine_tx_status(chan,cookie,state);
}

static const uartdm_dma_ops uartdm_dma_default={
	.alloc=uartdm_alloc_default,
	.free=uartdm_free_default,
	.map=uartdm_map_default,
	.unmap=uartdm_unmap_default,
	.prep=uartdm_prep_default,
	.submit=uartdm_submit_default,
	.issue=uartdm_issue_default,
	.terminate=uartdm_terminate_default,
	.config=uartdm_config_default,
	.free_desc=uartdm_free_desc_default,
	.status=uartdm_status_default,
};

const uartdm_dma_ops*uartdm_dma_ops_get(uartdm_port*port){
	return port&&port->dma_ops?port->dma_ops:&uartdm_dma_default;
}

static int uartdm_dma_configure(uartdm_port*port){
	const uartdm_dma_ops*ops;
	dma_slave_config tx={0},rx={0};
	uint64_t base;
	int r;
	if(!port||!port->dev||!port->dev->res)return EINVAL;
	if(!(ops=uartdm_dma_ops_get(port))||!ops->config)return ENODEV;
	base=port->dev->res->real;
	if(base>UINT64_MAX-UARTDM_TF)return EOVERFLOW;
	rx.direction=DMA_DEV_TO_MEM;
	rx.src_addr=base+UARTDM_RF;
	rx.src_maxburst=UARTDM_DMA_BURST;
	tx.direction=DMA_MEM_TO_DEV;
	tx.dst_addr=base+UARTDM_TF;
	tx.dst_maxburst=UARTDM_DMA_BURST;
	if((r=ops->config(port,port->rx_channel,&rx))!=0)return r;
	return ops->config(port,port->tx_channel,&tx);
}

static void uartdm_dma_drop_channels(uartdm_port*port){
	if(port->rx_channel)dma_release_chan(port->rx_channel);
	if(port->tx_channel)dma_release_chan(port->tx_channel);
	port->rx_channel=port->tx_channel=NULL;
	port->dma_enabled=false;
}

int uartdm_dma_setup(uartdm_port*port){
	const uartdm_dma_ops*ops;
	int r;
	if(!port||!port->dev||!port->tx_channel||!port->rx_channel)return EINVAL;
	if(!port->rx_dma_cpu&&!uartdm_dma_allowed(port))return 0;
	if(!(ops=uartdm_dma_ops_get(port))||!ops->alloc||!ops->free)return ENODEV;
	if(!port->rx_dma_cpu){
		port->rx_dma_cpu=ops->alloc(port,UARTDM_RX_DMA_SIZE,
			&port->rx_dma_addr);
		if(!port->rx_dma_cpu)return ENOMEM;
		port->rx_dma_owned=true;
	}
	if((r=uartdm_dma_configure(port))!=0){
		if(port->rx_dma_owned)
			ops->free(port,UARTDM_RX_DMA_SIZE,port->rx_dma_cpu,
				port->rx_dma_addr);
		port->rx_dma_cpu=NULL;
		port->rx_dma_owned=false;
		return r;
	}
	port->dma_enabled=true;
	return 0;
}

int uartdm_dma_init(uartdm_port*port){
	of_phandle_args args;
	int r;
	if(!port||!port->dev)return EINVAL;
	if(port->dma_enabled)return 0;
	if(!uartdm_dma_allowed(port))return 0;
	r=of_parse_phandle_with_args(&port->dev->of,"dmas","#dma-cells",0,&args);
	if(r==-FDT_ERR_NOTFOUND)return 0;
	if(r)return EINVAL;
	if(!port->tx_channel){
		port->tx_channel=dma_request_chan(port->dev,"tx");
		if(!port->tx_channel)return EPROBE_DEFER;
	}
	if(!port->rx_channel){
		port->rx_channel=dma_request_chan(port->dev,"rx");
		if(!port->rx_channel){
			uartdm_dma_drop_channels(port);
			return EPROBE_DEFER;
		}
	}
	if((r=uartdm_dma_setup(port))!=0){
		uartdm_dma_drop_channels(port);
		return r;
	}
	return 0;
}

void uartdm_dma_transfer_reset(uartdm_port*port){
	if(!port)return;
	port->rx_dma_generation++;
	port->tx_dma_generation++;
	port->rx_dma_active=false;
	port->rx_dma_stale=false;
	port->rx_dma_count=0;
}

void uartdm_dma_release(uartdm_port*port){
	const uartdm_dma_ops*ops;
	uintn_t flags;
	if(!port)return;
	uartdm_dma_rx_stop(port,false);
	(void)cancel_work_sync(&port->rx_dma_work);
	uartdm_dma_transfer_reset(port);
	ops=uartdm_dma_ops_get(port);
	if(port->tx_channel&&ops->terminate)(void)ops->terminate(port,port->tx_channel);
	if(port->rx_channel&&ops->terminate)(void)ops->terminate(port,port->rx_channel);
	uartdm_dma_waits_free(port,true);
	flags=spinlock_lock_irqsave(&port->tx_lock);
	uartdm_dma_tx_waits_free(port);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	uartdm_dma_drop_channels(port);
	if(port->rx_dma_cpu&&port->rx_dma_owned&&ops->free){
		ops->free(port,UARTDM_RX_DMA_SIZE,port->rx_dma_cpu,
			port->rx_dma_addr);
		port->rx_dma_cpu=NULL;
		port->rx_dma_owned=false;
	}
}

static void uartdm_dma_store_rx_locked(
	uartdm_port*port,const uint8_t*data,uint32_t count,uint32_t sr
){
	bool received=false;
	for(uint32_t i=0;i<count;i++){
		uint16_t flags=0;
		if(i==0&&(sr&UARTDM_SR_OVERRUN))flags|=UARTDM_RX_ERROR;
		if(i==0&&(sr&UARTDM_SR_PAR_FRAME))flags|=UARTDM_RX_PARITY;
		if(i==0&&(sr&UARTDM_SR_RX_BREAK))flags|=UARTDM_RX_BREAK;
		if(port->break_detected&&!data[i]){
			flags|=UARTDM_RX_BREAK;
			port->break_detected=false;
			port->rx_breaks++;
		}
		if(serial_ring_put(&port->rx,data[i]|flags))received=true;
		else port->rx_dma_dropped++;
	}
	port->rx_dma_bytes+=count;
	if(received)wait_queue_wake_all(&port->rx_event);
}

static void uartdm_dma_reconcile(uartdm_port*port,uint32_t count){
	uint32_t sr,snap;
	uintn_t flags;
	if(!port||!port->rx_dma_cpu)return;
	if(count>UARTDM_RX_DMA_SIZE)count=UARTDM_RX_DMA_SIZE;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	sr=uartdm_read(port,UARTDM_SR);
	snap=uartdm_read(port,UARTDM_RX_TOTAL_SNAP)&UARTDM_SNAP_MASK;
	if(count>snap)count=snap;
	if(sr&UARTDM_SR_OVERRUN){
		port->rx_overruns++;
		uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_ERR);
	}
	if(sr&UARTDM_SR_PAR_FRAME)port->rx_parity_errors++;
	if(sr&UARTDM_SR_RX_BREAK)port->rx_breaks++;
	uartdm_dma_store_rx_locked(port,port->rx_dma_cpu,count,sr);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static void uartdm_dma_rx_complete(void*arg){
	uartdm_dma_wait*wait=arg;
	uartdm_port*port;
	uintn_t flags;
	if(!wait||!(port=wait->port))return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	if(!wait->active||wait->generation!=port->rx_dma_generation||
		!port->rx_dma_active){
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		return;
	}
	wait->active=false;
	wait->done=true;
	port->rx_dma_stale=false;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	(void)schedule_work(&port->rx_dma_work);
}

static void uartdm_dma_rx_work(work_struct*work){
	uartdm_port*port=container_of_work(work,uartdm_port,rx_dma_work);
	const uartdm_dma_ops*ops;
	uint32_t generation,count;
	uintn_t flags;
	if(!port)return;
	ops=uartdm_dma_ops_get(port);
	flags=spinlock_lock_irqsave(&port->rx_lock);
	generation=port->rx_dma_generation;
	count=port->rx_dma_count;
	if(!port->rx_dma_active){
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		return;
	}
	port->rx_dma_active=false;
	port->rx_dma_count=0;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(port->rx_channel&&ops->terminate)(void)ops->terminate(port,port->rx_channel);
	uartdm_write(port,UARTDM_DMEN,uartdm_read(port,UARTDM_DMEN)&
		~UARTDM_DMEN_RX_BAM_ENABLE);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_RX);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_RX_ENABLE);
	uartdm_dma_reconcile(port,count);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_STALE_INT);
	uartdm_write(port,UARTDM_DMRX,UARTDM_DMRX_FULL);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_STALE_EVENT_ENABLE);
	port->imr|=UARTDM_IMR_RXLEV|UARTDM_IMR_RXSTALE;
	uartdm_write(port,UARTDM_IMR,port->imr);
	uartdm_dma_waits_free(port,false);
	if(generation==port->rx_dma_generation)(void)uartdm_dma_rx_start(port);
}

bool uartdm_dma_rx_start(uartdm_port*port){
	const uartdm_dma_ops*ops;
	dma_async_tx_descriptor*desc;
	dma_sg sg;
	uartdm_dma_wait*wait;
	dma_cookie_t cookie;
	uintn_t flags;
	if(!port||!port->dma_enabled||!port->rx_channel||!port->rx_dma_cpu)
		return false;
	if(port->rx_dma_active)return true;
	if(!(ops=uartdm_dma_ops_get(port))||!ops->prep||!ops->submit||!ops->issue)
		return false;
	if(!(wait=uartdm_dma_wait_new(port)))return false;
	sg=(dma_sg){.addr=port->rx_dma_addr,.len=UARTDM_RX_DMA_SIZE};
	desc=ops->prep(port,port->rx_channel,&sg,1,DMA_DEV_TO_MEM,
		DMA_PREP_INTERRUPT);
	if(!desc){
		uartdm_dma_wait_deactivate(port,wait->generation);
		uartdm_dma_waits_free(port,false);
		return false;
	}
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->rx_dma_generation++;
	wait->generation=port->rx_dma_generation;
	wait->active=true;
	desc->callback=uartdm_dma_rx_complete;
	desc->callback_param=wait;
	port->rx_dma_count=UARTDM_RX_DMA_SIZE;
	port->rx_dma_active=true;
	port->rx_dma_stale=false;
	port->old_snap_state=0;
	cookie=ops->submit(port,desc);
	if(cookie==DMA_COOKIE_INVALID){
		port->rx_dma_active=false;
		port->rx_dma_count=0;
		wait->active=false;
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		if(ops->free_desc)(void)ops->free_desc(port,desc);
		uartdm_dma_wait_deactivate(port,wait->generation);
		uartdm_dma_waits_free(port,false);
		return false;
	}
	port->imr&=~(UARTDM_IMR_RXLEV|UARTDM_IMR_RXSTALE);
	uartdm_write(port,UARTDM_IMR,port->imr);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_STALE_INT);
	uartdm_write(port,UARTDM_DMRX,UARTDM_RX_DMA_SIZE);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_STALE_EVENT_ENABLE);
	uartdm_write(port,UARTDM_DMEN,uartdm_read(port,UARTDM_DMEN)|
		UARTDM_DMEN_RX_BAM_ENABLE);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	ops->issue(port,port->rx_channel);
	return true;
}

void uartdm_dma_rx_stale(uartdm_port*port){
	uintn_t flags;
	if(!port||!port->rx_dma_active)return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->rx_dma_stale=true;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	(void)schedule_work(&port->rx_dma_work);
}

void uartdm_dma_rx_stop(uartdm_port*port,bool restart){
	uintn_t flags;
	uint32_t count;
	if(!port)return;
	if(!port->dma_enabled&&!port->rx_dma_active){
		if(restart)(void)uartdm_dma_rx_start(port);
		return;
	}
	flags=spinlock_lock_irqsave(&port->rx_lock);
	count=port->rx_dma_count;
	port->rx_dma_active=false;
	port->rx_dma_count=0;
	port->rx_dma_stale=false;
	port->rx_dma_generation++;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	uartdm_dma_wait_deactivate(port,port->rx_dma_generation-1U);
	(void)cancel_work_sync(&port->rx_dma_work);
	if(port->rx_channel&&uartdm_dma_ops_get(port)->terminate)
		(void)uartdm_dma_ops_get(port)->terminate(port,port->rx_channel);
	uartdm_dma_waits_free(port,false);
	uartdm_write(port,UARTDM_DMEN,uartdm_read(port,UARTDM_DMEN)&
		~UARTDM_DMEN_RX_BAM_ENABLE);
	if(count)uartdm_dma_reconcile(port,count);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_RX);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_RX_ENABLE);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_STALE_INT);
	uartdm_write(port,UARTDM_DMRX,UARTDM_DMRX_FULL);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_STALE_EVENT_ENABLE);
	port->imr|=UARTDM_IMR_RXLEV|UARTDM_IMR_RXSTALE;
	uartdm_write(port,UARTDM_IMR,port->imr);
	if(restart)(void)uartdm_dma_rx_start(port);
}

static void uartdm_dma_tx_complete(void*arg){
	uartdm_dma_wait*wait=arg;
	if(!wait)return;
	__atomic_store_n(&wait->done,true,__ATOMIC_RELEASE);
}

static void uartdm_dma_tx_finish(uartdm_port*port){
	uartdm_write(port,UARTDM_DMEN,uartdm_read(port,UARTDM_DMEN)&
		~UARTDM_DMEN_TX_BAM_ENABLE);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_TX);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_TX_READY);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_TX_ENABLE|UARTDM_CR_RX_ENABLE);
}

int uartdm_dma_tx(
	uartdm_port*port,const uint8_t*str,size_t len,size_t*completed
){
	const uartdm_dma_ops*ops;
	dma_async_tx_descriptor*desc;
	uartdm_dma_wait*wait;
	dma_tx_state state;
	dma_sg sg;
	dma_addr_t addr;
	dma_cookie_t cookie;
	uint64_t deadline;
	size_t done=0;
	uintn_t flags;
	bool quiesced=true;
	int r=0;
	if(completed)*completed=0;
	if(port)port->tx_dma_submitted=false;
	if(!port||!str||!len||!completed)return EINVAL;
	if(!port->dma_enabled||!port->tx_channel||!uartdm_dma_allowed(port))
		return ENODEV;
	if(!sched_can_block())return EBUSY;
	if((r=mutex_lock(&port->dma_tx_lock)))return r;
	if(len>UARTDM_TX_DMA_MAX)len=UARTDM_TX_DMA_MAX;
	if(!(ops=uartdm_dma_ops_get(port))||!ops->prep||!ops->submit||!ops->issue)
		goto unlock;
	if(!ops->map||!ops->unmap){
		r=ENODEV;
		goto unlock;
	}
	addr=ops->map(port,(void*)str,len,DMA_TO_DEVICE);
	if(addr==UINT64_MAX||addr==0){
		r=EIO;
		goto unlock;
	}
	if(!(wait=zalloc(sizeof(*wait)))){
		ops->unmap(port,addr,len,DMA_TO_DEVICE);
		r=ENOMEM;
		goto unlock;
	}
	wait->port=port;
	sg=(dma_sg){.addr=addr,.len=len};
	desc=ops->prep(port,port->tx_channel,&sg,1,DMA_MEM_TO_DEV,
		DMA_PREP_INTERRUPT|DMA_PREP_FENCE);
	if(!desc){
		r=EIO;
		goto unmap;
	}
	flags=spinlock_lock_irqsave(&port->tx_lock);
	wait->generation=++port->tx_dma_generation;
	wait->active=true;
	desc->callback=uartdm_dma_tx_complete;
	desc->callback_param=wait;
	cookie=ops->submit(port,desc);
	if(cookie==DMA_COOKIE_INVALID){
		wait->active=false;
		spinlock_unlock_irqrestore(&port->tx_lock,flags);
		if(ops->free_desc)(void)ops->free_desc(port,desc);
		r=EIO;
		goto unmap;
	}
	port->tx_dma_submitted=true;
	uartdm_write(port,UARTDM_NCF_TX,len);
	uartdm_write(port,UARTDM_DMEN,uartdm_read(port,UARTDM_DMEN)|
		UARTDM_DMEN_TX_BAM_ENABLE);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	ops->issue(port,port->tx_channel);
	deadline=timer_read_milliseconds()+port->dma_timeout_ms;
	while(!__atomic_load_n(&wait->done,__ATOMIC_ACQUIRE)){
		if(timer_read_milliseconds()>=deadline){
			r=ETIMEDOUT;
			break;
		}
		if(sched_can_block())task_msleep(1);
		else cpu_relax();
	}
	if(!r){
		memset(&state,0,sizeof(state));
		if(ops->status)r=ops->status(port,port->tx_channel,cookie,&state);
		if(r==DMA_TX_ERROR)r=EIO;
		else if(r==DMA_TX_COMPLETE)r=0;
		else r=ETIMEDOUT;
		if(!r)done=len-(state.residue<len?state.residue:len);
	}
	wait->active=false;
	if(r){
		int terminate_r;
		dma_status status;
		if(!ops->terminate)quiesced=false;
		else{
			terminate_r=ops->terminate(port,port->tx_channel);
			if(terminate_r)quiesced=false;
		}
		if(quiesced&&ops->status){
			memset(&state,0,sizeof(state));
			status=ops->status(port,port->tx_channel,cookie,&state);
			if((status==DMA_TX_COMPLETE||status==DMA_TX_IN_PROGRESS||
				status==DMA_TX_PAUSED)&&state.residue<=len)
				done=len-state.residue;
		}
	}
	uartdm_dma_tx_finish(port);
	port->tx_dma_bytes+=done;
	*completed=done;
	ops->unmap(port,addr,len,DMA_TO_DEVICE);
	if(r&&!quiesced)uartdm_dma_tx_wait_retire(port,wait);
	else free(wait);
	mutex_unlock(&port->dma_tx_lock);
	return r;
unmap:
	ops->unmap(port,addr,len,DMA_TO_DEVICE);
	free(wait);
unlock:
	mutex_unlock(&port->dma_tx_lock);
	return r;
}
