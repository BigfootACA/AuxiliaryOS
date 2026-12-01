#include "e1000-main-private.h"
#include<kernel/task/handoff.h>

void e1000_stat_error(e1000_adapter*a,bool receive){
	/* The interrupt handler can report errors.  Do not take netdev->lock
	 * here: the netdevice core acquires it without masking local IRQs. */
	if(receive)__atomic_add_fetch(&a->pending_rx_errors,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&a->pending_tx_errors,1,__ATOMIC_RELAXED);
}

static void e1000_flush_stats(e1000_adapter*a){
	unsigned rx=__atomic_exchange_n(&a->pending_rx_errors,0,__ATOMIC_ACQ_REL);
	unsigned tx=__atomic_exchange_n(&a->pending_tx_errors,0,__ATOMIC_ACQ_REL);
	if(!rx&&!tx)return;
	spinlock_lock(&a->netdev->lock);
	a->netdev->stats.rx_errors+=rx;
	a->netdev->stats.tx_errors+=tx;
	spinlock_unlock(&a->netdev->lock);
}

void e1000_update_link(e1000_adapter*a){
	uint32_t status=e1000_read(a,E1000_STATUS);
	bool link=!!(status&E1000_STATUS_LU);
	if(link!=a->link_up){
		unsigned speed=(status&E1000_STATUS_SPEED_MASK)==E1000_STATUS_SPEED_1000?
			1000:(status&E1000_STATUS_SPEED_MASK)==E1000_STATUS_SPEED_100?100:10;
		a->link_up=link;
		if(link)
			log_debug("%s: link up, %u Mbps, %s duplex",a->netdev->name,speed,status&E1000_STATUS_FD?"full":"half");
		else log_debug("%s: link down",a->netdev->name);
	}
	(void)netdev_set_carrier(a->netdev,link);
}

int e1000_rx_worker(void*arg){
	e1000_adapter*a=arg;
	for(;;){
		bool receive;
		bool link;
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		while(
			!a->worker_stopping&&!a->rx_pending&&!a->link_pending&&
			!__atomic_load_n(&a->pending_rx_errors,__ATOMIC_ACQUIRE)&&
			!__atomic_load_n(&a->pending_tx_errors,__ATOMIC_ACQUIRE)
		){
			// where a kexec or firmware handoff can freeze it, holding nothing but the ring lock it gives up
			int r=sched_handoff_wait(&a->worker_wait,&a->ring_lock,&flags,0);
			if(r){
				spinlock_unlock_irqrestore(&a->ring_lock,flags);
				return r;
			}
		}
		if(a->worker_stopping){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		receive=a->rx_pending;
		link=a->link_pending;
		a->rx_pending=a->link_pending=false;
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		if(receive)e1000_rx_process(a);
		if(link)e1000_update_link(a);
		e1000_flush_stats(a);
	}
	return 0;
}

bool e1000_interrupt(unsigned irq,void*arg){
	e1000_adapter*a=arg;
	uint32_t cause;
	bool running;
	(void)irq;
	if(unlikely(!a))return false;
	__atomic_add_fetch(&a->irq_active,1,__ATOMIC_ACQUIRE);
	running=__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE);
	if(!running){
		__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	cause=e1000_read(a,E1000_ICR)&E1000_INT_MASK;
	if(!cause){
		__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	if(cause&E1000_ICR_TXDW){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		e1000_tx_reclaim_locked(a);
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	if(cause&(E1000_ICR_RXT0|E1000_ICR_RXDMT0|E1000_ICR_LSC)){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		if(cause&(E1000_ICR_RXT0|E1000_ICR_RXDMT0))a->rx_pending=true;
		if(cause&E1000_ICR_LSC)a->link_pending=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	if(cause&E1000_ICR_RXO){
		uintn_t flags;
		e1000_stat_error(a,true);
		flags=spinlock_lock_irqsave(&a->ring_lock);
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
	return true;
}
