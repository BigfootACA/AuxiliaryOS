/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"core.h"
#include<kernel/core/initdata.h>
#include<kernel/core/device-handoff.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>

static int read_reg(void*priv,uint32_t off,uint32_t*value){
	struct ath10k_core*ar=priv;
	if(!ar->powered)return ENETDOWN;
	if(!ar->base||(off&3)||off>ar->size-4)return ERANGE;
	*value=mmio_read32((uint8_t*)ar->base+off);
	return *value==UINT32_MAX?ENODEV:0;
}

static int write_reg(void*priv,uint32_t off,uint32_t value){
	struct ath10k_core*ar=priv;
	if(!ar->powered)return ENETDOWN;
	if(!ar->base||(off&3)||off>ar->size-4)return ERANGE;
	mmio_write32((uint8_t*)ar->base+off,value);
	return 0;
}

static void receive_ce(void*priv,unsigned pipe,const void*data,size_t len){
	struct ath10k_core*ar=priv;
	(void)pipe;
	ath10k_htc_receive(&ar->htc,data,len);
}

static void receive_service(void*priv,unsigned service,const void*data,size_t len){
	struct ath10k_core*ar=priv;
	if(service==0x100)ath10k_wmi_receive(&ar->wmi,data,len);
	else if(ar->htt.wmi&&(service==0x300||service==0x301||service==0x302))
		ath10k_htt_receive(&ar->htt,data,len);
}

static bool ath10k_irq(unsigned irq,void*priv){
	struct ath10k_core*ar=priv;
	(void)irq;
	if(__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))return true;
	if(ar->ce.started)ath10k_ce_interrupts(&ar->ce,false);
	queue_delayed_work(ar->queue,&ar->work,0);
	return true;
}

static int stop(struct ath10k_core*ar){
	int r;
	uint64_t cookie=0;
	if(ar->hw){
		mutex_lock_uninterruptible(&ar->hw->wiphy->lock);
		ar->hw->wiphy->closing=true;
		mutex_unlock(&ar->hw->wiphy->lock);
	}
	mutex_lock_uninterruptible(&ar->io);
	bool scan_active=ar->hw&&ar->scan_active;
	mutex_unlock(&ar->io);
	if(scan_active){
		for(unsigned i=0;i<ar->n_irq;i++)irq_disable(ar->irqs[i]);
		if(ar->ce.published){r=ath10k_ce_interrupts(&ar->ce,false);if(r)return r;}
		r=ath10k_snoc_shutdown(&ar->snoc);
		if(r)return r;
		mutex_lock_uninterruptible(&ar->io);
		if(ar->scan_active)cookie=ar->scan_cookie,ar->scan_active=false;
		ar->wmi.error=ENODEV;
		mutex_unlock(&ar->io);
		if(cookie)ieee80211_scan_completed(ar->hw,cookie,true);
	}
	if(ar->hw)ieee80211_flush_queues(ar->hw);
	r=ath10k_radio_unregister(ar);
	if(r)return r;
	for(unsigned i=0;i<ar->n_irq;i++)irq_disable(ar->irqs[i]);
	if(ar->ce.published&&(r=ath10k_ce_interrupts(&ar->ce,false)))return r;
	if((r=ath10k_snoc_shutdown(&ar->snoc)))return r;
	if(ar->htt.wmi&&(r=ath10k_htt_free(&ar->htt,true)))return r;
	if(ar->wmi.htc&&(r=ath10k_wmi_free(&ar->wmi,true)))return r;
	if((r=ath10k_ce_free(&ar->ce,true)))return r;
	ar->allocated=ar->transport=false;
	if((r=ath10k_snoc_deinit(&ar->snoc)))return r;
	return ath10k_power_off(ar);
}

#ifdef CONFIG_FULL_SELFTEST
int ath10k_test_stop(struct ath10k_core*ar){return stop(ar);}
#endif

int ath10k_pump(struct ath10k_core*ar,uint64_t now){
	int r;
	if((r=ath10k_ce_poll(&ar->ce)))return r;
	if((r=ath10k_htc_poll(&ar->htc,now)))return r;
	if(!ar->transport){ar->transport=true;dev_debug(ar->dev,"ath10k HTC services connected");}
	if((r=ath10k_wmi_poll(&ar->wmi,now)))return r;
	if(!ar->htt.wmi){if((r=ath10k_htt_alloc(&ar->htt,&ar->wmi,now)))return r;}
	r=ath10k_htt_poll(&ar->htt,now);
	if(!r)ath10k_radio_poll(ar,now);
	return r;
}

static const char*wlfw_stage(ath10k_snoc_state state){
	switch(state){
		case ATH10K_SNOC_OFF:return "initialization";
		case ATH10K_SNOC_SERVICE:return "QRTR service discovery";
		case ATH10K_SNOC_IND:return "indication registration";
		case ATH10K_SNOC_HOST_CAP:return "host capability";
		case ATH10K_SNOC_MSA_INFO:return "MSA info";
		case ATH10K_SNOC_MSA_PERM:return "MSA permissions";
		case ATH10K_SNOC_MSA_READY:return "MSA ready request";
		case ATH10K_SNOC_CAP:return "CAP";
		case ATH10K_SNOC_WAIT_MSA:return "MSA ready indication";
		case ATH10K_SNOC_BOARD:return "BDF";
		case ATH10K_SNOC_CAL:return "calibration report";
		case ATH10K_SNOC_WAIT_FW:return "FW_READY indication";
		case ATH10K_SNOC_FW_READY:return "firmware ready";
		case ATH10K_SNOC_WLAN_CFG:return "WLAN configuration";
		case ATH10K_SNOC_WLAN_MODE:return "mission mode";
	}
	return "unknown";
}

static void ath10k_work(work_struct*work){
	struct ath10k_core*ar=container_of(to_delayed_work(work),struct ath10k_core,work);
	uint64_t now=timer_read_milliseconds();
	int r;
	bool locked=false;
	if(__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE)||ar->failed)return;
	if(device_handoff_mutation_begin())goto again;
	if(!firmware_root_available()){device_handoff_mutation_end();goto again;}
	if(!ar->initialized){
		if((r=ath10k_snoc_init(&ar->snoc,ar->dev,QRTR_NODE_BCAST,0)))goto fail;
		ar->initialized=true;
	}
	r=ath10k_snoc_poll(&ar->snoc,now);
	if(r==EAGAIN){device_handoff_mutation_end();goto again;}
	if(r)goto fail;
	if(!ar->snoc.wlan_enabled){
		if((r=ath10k_power_on(ar))||(r=ath10k_snoc_enable(&ar->snoc)))goto fail;
		device_handoff_mutation_end();
		goto again;
	}
	if(!ar->allocated){
		if((r=ath10k_ce_alloc(&ar->ce)))goto fail;
		ar->allocated=true;
		ath10k_htc_init(&ar->htc,&ar->ce,now);
		ar->htc.priv=ar,ar->htc.receive=receive_service;
		ath10k_wmi_init(&ar->wmi,&ar->htc,now);
		ar->wmi.priv=ar,ar->wmi.event=ath10k_radio_event;
		if((r=ath10k_ce_start(&ar->ce)))goto fail;
		for(unsigned i=0;i<ar->n_irq;i++)irq_enable(ar->irqs[i]);
		dev_debug(ar->dev,"ath10k CE rings active; waiting for HTC READY");
	}
	mutex_lock_uninterruptible(&ar->io),locked=true;
	r=ath10k_pump(ar,now);
	if(r&&r!=EAGAIN)goto fail;
	if((r=ath10k_ce_interrupts(&ar->ce,true)))goto fail;
	mutex_unlock(&ar->io),locked=false;
	if(ar->htt.state==ATH10K_HTT_RUNNING&&!ar->hw){if((r=ath10k_radio_register(ar)))goto fail;}
	device_handoff_mutation_end();
again:
	if(!__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))queue_delayed_work(ar->queue,&ar->work,5);
	return;
fail:
	if(locked)mutex_unlock(&ar->io);
	ar->failed=true;
	dev_error(ar->dev,"ath10k startup failed: %s (WLFW: %s, HTC %u WMI %u)",
		strerror(r),wlfw_stage(ar->snoc.state),ar->htc.state,ar->wmi.state);
	if((r=stop(ar)))dev_error(ar->dev,"ath10k cleanup retained: %s",strerror(r));
	device_handoff_mutation_end();
}

static int ath10k_probe(device*dev){
	if(dev->data)return EBUSY;
	struct ath10k_core*ar=zalloc(sizeof(*ar));
	uint64_t base,size;
	int r;
	if(!ar)return ENOMEM;
	ar->dev=dev,ar->snoc.dev=dev,ar->stopping=true;
	mutex_init(&ar->io,"ath10k-io");
	ar->ce=(struct ath10k_ce){.dev=dev,.priv=ar,.read=read_reg,.write=write_reg,.receive=receive_ce};
	if((r=of_address_to_resource(&dev->of,0,&base,&size)))goto fail;
	if(size<0x24c00c||size>SIZE_MAX||(base&4095)||(size&4095)||base>UINT64_MAX-size){r=EINVAL;goto fail;}
	ar->size=size;
	if((r=dma_set_mask_and_coherent(dev,(UINT64_C(1)<<35)-1))||(r=ath10k_power_get(ar)))goto fail;
	ar->base=vmap_phys(base,size,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RW});
	if(!ar->base){r=ENOMEM;goto fail;}
	ar->queue=alloc_ordered_workqueue("ath10k",0);
	if(!ar->queue){r=errno?:ENOMEM;goto fail;}
	INIT_DELAYED_WORK(&ar->work,ath10k_work);
	for(unsigned i=0;i<ARRAY_SIZE(ar->irqs);i++){
		irq_type type;
		if((r=of_irq_get(&dev->of,i,&ar->irqs[i],&type)))goto fail;
		if(type==IRQ_TYPE_NONE)type=IRQ_TYPE_LEVEL_HIGH;
		if((r=irq_set_type(ar->irqs[i],type))||(r=irq_register(ar->irqs[i],ath10k_irq,ar,"ath10k CE")))goto fail;
		ar->n_irq++;
	}
	dev->data=ar;
	__atomic_store_n(&ar->stopping,false,__ATOMIC_RELEASE);
	queue_delayed_work(ar->queue,&ar->work,20);
	dev_debug(dev,"ath10k SNOC waiting for modem WLFW service");
	return 0;
fail:
	while(ar->n_irq){
		int cleanup=irq_unregister_handler(ar->irqs[ar->n_irq-1],ath10k_irq,ar);
		if(cleanup){dev->data=ar;return cleanup;}
		ar->n_irq--;
	}
	int cleanup=ath10k_power_put(ar);
	if(cleanup){dev->data=ar;return cleanup;}
	if(ar->queue)destroy_workqueue(ar->queue);
	if(ar->base)vfree(ar->base);
	free(ar);
	return r;
}

static int ath10k_remove(device*dev){
	struct ath10k_core*ar=dev?dev->data:NULL;
	int r;
	if(!ar)return 0;
	__atomic_store_n(&ar->stopping,true,__ATOMIC_RELEASE);
	if(ar->queue)cancel_delayed_work_sync(&ar->work);
	if((r=stop(ar)))return r;
	while(ar->n_irq){
		if((r=irq_unregister_handler(ar->irqs[ar->n_irq-1],ath10k_irq,ar)))return r;
		ar->n_irq--;
	}
	if((r=ath10k_power_put(ar)))return r;
	if(ar->queue)destroy_workqueue(ar->queue);
	vfree(ar->base);
	free(ar),dev->data=NULL;
	return 0;
}

static const of_match ath10k_matches[]={
	{"qcom,wcn3990-wifi",NULL},{"qcom,ath10k-snoc",NULL},{"qcom,icnss",NULL},{NULL,NULL},
};
static driver ath10k_snoc_driver={
	.id="ath10k-snoc",.name="ath10k SNOC",.type=DRIVER_NET,.of=(void*)ath10k_matches,
	.probe=ath10k_probe,.remove=ath10k_remove,.features={.irq=1},
};
REGISTER_DRIVER(ath10k_snoc_driver);
