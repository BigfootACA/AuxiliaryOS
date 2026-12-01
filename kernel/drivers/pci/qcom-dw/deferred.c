/* SPDX-License-Identifier: GPL-2.0 */
#include "qcom-dw-pcie.h"
#include<kernel/core/boot.h>

void qcom_pcie_link_diagnostics(qcom_pcie*pcie){
	uint32_t elbi=0,parf=0,phy=0;
	unsigned cap=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP),state;
	uint16_t link=cap?mmio_read16(pcie->dbi+cap+PCI_EXP_LNKSTA):0;
	uint32_t limits=cap?qcom_pcie_dbi_read32(pcie,cap+PCI_EXP_LNKCAP):0;
	const char*name="unknown";
	int perst=pcie->perst_count?gpiod_get_value(pcie->perst[0]):-1;
	if(perst==0||perst==1)perst^=pcie->perst_legacy_active_low[0];
	else perst=-1;
	bool has_elbi=pcie->elbi&&pcie->elbi_size>=ELBI_SYS_STTS+4;
	if(has_elbi)elbi=mmio_read32(pcie->elbi+ELBI_SYS_STTS);
	if(pcie->parf&&pcie->parf_size>=PARF_LTSSM+4)parf=mmio_read32(pcie->parf+PARF_LTSSM);
	state=has_elbi?(elbi>>12)&0x3f:parf&0x3f;
	switch(state){
		case 0:name="Detect.Quiet";break;
		case 1:name="Detect.Active";break;
		case 2:name="Polling.Active";break;
		case 3:name="Polling.Compliance";break;
		case 4:name="Polling.Configuration";break;
		case 0xd:name="Recovery.RcvrLock";break;
		case 0x11:name="L0";break;
	}
	dev_debug(pcie->dev,"PCIe training: ELBI 0x%08x LTSSM 0x%02x %s PARF 0x%08x link 0x%04x cap 0x%08x PERST asserted %d, limit Gen%u x%u",
		elbi,state,name,parf,link,limits,perst,pcie->max_link_speed,pcie->num_lanes);
	if(pcie->phy&&pcie->phy_status_offset<=pcie->phy_size&&pcie->phy_size-pcie->phy_status_offset>=4){
		phy=mmio_read32(pcie->phy+pcie->phy_status_offset);
		dev_debug(pcie->dev,"PCIe PHY status 0x%08x, status bit %u = %u",phy,pcie->phy_status_bit,
			!!(phy&BIT(pcie->phy_status_bit)));
	}
}

void qcom_pcie_delay(qcom_pcie*pcie,unsigned ms){
	if(__atomic_load_n(&pcie->deferred.enabled,__ATOMIC_ACQUIRE))task_msleep(ms);
	else msleep(ms);
}

static bool stopped(qcom_pcie*pcie){
	struct qcom_pcie_deferred*deferred=&pcie->deferred;
	uintn_t flags;
	bool stopped;
	flags=spinlock_lock_irqsave(&deferred->lock);
	stopped=deferred->stopping;
	spinlock_unlock_irqrestore(&deferred->lock,flags);
	if(stopped)return true;
	flags=spinlock_lock_irqsave(&pcie->dev->lock);
	stopped=pcie->dev->remove_pending||pcie->dev->unregistering;
	spinlock_unlock_irqrestore(&pcie->dev->lock,flags);
	return stopped;
}

static bool queue_retry(qcom_pcie*pcie,unsigned delay){
	struct qcom_pcie_deferred*deferred=&pcie->deferred;
	uintn_t flags;
	bool queued=false;
	if(stopped(pcie))return false;
	flags=spinlock_lock_irqsave(&deferred->lock);
	if(deferred->enabled&&!deferred->stopping)
		queued=queue_delayed_work(deferred->queue,&deferred->work,delay);
	spinlock_unlock_irqrestore(&deferred->lock,flags);
	return queued;
}

static void link_work(work_struct*work){
	qcom_pcie*pcie=container_of(to_delayed_work(work),qcom_pcie,deferred.work);
	struct qcom_pcie_deferred*deferred=&pcie->deferred;
	const struct qcom_pcie_link_ops*ops=deferred->ops;
	unsigned delay=5;
	bool again=false;
	int r=0;
	if(stopped(pcie)||deferred->completed||deferred->error)return;
	if(__atomic_load_n(&pcie->dev->status,__ATOMIC_ACQUIRE)==DEVICE_PROBING){
		queue_retry(pcie,5);
		return;
	}
	if(__atomic_load_n(&pcie->dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return;
	if(deferred->wait_boot&&!kernel_boot_completed()){
		queue_retry(pcie,100);
		return;
	}
	if(device_handoff_mutation_begin()){
		queue_retry(pcie,100);
		return;
	}
	__atomic_store_n(&deferred->running,task_current(),__ATOMIC_RELEASE);
	if(stopped(pcie))goto done;
	if(deferred->refresh){
		if((r=ops->reacquire(pcie)))goto failed;
		deferred->refresh=false;
		deferred->timed_out=false;
	}
	if(!deferred->prepared){
		r=ops->prepare(pcie);
		if(r)goto failed;
		deferred->prepared=true;
		deferred->started=timer_read_milliseconds();
	}
	if(stopped(pcie))goto done;
	if(!ops->ready(pcie)){
		if(timer_read_milliseconds()-deferred->started>=deferred->timeout_ms){
			if(!deferred->timed_out){
				ops->diagnose(pcie);
				/* An idle root still owns a valid host bridge.  Register it
				 * once instead of retrying a link that has no endpoint. */
				if(!pcie->cfg->downstream_binding){
					r=ops->publish(pcie);
					if(r)goto failed;
					dev_warn(pcie->dev,"PCIe link did not come up; registering an empty host");
					__atomic_store_n(&deferred->completed,true,__ATOMIC_RELEASE);
					goto done;
				}
				dev_debug(pcie->dev,"PCIe training pending; enumeration will follow link-up");
				deferred->timed_out=true;
			}
			delay=100;
		}
		again=true;
		goto done;
	}
	r=ops->publish(pcie);
	if(r)goto failed;
	__atomic_store_n(&deferred->completed,true,__ATOMIC_RELEASE);
	goto done;
failed:
	qcom_pcie_resource_error(pcie,"deferred enumeration","controller",r);
	{
		int error=r;
		r=ops->release(pcie);
		if(!r&&error==EPROBE_DEFER&&ops->reacquire){
			deferred->prepared=false;
			deferred->refresh=true;
			again=true;
			delay=100;
			if(!deferred->defer_reported){
				dev_debug(pcie->dev,"PCIe enumeration waiting for a supplier");
				deferred->defer_reported=true;
			}
		}else deferred->error=r?:error;
	}
	if(r){
		spinlock_lock(&pcie->dev->lock);
		pcie->dev->remove_pending=true;
		pcie->dev->remove_detach_only=false;
		spinlock_unlock(&pcie->dev->lock);
		qcom_pcie_resource_error(pcie,"deferred cleanup","controller",r);
	}
done:
	__atomic_store_n(&deferred->running,NULL,__ATOMIC_RELEASE);
	device_handoff_mutation_end();
	if(again&&!stopped(pcie)){
		if(deferred->retry_test)deferred->retry_test(pcie);
		queue_retry(pcie,delay);
	}
}

int qcom_pcie_defer_link(qcom_pcie*pcie,const struct qcom_pcie_link_ops*ops){
	struct qcom_pcie_deferred*deferred;
	workqueue*queue;
	uintn_t flags;
	if(!pcie||!pcie->dev||!pcie->cfg||!ops||!ops->prepare||!ops->ready||!ops->publish||
		!ops->release||!ops->diagnose)return EINVAL;
	deferred=&pcie->deferred;
	if(__atomic_load_n(&deferred->enabled,__ATOMIC_ACQUIRE))return EBUSY;
	queue=alloc_ordered_workqueue("qcom-pcie-link",0);
	if(!queue)return errno?:ENOMEM;
	spinlock_init(&deferred->lock);
	deferred->ops=ops;
	deferred->timeout_ms=pcie->cfg->downstream_binding?100:1000;
	INIT_DELAYED_WORK(&deferred->work,link_work);
	flags=spinlock_lock_irqsave(&deferred->lock);
	if(deferred->enabled){
		spinlock_unlock_irqrestore(&deferred->lock,flags);
		destroy_workqueue(queue);
		return EBUSY;
	}
	deferred->queue=queue;
	deferred->stopping=false;
	__atomic_store_n(&deferred->enabled,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&deferred->lock,flags);
	if(queue_retry(pcie,1))return 0;
	flags=spinlock_lock_irqsave(&deferred->lock);
	deferred->queue=NULL;
	__atomic_store_n(&deferred->enabled,false,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&deferred->lock,flags);
	destroy_workqueue(queue);
	return EIO;
}

int qcom_pcie_cancel_link(qcom_pcie*pcie){
	struct qcom_pcie_deferred*deferred=&pcie->deferred;
	workqueue*queue;
	uintn_t flags;
	if(!pcie||!pcie->dev)return EINVAL;
	if(!__atomic_load_n(&deferred->enabled,__ATOMIC_ACQUIRE))return 0;
	if(__atomic_load_n(&deferred->running,__ATOMIC_ACQUIRE)==task_current())return EBUSY;
	flags=spinlock_lock_irqsave(&deferred->lock);
	if(!deferred->enabled){
		spinlock_unlock_irqrestore(&deferred->lock,flags);
		return 0;
	}
	deferred->stopping=true;
	queue=deferred->queue;
	spinlock_unlock_irqrestore(&deferred->lock,flags);
	cancel_delayed_work_sync(&deferred->work);
	flush_delayed_work(&deferred->work);
	destroy_workqueue(queue);
	flags=spinlock_lock_irqsave(&deferred->lock);
	deferred->queue=NULL;
	__atomic_store_n(&deferred->enabled,false,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&deferred->lock,flags);
	return 0;
}
