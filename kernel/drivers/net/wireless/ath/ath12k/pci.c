/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-pci"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/boot.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/reboot.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include"pci.h"
#include"transport.h"
#include"radio.h"
#include<kernel/soc/iommu.h>

#define WINDOW_START 0x80000U
#define WINDOW_MASK (WINDOW_START-1)

static bool ath12k_start=true;
static bool ath12k_radio=true;
REGISTER_CMDLINE(ath12k_start){
	.key="ath12k_start=",.type=cmd_cb_bool,
	.target.boolean=&ath12k_start,.val_len=sizeof(ath12k_start),
};
REGISTER_CMDLINE(ath12k_radio){
	.key="ath12k_radio=",.type=cmd_cb_bool,
	.target.boolean=&ath12k_radio,.val_len=sizeof(ath12k_radio),
};

int ath12k_pci_record_error(struct ath12k_pci*ar,uint32_t off,uint32_t value,int error){
	if(error&&!ar->mmio_error){ar->mmio_error=error,ar->error_offset=off,ar->error_value=value;}
	return error;
}

static int reg_access(struct ath12k_pci*ar,uint32_t off,uint32_t*value,bool write){
	uintn_t flags;
	uint32_t address=off;
	if(!ar||!ar->bar||!ar->hw||!value||(off&3)||off>=0x2000000)return EINVAL;
	if(off>=WINDOW_START)address=WINDOW_START+(off&WINDOW_MASK);
	if(ar->bar_size<4||address>ar->bar_size-4||ar->hw->window_reg>ar->bar_size-4)return ERANGE;
	flags=spinlock_lock_irqsave(&ar->window_lock);
	if(off>=WINDOW_START){
		uint32_t select=BIT(30)|(off>>19),check;
		mmio_write32(ar->bar+ar->hw->window_reg,select);
		check=mmio_read32(ar->bar+ar->hw->window_reg);
		if(check!=select){
			spinlock_unlock_irqrestore(&ar->window_lock,flags);
			return ath12k_pci_record_error(ar,ar->hw->window_reg,check,check==UINT32_MAX?ENODEV:EIO);
		}
	}
	if(write)mmio_write32(ar->bar+address,*value);
	else *value=mmio_read32(ar->bar+address);
	spinlock_unlock_irqrestore(&ar->window_lock,flags);
	return !write&&*value==UINT32_MAX?ath12k_pci_record_error(ar,off,*value,ENODEV):0;
}

int ath12k_pci_read32(struct ath12k_pci*ar,uint32_t off,uint32_t*value){
	return reg_access(ar,off,value,false);
}

int ath12k_pci_write32(struct ath12k_pci*ar,uint32_t off,uint32_t value){
	return reg_access(ar,off,&value,true);
}

int ath12k_pci_msi_user(unsigned vectors,const char*name,unsigned*base,unsigned*count){
	static const struct{const char*name;unsigned base,count;}users[]={
		{"MHI",0,3},{"CE",3,5},{"DP",8,8},
	};
	if(!name||!base||!count||(vectors!=1&&vectors!=16))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(users);i++)if(!strcmp(name,users[i].name)){
		*base=vectors==1?0:users[i].base,*count=vectors==1?1:users[i].count;
		return 0;
	}
	return ENOENT;
}

static int mhi_read(mhi_controller*c,uint32_t off,uint32_t*value){
	return ath12k_pci_read32(c->priv,off,value);
}

static int mhi_write(mhi_controller*c,uint32_t off,uint32_t value){
	return ath12k_pci_write32(c->priv,off,value);
}

int ath12k_pci_mhi_reset(mhi_controller*c){
	struct ath12k_pci*ar=c->priv;
	uint32_t value;
	uint64_t end=timer_read_milliseconds()+1000;
	int r=ath12k_pci_write32(ar,0x38,2);
	if(r)return r;
	do{
		task_msleep(10);
		if((r=ath12k_pci_read32(ar,0x38,&value)))return r;
		if(!(value&2))return pci_clear_master_checked(ar->pdev);
	}while(timer_read_milliseconds()<end);
	return ETIMEDOUT;
}

int ath12k_pci_mhi_stop_dma(mhi_controller*c){
	struct ath12k_pci*ar=c->priv;
	return pci_clear_master_checked(ar->pdev);
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
void(*ath12k_pci_shutdown_trace)(struct ath12k_pci*ar,enum ath12k_pci_shutdown_step step);
#define SHUTDOWN_STEP(ar,step) do{\
	if(ath12k_pci_shutdown_trace)ath12k_pci_shutdown_trace((ar),ATH12K_PCI_SHUTDOWN_##step);\
}while(0)
#else
#define SHUTDOWN_STEP(ar,step) do{(void)(ar);}while(0)
#endif

static bool target_fatal(struct ath12k_pci*ar,uint32_t*ee,uint32_t*status){
	/* A link that no longer answers cannot complete the MHI handshake either. */
	/* Unknown hardware has no target-state registers; let MHI perform its
	 * controller reset instead of requiring the PCI forced-stop callback. */
	if(!ar->hw)return false;
	if(ath12k_pci_target_state(ar,ee,status))return true;
	return *ee==MHI_EE_RDDM||(*status&4)||((*status>>8)&255)==MHI_STATE_SYS_ERR;
}

enum ath12k_pci_run_state ath12k_pci_run_state(struct ath12k_pci*ar){
	uint32_t ee=UINT32_MAX,status=UINT32_MAX;
	if(__atomic_load_n(&ar->failed,__ATOMIC_ACQUIRE))return ATH12K_PCI_CRASHED;
	if(!ar->started)return ATH12K_PCI_IDLE;
	return target_fatal(ar,&ee,&status)?ATH12K_PCI_CRASHED:ATH12K_PCI_RUNNING;
}

const char*ath12k_pci_run_state_name(enum ath12k_pci_run_state state){
	switch(state){
		case ATH12K_PCI_IDLE:return "idle";
		case ATH12K_PCI_RUNNING:return "running";
		case ATH12K_PCI_CRASHED:return "crashed";
		default:return "unknown";
	}
}

static bool ath12k_irq(unsigned irq,void*arg){
	struct ath12k_pci*ar=arg;
	(void)irq;
	if(!__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&ar->failed,__ATOMIC_ACQUIRE))
		mod_delayed_work(ar->queue,&ar->work,0);
	return true;
}

#ifdef CONFIG_FULL_SELFTEST
static struct ath12k_pci*test_failed_reset;
#endif

/*
 * Linux ath12k_mhi_stop: mhi_power_down(graceful) for a running firmware. A
 * device in RDDM or SYS_ERR does not complete MHI reset; pm.c skips it there,
 * and so does the forced power down, which turns bus mastering off instead.
 */
static int stop_mhi(struct ath12k_pci*ar){
	uint32_t ee=UINT32_MAX,status=UINT32_MAX;
	int r;
	if(!ar->mhi.host)return 0;
	/* Not started: no reset, only contexts prepared for a power-up to free. */
	if(mhi_is_quiesced(&ar->mhi))return mhi_power_down(&ar->mhi);
	bool fatal=target_fatal(ar,&ee,&status);
	dev_debug(ar->mhi.cntrl_dev,"ath12k MHI stop: EE %u status 0x%08x, %s",ee,status,fatal?"forced":"graceful");
	if(!fatal){
		if(!(r=mhi_power_down(&ar->mhi)))return 0;
		dev_debug(ar->mhi.cntrl_dev,"ath12k graceful MHI power down: %s; forcing",strerror(r));
	}
	return mhi_power_down_forced(&ar->mhi);
}

static int stop_transport(struct ath12k_pci*ar){
	int r=ath12k_transport_quiesce(ar,false);
	if(r&&r!=EBUSY)return r;
	ath12k_radio_quiesce(ar);
	SHUTDOWN_STEP(ar,MHI_STOP);
	#ifdef CONFIG_FULL_SELFTEST
	r=ar==__atomic_load_n(&test_failed_reset,__ATOMIC_ACQUIRE)?EIO:stop_mhi(ar);
	#else
	r=stop_mhi(ar);
	#endif
	/* Keep the radio and its scan ownership while the device may still DMA.
	 * A later shutdown retry will finish unregistering it after MHI quiesces. */
	if(r)return r;
	if((r=pci_clear_master_checked(ar->pdev)))return r;
	r=ath12k_radio_stop(ar);
	if(r)return r;
	if((r=ath12k_transport_quiesce(ar,true)))return r;
	if(ar->qrtr){
		if((r=qrtr_mhi_remove(ar->qrtr)))return r;
		ar->qrtr=NULL;
	}
	/* QMI starts after mission mode; before it there is nothing to release. */
	if(ar->qmi.dev&&(r=ath12k_qmi_deinit(&ar->qmi,true)))return r;
	return pci_clear_master_checked(ar->pdev);
}

#ifdef CONFIG_FULL_SELFTEST
int ath12k_pci_test_stop(struct ath12k_pci*ar){return stop_transport(ar);}

int ath12k_pci_test_failed_reset(struct ath12k_pci*ar){
	__atomic_store_n(&test_failed_reset,ar,__ATOMIC_RELEASE);
	int r=stop_transport(ar);
	__atomic_store_n(&test_failed_reset,NULL,__ATOMIC_RELEASE);
	return r;
}
#endif

static int free_vectors(pci_dev*pdev){
	if(pdev->msi_checked)return pci_free_irq_vectors_checked(pdev);
	pci_free_irq_vectors(pdev);
	return pdev->irq_mode?EBUSY:0;
}

/* Sixteen MSI vectors, or one shared by every user. */
static int alloc_vectors(pci_dev*pdev){
	int vectors=pci_alloc_irq_vectors(pdev,16,16,PCI_IRQ_MSI);
	if(!pdev->irq_mode)vectors=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI);
	if(!pdev->irq_mode||pdev->msi_pending||vectors!=(int)pdev->msi_vectors)
		return -(vectors<0?-vectors:vectors?:ENOSPC);
	vectors=pdev->msi_vectors;
	return vectors==1||vectors==16?vectors:-ENOTSUP;
}

static int register_handlers(struct ath12k_pci*ar){
	unsigned base,count;
	int r;
	if((r=ath12k_pci_msi_user(ar->vectors,"MHI",&base,&count)))return r;
	for(unsigned i=ar->handlers;i<(ath12k_radio?ar->vectors:count);i++){
		int irq=pci_irq_vector(ar->pdev,i);
		if(irq<0)return -irq;
		if((r=irq_register(irq,ath12k_irq,ar,"ath12k")))return r;
		ar->handlers++;
		irq_enable(irq);
	}
	return 0;
}

static int unregister_handlers(struct ath12k_pci*ar){
	int r;
	while(ar->handlers){
		unsigned index=ar->handlers-1;
		if((r=irq_unregister_handler(pci_irq_vector(ar->pdev,index),ath12k_irq,ar)))return r;
		ar->handlers--;
	}
	return 0;
}

static void ath12k_work(work_struct*work){
	struct ath12k_pci*ar=container_of(to_delayed_work(work),struct ath12k_pci,work);
	uint64_t now=timer_read_milliseconds();
	int r=0;
	if(__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE)||ar->failed)return;
	if(device_handoff_mutation_begin()){
		queue_delayed_work(ar->queue,&ar->work,100);
		return;
	}
	if(!ar->started){
		const firmware*fw=NULL;
		if(!firmware_root_available()||!kernel_boot_completed())goto again;
		if(now<ar->retry)goto again;
		ar->stage="firmware load";
		r=ath12k_fw_load(&ar->firmware,ATH12K_FW_AMSS,0,0,&fw);
		if(firmware_missing(r)){ar->retry=now+1000;goto again;}
		if(r)goto fail;
		ar->mhi.fw_data=fw->data,ar->mhi.fw_size=fw->size;
		r=ath12k_pci_start(ar);
		ar->mhi.fw_data=NULL,ar->mhi.fw_size=0;
		release_firmware(fw);
		if(r)goto fail;
		ar->started=true;
		ar->deadline=now+90000;
		dev_debug(ar->mhi.cntrl_dev,"ath12k MHI firmware download started");
	}
	ar->stage="MHI events";
	if((r=mhi_process_events(&ar->mhi)))goto fail;
	if(!mhi_is_ready(&ar->mhi))goto again;
	if(!ar->qrtr){
		ar->stage="QRTR probe";
		dev_debug(ar->mhi.cntrl_dev,"ath12k MHI mission mode");
		if((r=qrtr_mhi_probe(&ar->qrtr,&ar->mhi,20,21)))goto fail;
	}
	if(!ar->qrtr_started){
		ar->stage="QRTR channel start";
		r=qrtr_mhi_start(ar->qrtr);
		if(r==EAGAIN){if(now>=ar->deadline){r=ETIMEDOUT;goto fail;}goto again;}
		if(r)goto fail;
		ar->qrtr_started=true;
		if((r=ath12k_qmi_init(&ar->qmi,ar->mhi.cntrl_dev,ar->hw,QRTR_EP_NID_AUTO)))goto fail;
		ar->qmi.firmware=&ar->firmware;
		if((r=ath12k_board_identity(ar->pdev,&ar->qmi.identity)))goto fail;
		dev_info(ar->mhi.cntrl_dev,"ath12k QRTR over MHI ready; waiting for WLFW");
	}
	ar->stage="WLFW";
	r=ath12k_qmi_poll(&ar->qmi,now);
	if(r&&r!=EAGAIN)goto fail;
	if(ath12k_radio&&ar->qmi.state==ATH12K_QMI_FW_READY){
		ar->stage="CE/HTC";
		r=ath12k_transport_step(ar,now);
		if(r&&r!=EAGAIN)goto fail;
		if(ath12k_transport_ready(ar))if((r=ath12k_radio_schedule(ar)))goto fail;
	}
again:
	device_handoff_mutation_end();
	if(!__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))
		queue_delayed_work(ar->queue,&ar->work,ar->started&&
			(ath12k_radio||ar->qmi.state!=ATH12K_QMI_FW_READY)?5:100);
	return;
fail:
	__atomic_store_n(&ar->failed,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ar->handlers;i++)irq_disable(pci_irq_vector(ar->pdev,i));
	dev_error(ar->mhi.cntrl_dev,"ath12k startup failed at %s: %s (WLFW state %u)",
		ar->stage?:"initialization",strerror(r),ar->qmi.state);
	ath12k_pci_diagnose(ar);
	if((r=stop_transport(ar)))dev_error(ar->mhi.cntrl_dev,"ath12k reset/cleanup pending: %s",strerror(r));
	device_handoff_mutation_end();
}

static const struct pci_device_id ath12k_ids[]={
	{.vendor=0x17cb,.device=0x1107,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=0x17cb,.device=0x110e,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},{},
};

static void ath12k_reboot(kern_reboot_notify_data*notify);

static int ath12k_probe(pci_dev*pdev,const struct pci_device_id*id){
	struct ath12k_pci*ar;
	uint32_t version;
	unsigned base,count;
	int r,vectors;
	(void)id;
	if(!ath12k_start){
		dev_info(pci_dma_device(pdev),"ath12k startup disabled by ath12k_start=0");
		return ENODEV;
	}
	ar=zalloc(sizeof(*ar));
	if(!ar)return ENOMEM;
	ar->pdev=pdev;
	ar->stopping=true;
	ar->hw=ath12k_hw_params_find(pdev->vendor,pdev->device,2);
	spinlock_init(&ar->window_lock);
	if(!ar->hw){r=ENODEV;goto free_ar;}
	ar->stage="PCI memory enable";
	if((r=pci_enable_device(pdev)))goto free_ar;
	ar->bar=pci_iomap(pdev,0),ar->bar_size=pci_resource_len(pdev,0);
	if(!ar->bar||ar->bar_size<2*WINDOW_START){r=ENODEV;goto disable;}
	ar->stage="hardware version";
	if((r=ath12k_pci_read32(ar,0x1b00000,&version)))goto disable;
	if(!ath12k_hw_params_find(pdev->vendor,pdev->device,(version>>8)&15)){r=ENOTSUP;goto disable;}
	ar->firmware=(struct ath12k_fw){.dev=pci_dma_device(pdev),.hw=ar->hw,
		.cnss_dir=ar->hw->cnss_dir,.major=(version>>8)&15};
	ar->stage="DMA mask";
	if((r=dma_set_mask_and_coherent(pci_dma_device(pdev),(1ULL<<36)-1)))goto disable;
	ar->stage="MSI allocation";
	if((vectors=alloc_vectors(pdev))<0){r=-vectors;goto free_vectors;}
	ar->vectors=vectors;
	ar->config=*ar->hw->mhi_config;
	memcpy(ar->events,ar->config.event_cfg,sizeof(ar->events));
	if(vectors==1)ar->events[0].irq=ar->events[1].irq=0;
	ar->config.event_cfg=ar->events;
	ar->mhi=(mhi_controller){.cntrl_dev=pci_dma_device(pdev),.reg_len=WINDOW_START,
		.iova_stop=(1ULL<<36)-1,.timeout_ms=90000,.read_reg=mhi_read,.write_reg=mhi_write,
		.reset=ath12k_pci_mhi_reset,.stop_dma=ath12k_pci_mhi_stop_dma,.priv=ar,
		.rddm_size=ar->hw->rddm_size};
	const iommu_domain*domain=iommu_device_domain(ar->mhi.cntrl_dev);
	if(domain&&!domain->dma_direct){
		ar->mhi.iova_start=MAX(ar->mhi.iova_start,domain->aperture_start);
		ar->mhi.iova_stop=MIN(ar->mhi.iova_stop,domain->aperture_end);
	}
	ar->stage="MHI registration";
	if((r=mhi_register_controller(&ar->mhi,&ar->config)))goto free_vectors;
	ar->stage="workqueue allocation";
	ar->queue=alloc_ordered_workqueue("ath12k",0);
	if(!ar->queue){r=errno?:ENOMEM;goto unregister;}
	INIT_DELAYED_WORK(&ar->work,ath12k_work);
	ath12k_pci_msi_user(vectors,"MHI",&base,&count);
	ar->stage="IRQ handlers";
	if((r=register_handlers(ar)))goto handlers;
	ar->stage="PCIe ASPM disable";
	if(pdev->pcie_cap){
		if((r=pci_read_config_word(pdev,pdev->pcie_cap+0x10,&ar->link_control)))goto handlers;
		ar->aspm_saved=true;
		if((r=pci_write_config_word(pdev,pdev->pcie_cap+0x10,ar->link_control&~3U)))goto handlers;
	}
	/* Without it a reboot leaves MHI and DMA running into the next boot. */
	ar->stage="reboot notifier";
	mutex_init(&ar->reboot_lock,"ath12k-reboot");
	if((r=ath12k_pci_reboot_attach(ar)))goto handlers;
	dev_info(ar->mhi.cntrl_dev,"ath12k %s rev %u.%u BAR0 %llu bytes, %u MSI vectors (MHI %u, CE %u, DP %u)",
		ar->hw->name,(version>>8)&15,(version>>4)&15,(unsigned long long)ar->bar_size,
		ar->vectors,count,vectors==1?1:5,vectors==1?1:8);
	/* A reboot began first: drvdata stays unpublished and nothing is started. */
	ar->stage="start before reboot";
	if(!ath12k_pci_publish(ar)){r=ECANCELED;goto handlers;}
	/* Published: the hook only ever sees a device that probe has finished. */
	if((r=ath12k_pci_handoff_attach(ar)))
		dev_warn(ar->mhi.cntrl_dev,"ath12k handoff hook: %s; bus mastering stops at handoff",strerror(r));
	return 0;
handlers:
	__atomic_store_n(&ar->stopping,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ar->handlers;i++)irq_unregister_handler(pci_irq_vector(pdev,i),ath12k_irq,ar);
	ar->handlers=0;
	cancel_delayed_work_sync(&ar->work);
	destroy_workqueue(ar->queue);
	ar->queue=NULL;
unregister:
	mhi_unregister_controller(&ar->mhi);
free_vectors:
	{
		int cleanup=free_vectors(pdev);
		if(cleanup){
			ar->failed=true;
			pci_set_drvdata(pdev,ar);
			dev_error(pci_dma_device(pdev),"ath12k MSI cleanup pending: %s",strerror(cleanup));
			return cleanup;
		}
	}
disable:
	if(ar->aspm_saved)pci_write_config_word(pdev,pdev->pcie_cap+0x10,ar->link_control);
	pci_disable_device(pdev);
free_ar:
	dev_error(pci_dma_device(pdev),"ath12k probe failed at %s: %s",
		ar->stage?:"hardware match",strerror(r));
	/* The reboot notifier may still be leaving reboot_lock; the reboot reclaims ar. */
	if(__atomic_load_n(&ar->rebooting,__ATOMIC_ACQUIRE))return r;
	free(ar);
	return r;
}

/*
 * Linux ath12k_pci_shutdown -> ath12k_pci_power_down: MSI off, ath12k_mhi_stop,
 * ath12k_pci_sw_reset; the PCI core then clears bus mastering for kexec. The
 * chip stays powered and on the link, as the next OS's driver starts it from
 * PBL. Every step runs even after a failure; the first error is returned.
 */
int ath12k_pci_shutdown(struct ath12k_pci*ar,enum ath12k_pci_run_state*from){
	pci_dev*pdev=ar->pdev;
	enum ath12k_pci_run_state state;
	int r,first;
	__atomic_store_n(&ar->stopping,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ar->handlers;i++)irq_disable(pci_irq_vector(pdev,i));
	if(ar->queue)cancel_delayed_work_sync(&ar->work);
	state=ath12k_pci_run_state(ar);
	if(from)*from=state;
	dev_debug(ar->mhi.cntrl_dev,"ath12k shutdown from %s",ath12k_pci_run_state_name(state));
	/* ath12k_core/qmi stop and MHI stop: no DMA once this succeeds. */
	first=stop_transport(ar);
	if(first)dev_debug(ar->mhi.cntrl_dev,"ath12k shutdown: MHI/transport stop: %s",strerror(first));
	SHUTDOWN_STEP(ar,IRQ_RELEASE);
	r=unregister_handlers(ar);
	/* A handler still registered keeps its vector. */
	if(!r)r=free_vectors(pdev);
	if(r)dev_debug(ar->mhi.cntrl_dev,"ath12k shutdown: IRQ/MSI release: %s",strerror(r));
	if(!first)first=r;
	SHUTDOWN_STEP(ar,BUS_MASTER);
	if((r=pci_clear_master_checked(pdev))){
		dev_debug(ar->mhi.cntrl_dev,"ath12k shutdown: bus master: %s",strerror(r));
		if(!first)first=r;
	}
	/* Never started: as Linux without ATH12K_PCI_FLAG_INIT_DONE, the chip stays as found. */
	if(state!=ATH12K_PCI_IDLE){
		SHUTDOWN_STEP(ar,POWER_DOWN);
		if((r=ath12k_pci_power_down(ar))){
			dev_debug(ar->mhi.cntrl_dev,"ath12k shutdown: power down at %s: %s",
				ar->stage?:"start",strerror(r));
			if(!first)first=r;
		}
	}
	if(!first)ar->down=true;
	return first;
}

/* Every shutdown entry holds reboot_lock: handoff offline, reboot and quiesce. */
static int shutdown_locked(struct ath12k_pci*ar){
	return ar->down?0:ath12k_pci_shutdown(ar,NULL);
}

/*
 * Before remove. The handoff hook and the reboot notifier stay attached while
 * the shutdown runs, so a handoff or reboot arriving meanwhile still finds the
 * device (it waits on reboot_lock, then sees it down). Only a device that is
 * down loses them, and then remove cannot fail. EBUSY while a handoff holds
 * the hook offline or a reboot has begun. While this runs, an abandoned
 * handoff does not restart the device (quiescing), so it is down still once
 * both hooks are gone.
 *
 * Lock order: the handoff framework's offline_lock, then ar->reboot_lock (the
 * offline and online hooks). This function holds reboot_lock only on its own:
 * the hook and notifier (un)registrations, which take offline_lock and the
 * reboot notifier lock, run with it released. The reboot notifier and probe's
 * publish take reboot_lock alone. MHI and transport locks nest inside it.
 */
int ath12k_pci_quiesce(pci_dev*pdev){
	static bool warned;
	struct ath12k_pci*ar=pci_get_drvdata(pdev);
	int r;
	if(!ar)return 0;
	if(mutex_lock_uninterruptible(&ar->reboot_lock))return EINTR;
	ar->quiescing=true;
	r=shutdown_locked(ar);
	mutex_unlock(&ar->reboot_lock);
	if(!r)r=ath12k_pci_handoff_detach(ar);
	if(!r&&(r=ath12k_pci_reboot_detach(ar))){
		/* Still bound: keep the handoff hook, which finds the device down. */
		int hook=ath12k_pci_handoff_attach(ar);
		if(hook)dev_warn(ar->mhi.cntrl_dev,"ath12k handoff hook lost: %s",strerror(hook));
	}
	(void)mutex_lock_uninterruptible(&ar->reboot_lock);
	/* Cannot happen while online honours quiescing; never reported as quiesced. */
	if(!r&&!ar->down){
		if(!__atomic_exchange_n(&warned,true,__ATOMIC_ACQ_REL))
			dev_warn(ar->mhi.cntrl_dev,"ath12k restarted while quiescing; not removable");
		r=EIO;
	}
	ar->quiescing=false;
	mutex_unlock(&ar->reboot_lock);
	return r;
}

/* Restarts a device a handoff took down and then abandoned, as probe started it. */
static int restart(struct ath12k_pci*ar){
	int r,vectors;
	SHUTDOWN_STEP(ar,RESTART);
	if((r=ath12k_transport_destroy(ar)))return r;
	if((vectors=alloc_vectors(ar->pdev))<0)return -vectors;
	if(vectors!=(int)ar->vectors){
		(void)free_vectors(ar->pdev);
		return ENOTSUP;
	}
	if((r=register_handlers(ar))){
		if(!unregister_handlers(ar))(void)free_vectors(ar->pdev);
		return r;
	}
	ar->started=ar->qrtr_started=ar->down=false;
	ar->stage=NULL,ar->retry=0,ar->mmio_error=0;
	__atomic_store_n(&ar->failed,false,__ATOMIC_RELEASE);
	__atomic_store_n(&ar->stopping,false,__ATOMIC_RELEASE);
	queue_delayed_work(ar->queue,&ar->work,1);
	return 0;
}

static int ath12k_handoff_offline(device_handoff_offline*hook){
	struct ath12k_pci*ar=container_of(hook,struct ath12k_pci,handoff);
	enum ath12k_pci_run_state from=ATH12K_PCI_IDLE;
	int r=0;
	ar->handoff_resume=false;
	if(mutex_lock_uninterruptible(&ar->reboot_lock))return EINTR;
	/* A reboot or remove has already shut it down. */
	if(!__atomic_load_n(&ar->rebooting,__ATOMIC_ACQUIRE)&&!ar->down){
		r=ath12k_pci_shutdown(ar,&from);
		log_info("ath12k %s: handoff shutdown from %s: r=%d",
			ar->mhi.cntrl_dev->id,ath12k_pci_run_state_name(from),r);
		ar->handoff_resume=!r&&from!=ATH12K_PCI_CRASHED;
	}
	mutex_unlock(&ar->reboot_lock);
	/* The handoff goes on: bus mastering is off and the PCI handoff retires what is left. */
	return 0;
}

static int ath12k_handoff_online(device_handoff_offline*hook){
	struct ath12k_pci*ar=container_of(hook,struct ath12k_pci,handoff);
	int r=0;
	if(!ar->handoff_resume)return 0;
	ar->handoff_resume=false;
	SHUTDOWN_STEP(ar,ONLINE);
	if(mutex_lock_uninterruptible(&ar->reboot_lock))return EINTR;
	/* A removal is quiescing it: it stays down for remove. */
	if(ar->quiescing)dev_debug(ar->mhi.cntrl_dev,"ath12k not restarted: being removed");
	else if(!__atomic_load_n(&ar->rebooting,__ATOMIC_ACQUIRE)&&(r=restart(ar))){
		__atomic_store_n(&ar->failed,true,__ATOMIC_RELEASE);
		dev_error(ar->mhi.cntrl_dev,"ath12k restart after an abandoned handoff: %s",strerror(r));
	}
	mutex_unlock(&ar->reboot_lock);
	return r;
}

int ath12k_pci_handoff_attach(struct ath12k_pci*ar){
	int r;
	ar->handoff=(device_handoff_offline){.name="ath12k",
		.offline=ath12k_handoff_offline,.online=ath12k_handoff_online};
	if(!(r=device_handoff_offline_register(&ar->handoff)))ar->handoff_registered=true;
	return r;
}

int ath12k_pci_handoff_detach(struct ath12k_pci*ar){
	int r;
	if(!ar->handoff_registered)return 0;
	/* EBUSY: a handoff holds it down until its outcome is known. */
	if((r=device_handoff_offline_unregister(&ar->handoff)))return r;
	ar->handoff_registered=false;
	return 0;
}

/* As mainline's shutdown: MHI and DMA must not run on into the next boot's memory. */
static void ath12k_reboot(kern_reboot_notify_data*notify){
	struct ath12k_pci*ar=notify?notify->data:NULL;
	if(!ar||kern_panic_in_progress())return;
	ath12k_pci_reboot_quiesce(ar);
}

void ath12k_pci_reboot_quiesce(struct ath12k_pci*ar){
	int r;
	__atomic_store_n(&ar->rebooting,true,__ATOMIC_RELEASE);
	/* A signal must not skip the quiesce: a started device would DMA through the reset. */
	if(mutex_lock_uninterruptible(&ar->reboot_lock))return;
	/* An unpublished device has nothing running; the latch keeps probe from starting it. */
	if(pci_get_drvdata(ar->pdev)==ar&&(r=shutdown_locked(ar)))
		dev_warn(ar->mhi.cntrl_dev,"ath12k reboot quiesce: %s",strerror(r));
	mutex_unlock(&ar->reboot_lock);
}

bool ath12k_pci_publish(struct ath12k_pci*ar){
	bool started=false;
	if(mutex_lock(&ar->reboot_lock))return false;
	if(!__atomic_load_n(&ar->rebooting,__ATOMIC_ACQUIRE)){
		pci_set_drvdata(ar->pdev,ar);
		__atomic_store_n(&ar->stopping,false,__ATOMIC_RELEASE);
		queue_delayed_work(ar->queue,&ar->work,1);
		started=true;
	}
	mutex_unlock(&ar->reboot_lock);
	return started;
}

int ath12k_pci_reboot_attach(struct ath12k_pci*ar){
	int r=kern_reboot_notify_register(REBOOT_PRIO_PRE,ath12k_reboot,ar);
	if(!r)ar->reboot_registered=true;
	return r;
}

int ath12k_pci_reboot_detach(struct ath12k_pci*ar){
	int r;
	if(!ar->reboot_registered)return 0;
	/* EBUSY: a reboot has begun and its notifier may still use ar. */
	if((r=kern_reboot_notify_unregister(REBOOT_PRIO_PRE,ath12k_reboot,ar)))return r;
	ar->reboot_registered=false;
	return 0;
}

static void ath12k_remove(pci_dev*pdev){
	struct ath12k_pci*ar=pci_get_drvdata(pdev);
	if(!ar)return;
	/* The PCI core quiesced it already; again it only confirms. */
	if(ath12k_pci_quiesce(pdev))return;
	if(ath12k_transport_destroy(ar))return;
	if(ar->mhi.host&&mhi_unregister_controller(&ar->mhi))return;
	if(ar->queue)destroy_workqueue(ar->queue);
	if(ar->aspm_saved)pci_write_config_word(pdev,pdev->pcie_cap+0x10,ar->link_control);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	free(ar);
}

static pci_driver ath12k_driver={
	.name="ath12k-pci",.id_table=ath12k_ids,.probe=ath12k_probe,
	.quiesce=ath12k_pci_quiesce,.remove=ath12k_remove,
};
REGISTER_PCI_DRIVER(ath12k_driver);
