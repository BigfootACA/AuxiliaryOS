/*
 * Copyright (C) 2015-2021 The Linux Foundation. All rights reserved.
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 * Qualcomm Embedded USB Debugger
 */

#define TAG "qcom-eud"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/handoff.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/usb/usb.h>
#include<kernel/soc/qcom/scm.h>
#include"qcom-eud.h"
#include<platform.h>

#define EUD_REG_INT1_EN_MASK  0x0024U
#define EUD_REG_INT_STATUS_1  0x0044U
#define EUD_REG_CTL_OUT_1     0x0074U
#define EUD_REG_VBUS_INT_CLR  0x0080U
#define EUD_REG_CSR_EUD_EN    0x1014U
#define EUD_REG_SW_ATTACH_DET 0x1018U
#define EUD_REG_EUD_EN2       0x0000U

#define EUD_ENABLE        BIT(0)
#define EUD_INT_PET_EUD   BIT(0)
#define EUD_INT_VBUS      BIT(2)
#define EUD_INT_SAFE_MODE BIT(4)
#define EUD_INT_ALL       (EUD_INT_VBUS|EUD_INT_SAFE_MODE)
#define EUD_REGISTER_SIZE (EUD_REG_SW_ATTACH_DET+4U)

typedef struct qcom_eud{
	device*dev;
	usb_role_switch*role_switch;
	clk*cfg_clock;
	uint8_t*base;
	uint64_t mode_manager;
	bool mode_manager_valid;
	mutex operation_lock;
	spinlock event_lock;
	wait_queue event_wait;
	task*worker;
	unsigned irq;
	bool irq_registered;
	bool worker_stopping;
	bool event_pending;
	bool enabled;
	bool usb_attached;
	bool clock_enabled;
}qcom_eud;

static int qcom_eud_get_clock(qcom_eud*eud){
	int r;
	if(!of_is_compatible(&eud->dev->of,"qcom,msm-eud"))return 0;
	errno=0;
	eud->cfg_clock=clk_get_optional(eud->dev,"cfg_ahb_clk");
	if(!eud->cfg_clock)return errno;
	if((r=clk_prepare_enable(eud->cfg_clock))!=0)return r;
	eud->clock_enabled=true;
	return 0;
}

static void qcom_eud_put_clock(qcom_eud*eud){
	if(eud->clock_enabled)clk_disable_unprepare(eud->cfg_clock);
	eud->clock_enabled=false;
	clk_put(eud->cfg_clock),eud->cfg_clock=NULL;
}

int qcom_eud_init_detach(uint8_t*base){
	if(!base)return EINVAL;
	if(mmio_read32(base+EUD_REG_CSR_EUD_EN)&EUD_ENABLE)return EBUSY;
	/* Clear firmware's attach state before the shared PHY supply turns on. */
	mmio_write32(base+EUD_REG_SW_ATTACH_DET,0);
	mem_barrier();
	return mmio_read32(base+EUD_REG_SW_ATTACH_DET)&EUD_INT_PET_EUD?EIO:0;
}

static void qcom_eud_clear_vbus_irq(qcom_eud*eud){
	mmio_write32(eud->base+EUD_REG_VBUS_INT_CLR,BIT(0));
	mmio_write32(eud->base+EUD_REG_VBUS_INT_CLR,0);
}

static int qcom_eud_pet(qcom_eud*eud){
	uint32_t value;
	if(unlikely(!eud||!eud->base))RET(EINVAL);
	value=mmio_read32(eud->base+EUD_REG_SW_ATTACH_DET);
	if(value&EUD_INT_PET_EUD){
		mmio_write32(eud->base+EUD_REG_SW_ATTACH_DET,0);
		for(unsigned i=0;i<100U;i++){
			if(mmio_read32(eud->base+EUD_REG_SW_ATTACH_DET)==0)goto attach;
			usleep(1);
		}
		RET(ETIMEDOUT);
	}
attach:
	mmio_write32(eud->base+EUD_REG_SW_ATTACH_DET,EUD_INT_PET_EUD);
	return 0;
}

static int qcom_eud_worker(void*arg){
	qcom_eud*eud=arg;
	uintn_t flags;
	if(unlikely(!eud))return EINVAL;
	flags=spinlock_lock_irqsave(&eud->event_lock);
	while(!eud->worker_stopping){
		bool attached;
		int r;
		while(!eud->event_pending&&!eud->worker_stopping){
			/* Idle here is where an OS handoff freezes it. */
			r=sched_handoff_wait(&eud->event_wait,&eud->event_lock,&flags,0);
			if(r&&r!=EINTR){
				spinlock_unlock_irqrestore(&eud->event_lock,flags);
				return r;
			}
		}
		if(eud->worker_stopping)break;
		attached=eud->usb_attached,eud->event_pending=false;
		spinlock_unlock_irqrestore(&eud->event_lock,flags);
		r=eud->role_switch?usb_role_switch_set_role(eud->role_switch,attached?USB_ROLE_DEVICE:USB_ROLE_HOST):0;
		if(r)dev_err(eud->dev,"failed to select %s role: %s",attached?"device":"host",strerror(r));
		flags=spinlock_lock_irqsave(&eud->event_lock);
	}
	spinlock_unlock_irqrestore(&eud->event_lock,flags);
	return 0;
}

static bool qcom_eud_irq(unsigned irq,void*arg){
	qcom_eud*eud=arg;
	uint32_t status;
	uintn_t flags;
	bool handled=false,wake=false;
	(void)irq;
	if(unlikely(!eud||!eud->base))return false;
	status=mmio_read32(eud->base+EUD_REG_INT_STATUS_1)&EUD_INT_ALL;
	if(status&EUD_INT_VBUS){
		bool attached=!!(mmio_read32(eud->base+EUD_REG_CTL_OUT_1)&
			EUD_INT_SAFE_MODE);
		flags=spinlock_lock_irqsave(&eud->event_lock);
		if(!eud->worker_stopping){
			eud->usb_attached=attached,eud->event_pending=true;
			wake=true;
		}
		spinlock_unlock_irqrestore(&eud->event_lock,flags);
		qcom_eud_clear_vbus_irq(eud);
		handled=true;
	}
	if(status&EUD_INT_SAFE_MODE){
		int r=qcom_eud_pet(eud);
		if(r)dev_err(eud->dev,"EUD PET sequence failed: %s",strerror(r));
		handled=true;
	}
	if(wake)(void)wait_queue_wake_all(&eud->event_wait);
	return handled;
}

static int qcom_eud_enable_locked(qcom_eud*eud){
	int r;
	if(eud->enabled)return 0;
	if(eud->mode_manager_valid&&
		(r=qcom_scm_io_writel(eud->mode_manager+EUD_REG_EUD_EN2,1))!=0)
		return r;
	mmio_write32(eud->base+EUD_REG_CSR_EUD_EN,EUD_ENABLE);
	mmio_write32(eud->base+EUD_REG_INT1_EN_MASK,EUD_INT_VBUS|EUD_INT_SAFE_MODE);
	if(eud->role_switch&&(r=usb_role_switch_set_role(eud->role_switch,USB_ROLE_DEVICE))!=0){
		mmio_write32(eud->base+EUD_REG_INT1_EN_MASK,0);
		mmio_write32(eud->base+EUD_REG_CSR_EUD_EN,0);
		if(eud->mode_manager_valid)
			(void)qcom_scm_io_writel(eud->mode_manager+EUD_REG_EUD_EN2,0);
		return r;
	}
	eud->enabled=true;
	return 0;
}

static int qcom_eud_disable_locked(qcom_eud*eud){
	int r;
	if(!eud->enabled)return 0;
	mmio_write32(eud->base+EUD_REG_INT1_EN_MASK,0);
	r=eud->mode_manager_valid?
		qcom_scm_io_writel(eud->mode_manager+EUD_REG_EUD_EN2,0):0;
	if(r){
		mmio_write32(eud->base+EUD_REG_INT1_EN_MASK,EUD_INT_ALL);
		return r;
	}
	mmio_write32(eud->base+EUD_REG_CSR_EUD_EN,0);
	eud->enabled=false;
	return r;
}

int qcom_eud_set_enabled(device*dev,bool enable){
	qcom_eud*eud=dev?dev->data:NULL;
	int r;
	if(unlikely(!dev||!eud||eud->dev!=dev))RET(EINVAL);
	if((r=mutex_lock(&eud->operation_lock))!=0)return r;
	r=enable?qcom_eud_enable_locked(eud):qcom_eud_disable_locked(eud);
	mutex_unlock(&eud->operation_lock);
	return r;
}

bool qcom_eud_is_enabled(device*dev){
	qcom_eud*eud=dev?dev->data:NULL;
	bool enabled=false;
	if(!dev||!eud||eud->dev!=dev)return false;
	if(mutex_lock(&eud->operation_lock)==0){
		enabled=eud->enabled;
		mutex_unlock(&eud->operation_lock);
	}
	return enabled;
}

static void qcom_eud_stop_worker(qcom_eud*eud){
	uintn_t flags;
	task*worker;
	if(!eud)return;
	flags=spinlock_lock_irqsave(&eud->event_lock);
	eud->worker_stopping=true,worker=eud->worker;
	spinlock_unlock_irqrestore(&eud->event_lock,flags);
	(void)wait_queue_wake_all(&eud->event_wait);
	if(worker){
		int r;
		do{
			r=task_join(worker,NULL);
		}while(r==EINTR);
		eud->worker=NULL;
	}
}

int qcom_eud_parse_resources(
	device*dev,uint8_t**base,uint64_t*mode_manager,bool*mode_manager_valid
){
	device_mem*resource;
	if(unlikely(!dev||!base||!mode_manager||!mode_manager_valid||!dev->res))RET(EINVAL);
	resource=dev->res;
	if(resource->length<EUD_REGISTER_SIZE)RET(EINVAL);
	if(resource->next&&resource->next->length<4U)RET(EINVAL);
	*base=(uint8_t*)(uintptr_t)resource->base;
	*mode_manager_valid=resource->next!=NULL;
	*mode_manager=resource->next?resource->next->real:0;
	return 0;
}

static int qcom_eud_probe(device*dev){
	qcom_eud*eud;
	irq_type type=IRQ_TYPE_NONE;
	int r;
	if(unlikely(!dev||!(eud=dev->data)||!dev->res))RET(EINVAL);
	memzero(eud,sizeof(*eud));
	eud->dev=dev;
	if((r=qcom_eud_parse_resources(
		dev,&eud->base,&eud->mode_manager,&eud->mode_manager_valid
	))!=0)return r;
	mutex_init(&eud->operation_lock,"qcom-eud-operation");
	spinlock_init(&eud->event_lock);
	eud->event_wait=(wait_queue)wait_queue_initiator("qcom-eud-event");
	/* The downstream binding has the USB controller follow EUD through extcon, without a role switch. */
	errno=0;
	eud->role_switch=usb_role_switch_get(dev);
	if(!eud->role_switch&&!of_is_compatible(&dev->of,"qcom,msm-eud")){
		if(errno)return errno;
		return EPROBE_DEFER;
	}
	if(eud->mode_manager_valid){
		uint32_t enabled=0;
		if(!qcom_scm_io_readl(eud->mode_manager+EUD_REG_EUD_EN2,&enabled))eud->enabled=enabled&1U;
	}
	if((r=qcom_eud_get_clock(eud))!=0)goto fail;
	if(of_is_compatible(&dev->of,"qcom,msm-eud")){
		eud->enabled=!!(mmio_read32(eud->base+EUD_REG_CSR_EUD_EN)&EUD_ENABLE);
		if(!eud->enabled&&(r=qcom_eud_init_detach(eud->base))!=0)goto fail;
	}
	eud->worker=task_create_kernel_ex("qcom-eud",qcom_eud_worker,eud,TASK_PRIORITY_DEFAULT,false);
	if(!eud->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(eud->worker))!=0){
		task_free(eud->worker),eud->worker=NULL;
		goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&eud->irq,&type))!=0)goto fail;
	if((r=irq_register(eud->irq,qcom_eud_irq,eud,"qcom-eud"))!=0)goto fail;
	eud->irq_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(eud->irq,type))!=0)goto fail;
	irq_enable(eud->irq);
	dev_info(dev,"Qualcomm Embedded USB Debugger registered, %s",eud->enabled?"enabled":"disabled");
	return 0;
fail:
	if(eud->irq_registered){
		irq_disable(eud->irq);
		(void)irq_unregister_handler(eud->irq,qcom_eud_irq,eud);
		eud->irq_registered=false;
	}
	qcom_eud_stop_worker(eud);
	usb_role_switch_put(eud->role_switch),eud->role_switch=NULL;
	qcom_eud_put_clock(eud);
	return r;
}

static int qcom_eud_remove(device*dev){
	qcom_eud*eud=dev?dev->data:NULL;
	int r;
	if(unlikely(!eud||eud->dev!=dev))RET(EINVAL);
	if(eud->irq_registered){
		irq_disable(eud->irq);
		(void)irq_unregister_handler(eud->irq,qcom_eud_irq,eud);
		eud->irq_registered=false;
	}
	qcom_eud_stop_worker(eud);
	(void)mutex_lock_uninterruptible(&eud->operation_lock);
	if(eud->enabled)r=qcom_eud_disable_locked(eud);
	else r=0;
	mutex_unlock(&eud->operation_lock);
	if(r)dev_err(dev,"failed to disable EUD during removal: %s",strerror(r));
	usb_role_switch_put(eud->role_switch),eud->role_switch=NULL;
	qcom_eud_put_clock(eud);
	return 0;
}

static of_match qcom_eud_matches[]={
	{"qcom,sc7280-eud",NULL},
	{"qcom,eud",NULL},
	{"qcom,msm-eud",NULL},
	{NULL,NULL},
};

static driver qcom_eud_driver={
	.id="qcom-eud",
	.name="Qualcomm Embedded USB Debugger",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_eud),
	.probe=qcom_eud_probe,
	.remove=qcom_eud_remove,
	.of=qcom_eud_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_eud_driver);
