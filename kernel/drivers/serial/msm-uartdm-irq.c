/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-uartdm-private.h"
#include<errno.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>

static void uartdm_store_rx(uartdm_port*port,uint8_t value,uint16_t flags,bool*received){
	if(serial_ring_put(&port->rx,value|flags))*received=true;
	else port->rx_dropped++;
}

static void uartdm_reset_receive(uartdm_port*port){
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_STALE_INT);
	uartdm_write(port,UARTDM_DMRX,UARTDM_DMRX_FULL);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_STALE_EVENT_ENABLE);
}

void uartdm_rx_service(uartdm_port*port,uint32_t misr){
	bool received=false;
	uint32_t sr,word,count,snap=0;
	uintn_t flags;
	if(!port||!port->io.ptr)return;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	sr=uartdm_read(port,UARTDM_SR);
	if(sr&UARTDM_SR_OVERRUN){
		port->rx_overruns++;
		uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_ERR);
	}
	if(misr&UARTDM_IMR_RXSTALE){
		snap=uartdm_read(port,UARTDM_RX_TOTAL_SNAP)&UARTDM_SNAP_MASK;
		count=(snap-port->old_snap_state)&UARTDM_SNAP_MASK;
		port->old_snap_state=snap;
	}else{
		count=4U*(uartdm_read(port,UARTDM_RFWR)&0xffffU);
		port->old_snap_state=(port->old_snap_state+count)&UARTDM_SNAP_MASK;
	}
	unsigned remaining=count;
	while(remaining){
		unsigned bytes,index;
		bool parity,word_break,break_byte=false;
		sr=uartdm_read(port,UARTDM_SR);
		if(!(sr&UARTDM_SR_RX_READY))break;
		word=uartdm_read(port,UARTDM_RF);
		bytes=remaining>4U?4U:remaining;
		parity=!!(sr&UARTDM_SR_PAR_FRAME);
		word_break=!!(sr&UARTDM_SR_RX_BREAK);
		if(parity)port->rx_parity_errors++;
		if(word_break)port->rx_breaks++;
		for(index=0;index<bytes;index++){
			uint8_t value=word>>(index*8U);
			uint16_t value_flags=0;
			if(parity&&index==0)value_flags|=UARTDM_RX_PARITY;
			if(word_break)value_flags|=UARTDM_RX_BREAK;
			if(port->break_detected&&value==0){
				value_flags|=UARTDM_RX_BREAK;
				port->break_detected=false;
				break_byte=true;
			}
			uartdm_store_rx(port,value,value_flags,&received);
		}
		if(break_byte)port->rx_breaks++;
		if(parity||word_break)
			uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_ERR);
		remaining-=bytes;
	}
	if(remaining)port->old_snap_state=(port->old_snap_state-remaining)&UARTDM_SNAP_MASK;
	if(misr&UARTDM_IMR_RXSTALE){
		if(!remaining)port->old_snap_state=0;
		uartdm_reset_receive(port);
	}
	if(received)wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

bool uartdm_rx_poll(uartdm_port*port){
	bool received=false;
	uintn_t flags;
	if(!port||!port->io.ptr)return false;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	for(unsigned pass=0;pass<UARTDM_FIFO_BYTES/4U;pass++){
		uint32_t sr=uartdm_read(port,UARTDM_SR);
		if(!(sr&UARTDM_SR_RX_READY))break;
		uint32_t word=uartdm_read(port,UARTDM_RF);
		bool parity=!!(sr&UARTDM_SR_PAR_FRAME);
		bool word_break=!!(sr&UARTDM_SR_RX_BREAK);
		if(parity)port->rx_parity_errors++;
		if(word_break)port->rx_breaks++;
		for(unsigned index=0;index<4;index++){
			uint16_t value_flags=0;
			if(parity&&index==0)value_flags|=UARTDM_RX_PARITY;
			if(word_break)value_flags|=UARTDM_RX_BREAK;
			uartdm_store_rx(port,word>>(index*8U),value_flags,&received);
		}
		if(parity||word_break)
			uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_ERR);
	}
	if(received)wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return received;
}

bool uartdm_tx_drain_locked(uartdm_port*port){
	uint16_t value;
	if(!port||!port->io.ptr)return false;
	while(uartdm_read(port,UARTDM_SR)&UARTDM_SR_TX_READY){
		uint8_t bytes[4];
		uint32_t word=0;
		unsigned count=0;
		while(count<4U&&serial_ring_get(&port->tx,&value))
			bytes[count++]=value;
		if(!count)break;
		for(unsigned i=0;i<count;i++)word|=(uint32_t)bytes[i]<<(i*8U);
		uartdm_write(port,UARTDM_NCF_TX,count);
		uartdm_write(port,UARTDM_TF,word);
	}
	return !serial_ring_empty(&port->tx);
}

bool uartdm_tx_service(uartdm_port*port){
	bool more;
	uintn_t flags;
	if(!port||!port->io.ptr)return false;
	flags=spinlock_lock_irqsave(&port->tx_lock);
	more=uartdm_tx_drain_locked(port);
	if(more)port->imr|=UARTDM_IMR_TXLEV;
	else port->imr&=~UARTDM_IMR_TXLEV;
	uartdm_write(port,UARTDM_IMR,port->imr);
	spinlock_unlock_irqrestore(&port->tx_lock,flags);
	return more;
}

void uartdm_tx_kick(uartdm_port*port){
	uintn_t flags;
	if(!port||!port->io.ptr)return;
	flags=spinlock_lock_irqsave(&port->control_lock);
	spinlock_lock(&port->tx_lock);
	if(uartdm_read(port,UARTDM_SR)&UARTDM_SR_TX_READY){
		if(uartdm_tx_drain_locked(port))port->imr|=UARTDM_IMR_TXLEV;
		else port->imr&=~UARTDM_IMR_TXLEV;
	}else port->imr|=UARTDM_IMR_TXLEV;
	uartdm_write(port,UARTDM_IMR,port->imr);
	spinlock_unlock(&port->tx_lock);
	spinlock_unlock_irqrestore(&port->control_lock,flags);
}

bool uartdm_irq(unsigned irq,void*arg){
	uartdm_port*port=arg;
	uint32_t misr;
	bool handled=false;
	(void)irq;
	if(!port||!port->io.ptr)return false;
	spinlock_lock(&port->control_lock);
	misr=uartdm_read(port,UARTDM_MISR);
	if(misr){
		handled=true;
		if(misr&UARTDM_IMR_RXBREAK_START){
			port->break_detected=true;
			uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_RXBREAK_START);
		}
	if(misr&(UARTDM_IMR_RXLEV|UARTDM_IMR_RXSTALE)){
		if(port->rx_dma_active&&(misr&UARTDM_IMR_RXSTALE))
			uartdm_dma_rx_stale(port);
		else if(!port->rx_dma_active)
			uartdm_rx_service(port,misr);
	}
		if(misr&UARTDM_IMR_TXLEV)uartdm_tx_service(port);
		if(misr&UARTDM_IMR_DELTA_CTS){
			port->cts_changes++;
			uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_CTS);
		}
	}
	spinlock_unlock(&port->control_lock);
	return handled;
}

bool uartdm_irq_start(uartdm_port*port){
	uintn_t flags;
	irq_type type;
	unsigned irq;
	int r;
	if(!port||!port->dev)return false;
	if(port->irq_claimed)return true;
	if(!irq_is_ready()||!sched_is_enabled()||!sched_can_block())return false;
	flags=spinlock_lock_irqsave(&port->control_lock);
	irq=port->irq,type=port->irq_type;
	if(of_irq_get(&port->dev->of,0,&irq,&type)!=0||
		irq_register(irq,uartdm_irq,port,"msm-uartdm")!=0){
		spinlock_unlock_irqrestore(&port->control_lock,flags);
		return false;
	}
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0){
		irq_unregister_handler(irq,uartdm_irq,port);
		spinlock_unlock_irqrestore(&port->control_lock,flags);
		return false;
	}
	port->irq=irq,port->irq_type=type,port->irq_claimed=true;
	irq_enable(irq);
	port->irq_armed=true;
	port->irq_running=true;
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return true;
}

void uartdm_irq_stop(uartdm_port*port){
	unsigned irq;
	if(!port||!port->irq_claimed)return;
	spinlock_lock(&port->control_lock);
	port->imr=0;
	uartdm_write(port,UARTDM_IMR,0);
	irq=port->irq;
	port->irq_running=false;
	port->irq_claimed=false;
	port->irq_armed=false;
	spinlock_unlock(&port->control_lock);
	irq_disable(irq);
	(void)irq_unregister_handler(irq,uartdm_irq,port);
}
