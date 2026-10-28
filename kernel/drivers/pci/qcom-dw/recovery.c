/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe link-down recovery, kept off the probe path. */

#include "qcom-dw-pcie.h"

/*
	Configuration space belongs to the controller until the link is
	declared down. A rejected read returns all ones without touching the
	downstream window, as a vanished endpoint would.
*/
int qcom_pcie_link_down_begin(qcom_pcie*pcie){
	int r;
	if(!pcie||!pcie->dev)return EINVAL;
	__atomic_store_n(&pcie->link_down,true,__ATOMIC_RELEASE);
	if((r=qcom_pcie_set_ltssm(pcie,false))!=0)return r;
	pcie->ltssm_enabled=false;
	if(pcie->host_registered){
		if((r=pci_unregister_host_bridge(&pcie->host))!=0)return r;
		pcie->host_registered=false;
	}
	return 0;
}

int qcom_pcie_link_down_reset(qcom_pcie*pcie){
	int r;
	reset_control*link_down=pcie->recovery.link_down;
	if(link_down&&(r=reset_control_assert(link_down))!=0)
		return qcom_pcie_resource_error(pcie,"reset assert","link_down",r);
	if((r=qcom_pcie_prepare_link(pcie))!=0)return r;
	if((r=qcom_pcie_start_link(pcie))!=0)return r;
	if(link_down&&(r=reset_control_deassert(link_down))!=0)
		return qcom_pcie_resource_error(pcie,"reset deassert","link_down",r);
	if(!pcie->host_registered){
		pcie->host.scan_after_reset=true;
		if((r=pci_register_host_bridge(&pcie->host))!=0)return r;
		pcie->host_registered=true;
	}
	return 0;
}

int qcom_pcie_link_down_finish(qcom_pcie*pcie,int error){
	__atomic_store_n(&pcie->link_down,false,__ATOMIC_RELEASE);
	if(error)qcom_pcie_resource_error(pcie,"link recovery","controller",error);
	else dev_info(pcie->dev,"PCIe link recovered after a link-down event");
	return error;
}

static void qcom_pcie_recovery_work(work_struct*work){
	struct qcom_pcie_recovery*recovery=container_of(work,struct qcom_pcie_recovery,work.work);
	qcom_pcie*pcie=container_of(recovery,qcom_pcie,recovery);
	uintn_t flags=spinlock_lock_irqsave(&recovery->lock);
	if(recovery->stopping||!recovery->pending){
		spinlock_unlock_irqrestore(&recovery->lock,flags);
		return;
	}
	recovery->pending=false;
	spinlock_unlock_irqrestore(&recovery->lock,flags);
	qcom_pcie_link_down_finish(pcie,qcom_pcie_link_down_begin(pcie)?:
		qcom_pcie_link_down_reset(pcie));
	if(recovery->irq)irq_enable(recovery->irq);
}

bool qcom_pcie_recovery_event(qcom_pcie*pcie){
	struct qcom_pcie_recovery*recovery;
	uintn_t flags;
	if(!pcie)return false;
	recovery=&pcie->recovery;
	if(!__atomic_load_n(&recovery->enabled,__ATOMIC_ACQUIRE))return false;
	flags=spinlock_lock_irqsave(&recovery->lock);
	if(recovery->stopping){
		spinlock_unlock_irqrestore(&recovery->lock,flags);
		return false;
	}
	recovery->events++;
	/* Coalesce a burst: one worker run covers every event seen so far. */
	if(recovery->pending){
		spinlock_unlock_irqrestore(&recovery->lock,flags);
		return false;
	}
	recovery->pending=true;
	spinlock_unlock_irqrestore(&recovery->lock,flags);
	return true;
}

static bool qcom_pcie_recovery_irq(unsigned irq,void*arg){
	qcom_pcie*pcie=arg;
	if(!pcie)return false;
	/* Mask here; the worker unmasks once the link is usable again. */
	irq_disable(irq);
	if(qcom_pcie_recovery_event(pcie))
		queue_work(pcie->recovery.queue,&pcie->recovery.work.work);
	else if(!work_pending(&pcie->recovery.work.work))irq_enable(irq);
	return true;
}

bool qcom_pcie_recovery_active(const qcom_pcie*pcie){
	return pcie&&__atomic_load_n(&pcie->recovery.enabled,__ATOMIC_ACQUIRE);
}

int qcom_pcie_recovery_init(qcom_pcie*pcie){
	struct qcom_pcie_recovery*recovery;
	unsigned irq=0;
	irq_type type=0;
	int r=ENOENT;
	if(!pcie||!pcie->dev||!pcie->cfg)return EINVAL;
	recovery=&pcie->recovery;
	if(recovery->enabled)return EBUSY;
	/*
		Only the 1.21 register set has the link-down handling, and only a
		node that names the signal may take devices away from the bus.
	*/
	if(pcie->cfg->ip!=QCOM_PCIE_1_21_0)return 0;
	recovery->link_down=reset_control_get_optional(pcie->dev,"link_down");
	if(!recovery->link_down&&errno&&errno!=ENOENT&&errno!=ENODEV)return errno;
	if(qcom_pcie_irq_by_name(pcie,"link_down",&irq,&type)==0){
		r=irq_register(irq,qcom_pcie_recovery_irq,pcie,"qcom-pcie-link-down");
		if(r)goto fail_reset;
		recovery->irq=irq;
	}else r=0;
	if(!recovery->link_down&&!recovery->irq)return 0;
	recovery->queue=alloc_ordered_workqueue("qcom-pcie-recovery",0);
	if(!recovery->queue){r=errno?:ENOMEM;goto fail_irq;}
	spinlock_init(&recovery->lock);
	INIT_DELAYED_WORK(&recovery->work,qcom_pcie_recovery_work);
	recovery->stopping=false;
	recovery->pending=false;
	__atomic_store_n(&recovery->enabled,true,__ATOMIC_RELEASE);
	if(recovery->irq)irq_enable(recovery->irq);
	return 0;
fail_irq:
	if(recovery->irq){
		irq_unregister(recovery->irq);
		recovery->irq=0;
	}
fail_reset:
	if(recovery->link_down){
		reset_control_put(recovery->link_down);
		recovery->link_down=NULL;
	}
	return r;
}

void qcom_pcie_recovery_stop(qcom_pcie*pcie){
	struct qcom_pcie_recovery*recovery;
	uintn_t flags;
	if(!pcie)return;
	recovery=&pcie->recovery;
	if(!__atomic_load_n(&recovery->enabled,__ATOMIC_ACQUIRE))return;
	flags=spinlock_lock_irqsave(&recovery->lock);
	recovery->stopping=true;
	spinlock_unlock_irqrestore(&recovery->lock,flags);
	/* A worker already resetting the link keeps running until it is done. */
	cancel_delayed_work_sync(&recovery->work);
	if(recovery->queue){
		destroy_workqueue(recovery->queue);
		recovery->queue=NULL;
	}
	if(recovery->irq){
		irq_unregister(recovery->irq);
		recovery->irq=0;
	}
	if(recovery->link_down){
		reset_control_put(recovery->link_down);
		recovery->link_down=NULL;
	}
	__atomic_store_n(&pcie->link_down,false,__ATOMIC_RELEASE);
	__atomic_store_n(&recovery->enabled,false,__ATOMIC_RELEASE);
}
