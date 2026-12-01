/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/device-handoff.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/net/qrtr-mhi.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include"qmi.h"

typedef struct ath11k_pci{
	pci_dev*pdev;
	const ath11k_hw_params*hw;
	mhi_controller mhi;
	mhi_controller_config config;
	mhi_event_config events[2];
	struct ath11k_qmi qmi;
	qrtr_mhi*qrtr;
	delayed_work work;
	workqueue*queue;
	spinlock window_lock;
	void*bar;
	int irq;
	uint64_t deadline,retry;
	bool irq_registered,stopping,started,qrtr_started,failed;
}ath11k_pci;

static int reg_access(ath11k_pci*ar,uint32_t off,uint32_t*value,bool write){
	uintn_t flags;
	uint32_t address=off<0x80000?off:0x80000+(off&0x7ffff);
	if(!ar->bar||!value||(off&3)||off>=0x2000000)return EINVAL;
	if(pci_resource_len(ar->pdev,0)<4||address>pci_resource_len(ar->pdev,0)-4)return ERANGE;
	flags=spinlock_lock_irqsave(&ar->window_lock);
	if(off>=0x80000){
		mmio_write32((uint8_t*)ar->bar+0x310c,BIT(30)|(off>>19));
		mmio_read32((uint8_t*)ar->bar+0x310c);
	}
	if(write)mmio_write32((uint8_t*)ar->bar+address,*value);
	else *value=mmio_read32((uint8_t*)ar->bar+address);
	spinlock_unlock_irqrestore(&ar->window_lock,flags);
	return !write&&*value==UINT32_MAX?ENODEV:0;
}

static int ath11k_read(mhi_controller*c,uint32_t off,uint32_t*value){
	ath11k_pci*ar=c->priv;
	if(off>c->reg_len-4)return ERANGE;
	return reg_access(ar,off,value,false);
}

static int ath11k_write(mhi_controller*c,uint32_t off,uint32_t value){
	ath11k_pci*ar=c->priv;
	if(off>c->reg_len-4)return ERANGE;
	return reg_access(ar,off,&value,true);
}

static int ath11k_reset(mhi_controller*c){
	ath11k_pci*ar=c->priv;
	uint32_t value=2;
	uint64_t end=timer_read_milliseconds()+1000;
	int r=ath11k_write(c,0x38,value);
	if(r)return r;
	do{
		task_msleep(10);
		if((r=ath11k_read(c,0x38,&value)))return r;
		if(!(value&2))return pci_clear_master_checked(ar->pdev);
	}while(timer_read_milliseconds()<end);
	return ETIMEDOUT;
}

static int power_up(ath11k_pci*ar){
	uint32_t value;
	int r;
	if((r=reg_access(ar,0x1e081b0,&(uint32_t){0x111},true))||
		(r=reg_access(ar,0x1e402bc,&value,false)))return r;
	value|=0x10;
	if((r=reg_access(ar,0x1e402bc,&value,true))||
		(r=reg_access(ar,0x1e08228,&(uint32_t){UINT32_MAX},true))||
		(r=reg_access(ar,0x1f8031c,&value,false)))return r;
	value&=~4U;
	if((r=reg_access(ar,0x1f8031c,&value,true)))return r;
	static const unsigned vectors[]={0x360,0x368,0x394,0x39c};
	for(unsigned i=0;i<ARRAY_SIZE(vectors);i++)
		if((r=reg_access(ar,vectors[i],&(uint32_t){0},true)))return r;
	if((r=reg_access(ar,0x1f80504,&(uint32_t){0},true)))return r;
	task_msleep(10);
	if((r=reg_access(ar,0x1f8060c,&value,false))||
		(r=reg_access(ar,0x3008,&value,false)))return r;
	value|=1;
	if((r=reg_access(ar,0x3008,&value,true))||
		(r=reg_access(ar,0x3008,&value,false)))return r;
	task_msleep(10);
	value&=~1U;
	if((r=reg_access(ar,0x3008,&value,true))||
		(r=reg_access(ar,0x3008,&value,false)))return r;
	task_msleep(10);
	if((r=ath11k_reset(&ar->mhi)))return r;
	if((r=pci_set_master_checked(ar->pdev)))return r;
	if((r=mhi_prepare_for_power_up(&ar->mhi)))return r;
	return mhi_async_power_up(&ar->mhi);
}

static int stop_transport(ath11k_pci*ar){
	int r;
	if((r=mhi_power_down(&ar->mhi)))return r;
	if((r=pci_clear_master_checked(ar->pdev)))return r;
	if(ar->qrtr){
		if((r=qrtr_mhi_remove(ar->qrtr)))return r;
		ar->qrtr=NULL,ar->qrtr_started=false;
	}
	return ath11k_qmi_deinit(&ar->qmi,true);
}

static bool ath11k_irq(unsigned irq,void*data){
	ath11k_pci*ar=data;
	(void)irq;
	if(!__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))queue_delayed_work(ar->queue,&ar->work,0);
	return true;
}

static void ath11k_work(work_struct*work){
	ath11k_pci*ar=container_of(to_delayed_work(work),ath11k_pci,work);
	uint64_t now=timer_read_milliseconds();
	int r;
	if(__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE)||ar->failed)return;
	if(device_handoff_mutation_begin())goto again;
	if(!firmware_root_available()){device_handoff_mutation_end();goto again;}
	if(!ar->started){
		const firmware*fw=NULL;
		if(now<ar->retry){device_handoff_mutation_end();goto again;}
		r=request_firmware_in(&fw,ar->hw->firmware_directory,"amss.bin",ar->mhi.cntrl_dev);
		if(firmware_missing(r)){ar->retry=now+1000;device_handoff_mutation_end();goto again;}
		if(r)goto fail;
		release_firmware(fw);
		if((r=power_up(ar)))goto fail;
		ar->started=true,ar->deadline=now+90000;
		dev_debug(ar->mhi.cntrl_dev,"ath11k MHI firmware download started");
	}
	if((r=mhi_process_events(&ar->mhi)))goto fail;
	if(!mhi_is_ready(&ar->mhi)){
		if(now>=ar->deadline){r=ETIMEDOUT;goto fail;}
		device_handoff_mutation_end();
		goto again;
	}
	if(!ar->qrtr&&((r=qrtr_mhi_probe(&ar->qrtr,&ar->mhi,20,21))))goto fail;
	if(!ar->qrtr_started){
		r=qrtr_mhi_start(ar->qrtr);
		if(r==EAGAIN){
			if(now>=ar->deadline){r=ETIMEDOUT;goto fail;}
			device_handoff_mutation_end();
			goto again;
		}
		if(r)goto fail;
		ar->qrtr_started=true;
		if((r=ath11k_qmi_init(&ar->qmi,ar->mhi.cntrl_dev,ar->hw,QRTR_NODE_BCAST)))goto fail;
		ar->qmi.vendor=ar->pdev->vendor,ar->qmi.device=ar->pdev->device;
		ar->qmi.subvendor=ar->pdev->subsystem_vendor,ar->qmi.subdevice=ar->pdev->subsystem_device;
		dev_info(ar->mhi.cntrl_dev,"ath11k QRTR over MHI ready; waiting for WLFW");
	}
	r=ath11k_qmi_poll(&ar->qmi,now);
	if(r&&r!=EAGAIN)goto fail;
	device_handoff_mutation_end();
again:
	if(!__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))queue_delayed_work(ar->queue,&ar->work,20);
	return;
fail:
	ar->failed=true;
	irq_disable(ar->irq);
	dev_error(ar->mhi.cntrl_dev,"ath11k startup failed: %s (WLFW state %u)",strerror(r),ar->qmi.state);
	if((r=stop_transport(ar)))dev_error(ar->mhi.cntrl_dev,"ath11k reset/cleanup pending: %s",strerror(r));
	device_handoff_mutation_end();
}

static const struct pci_device_id ath11k_ids[]={
	{.vendor=0x17cb,.device=0x1101,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x17cb,.device=0x1103,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int ath11k_probe(pci_dev*pdev,const struct pci_device_id*id){
	ath11k_pci*ar;
	int count,r;
	(void)id;
	if(!pdev||!(ar=zalloc(sizeof(*ar))))return ENOMEM;
	ar->pdev=pdev;
	ar->hw=ath11k_hw_lookup(pdev->vendor,pdev->device);
	if(!ar->hw){r=ENODEV;goto fail_free;}
	if((r=pci_enable_device(pdev)))goto fail_free;
	ar->stopping=true;
	spinlock_init(&ar->window_lock);
	if((r=dma_set_mask_and_coherent(pci_dma_device(pdev),(1ULL<<35)-1)))goto fail_disable;
	if(pci_resource_len(pdev,0)<0x100000||(ar->bar=pci_iomap(pdev,0))==NULL){r=ENODEV;goto fail_disable;}
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI);
	if(pdev->irq_mode!=PCI_IRQ_MSI||pdev->msi_vectors!=1||pdev->msi_pending||count!=1){
		r=count<0?-count:count?:ENOSPC;
		goto fail_vectors;
	}
	ar->irq=pci_irq_vector(pdev,0);
	if(ar->irq<0){r=-ar->irq;goto fail_vectors;}
	ar->config=*ar->hw->mhi_config;
	memcpy(ar->events,ar->config.event_cfg,sizeof(ar->events));
	ar->events[0].irq=ar->events[1].irq=0;
	ar->config.event_cfg=ar->events;
	ar->mhi=(mhi_controller){
		.cntrl_dev=pci_dma_device(pdev),.reg_len=0x80000,
		.iova_start=0,.iova_stop=(1ULL<<35)-1,.fw_image="amss.bin",
		.firmware_directory=ar->hw->firmware_directory,.timeout_ms=90000,
		.sbl_size=512*1024,.seg_len=512*1024,.read_reg=ath11k_read,
		.write_reg=ath11k_write,.reset=ath11k_reset,.priv=ar,
	};
	if((r=mhi_register_controller(&ar->mhi,&ar->config)))goto fail_vectors;
	ar->queue=alloc_ordered_workqueue("ath11k",0);
	if(!ar->queue){r=errno?:ENOMEM;goto fail_mhi;}
	INIT_DELAYED_WORK(&ar->work,ath11k_work);
	if((r=irq_register(ar->irq,ath11k_irq,ar,"ath11k")))goto fail_queue;
	ar->irq_registered=true;
	pci_set_drvdata(pdev,ar);
	__atomic_store_n(&ar->stopping,false,__ATOMIC_RELEASE);
	irq_enable(ar->irq);
	queue_delayed_work(ar->queue,&ar->work,20);
	log_info("%s: %s MHI controller registered on vector %d",pdev->name,ar->hw->name,ar->irq);
	return 0;
fail_queue:
	destroy_workqueue(ar->queue);
fail_mhi:
	mhi_unregister_controller(&ar->mhi);
fail_vectors:
	pci_free_irq_vectors(pdev);
fail_disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail_free:
	free(ar);
	return r;
}

static int ath11k_quiesce(pci_dev*pdev){
	ath11k_pci*ar=pci_get_drvdata(pdev);
	if(!ar)return 0;
	__atomic_store_n(&ar->stopping,true,__ATOMIC_RELEASE);
	if(ar->irq_registered)irq_disable(ar->irq);
	cancel_delayed_work_sync(&ar->work);
	return stop_transport(ar);
}

static void ath11k_remove(pci_dev*pdev){
	ath11k_pci*ar=pci_get_drvdata(pdev);
	if(!ar)return;
	if(ath11k_quiesce(pdev))return;
	if(ar->irq_registered){
		if(irq_unregister_handler(ar->irq,ath11k_irq,ar))return;
		ar->irq_registered=false;
	}
	destroy_workqueue(ar->queue);
	if(mhi_unregister_controller(&ar->mhi))return;
	pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	free(ar);
}

static pci_driver ath11k_driver={
	.name="ath11k-pci",.id_table=ath11k_ids,.probe=ath11k_probe,
	.quiesce=ath11k_quiesce,.remove=ath11k_remove,
};

static void ath11k_register(void){
	int r=pci_register_driver(&ath11k_driver);
	if(r&&r!=EEXIST)log_warn("ath11k PCI registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(ath11k_register);
