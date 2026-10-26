/*
 * Intel 6300ESB watchdog, adapted from Linux drivers/watchdog/i6300esb.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define TAG "i6300esb"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/watchdog.h>

#define ESB_VENDOR_ID 0x8086U
#define ESB_DEVICE_ID 0x25abU
#define ESB_CONFIG_REG 0x60U
#define ESB_LOCK_REG 0x68U
#define ESB_TIMER1_REG 0x00U
#define ESB_TIMER2_REG 0x04U
#define ESB_RELOAD_REG 0x0cU
#define ESB_WDT_ENABLE BIT(1)
#define ESB_WDT_LOCK BIT(0)
#define ESB_WDT_TIMEOUT BIT(9)
#define ESB_WDT_RELOAD BIT(8)
#define ESB_UNLOCK1 0x80U
#define ESB_UNLOCK2 0x86U
#define ESB_TIMEOUT_MIN 1U
#define ESB_TIMEOUT_MAX 2046U
#define ESB_TIMEOUT_DEFAULT 30U

typedef struct esb_watchdog{
	pci_dev*pci;
	uint8_t*base;
	char name[32];
	bool watchdog_registered;
	bool reboot_registered;
	bool previous_timeout;
	watchdog_device watchdog;
}esb_watchdog;

static void esb_unlock(esb_watchdog*esb){
	mmio_write16(esb->base+ESB_RELOAD_REG,ESB_UNLOCK1);
	mmio_write16(esb->base+ESB_RELOAD_REG,ESB_UNLOCK2);
}

static void esb_reload(esb_watchdog*esb,uint16_t value){
	esb_unlock(esb);
	mmio_write16(esb->base+ESB_RELOAD_REG,value);
}

static int esb_start(watchdog_device*watchdog){
	esb_watchdog*esb=container_of(watchdog,esb_watchdog,watchdog);
	uint8_t lock=ESB_WDT_ENABLE;
	uint8_t programmed;
	int r;
	esb_reload(esb,ESB_WDT_RELOAD);
	if(watchdog->options&WDOG_NO_WAY_OUT)lock|=ESB_WDT_LOCK;
	if((r=pci_write_config_byte(esb->pci,ESB_LOCK_REG,lock))!=0)return r;
	if((r=pci_read_config_byte(esb->pci,ESB_LOCK_REG,&programmed))!=0)return r;
	if(!(programmed&ESB_WDT_ENABLE))return EIO;
	if((watchdog->options&WDOG_NO_WAY_OUT)&&!(programmed&ESB_WDT_LOCK))return EIO;
	return 0;
}

static int esb_stop(watchdog_device*watchdog){
	esb_watchdog*esb=container_of(watchdog,esb_watchdog,watchdog);
	uint8_t lock;
	int r;
	esb_reload(esb,ESB_WDT_RELOAD);
	if((r=pci_write_config_byte(esb->pci,ESB_LOCK_REG,0))!=0)return r;
	if((r=pci_read_config_byte(esb->pci,ESB_LOCK_REG,&lock))!=0)return r;
	return lock&ESB_WDT_ENABLE?EBUSY:0;
}

static int esb_ping(watchdog_device*watchdog){
	esb_watchdog*esb=container_of(watchdog,esb_watchdog,watchdog);
	esb_reload(esb,ESB_WDT_RELOAD);
	return 0;
}

static int esb_set_timeout(watchdog_device*watchdog,uint32_t seconds){
	esb_watchdog*esb=container_of(watchdog,esb_watchdog,watchdog);
	uint32_t ticks;
	if(seconds<ESB_TIMEOUT_MIN||seconds>ESB_TIMEOUT_MAX)return ERANGE;
	ticks=seconds<<9;
	esb_unlock(esb);
	mmio_write32(esb->base+ESB_TIMER1_REG,ticks);
	esb_unlock(esb);
	mmio_write32(esb->base+ESB_TIMER2_REG,ticks);
	esb_reload(esb,ESB_WDT_RELOAD);
	watchdog->timeout=seconds;
	return 0;
}

static const watchdog_ops esb_ops={
	.start=esb_start,
	.stop=esb_stop,
	.ping=esb_ping,
	.set_timeout=esb_set_timeout,
};

static int esb_initialize(esb_watchdog*esb){
	uint8_t lock;
	uint16_t reload;
	int r;
	if((r=pci_write_config_word(esb->pci,ESB_CONFIG_REG,0x0003U))!=0)return r;
	if((r=pci_read_config_byte(esb->pci,ESB_LOCK_REG,&lock))!=0)return r;
	if(lock&ESB_WDT_LOCK){
		esb->watchdog.options|=WDOG_NO_WAY_OUT;
		log_warn("%s: watchdog configuration is locked",esb->pci->name);
	}
	if((r=pci_write_config_byte(esb->pci,ESB_LOCK_REG,0))!=0)return r;
	esb_unlock(esb);
	reload=mmio_read16(esb->base+ESB_RELOAD_REG);
	esb->previous_timeout=!!(reload&ESB_WDT_TIMEOUT);
	esb_reload(esb,ESB_WDT_TIMEOUT|ESB_WDT_RELOAD);
	return esb_set_timeout(&esb->watchdog,esb->watchdog.timeout);
}

static void esb_reboot(kern_reboot_notify_data*notify){
	esb_watchdog*esb=notify?notify->data:NULL;
	if(!esb)return;
	if(kern_reboot_watchdog_expired())return;
	(void)esb_stop(&esb->watchdog);
}

static int esb_probe(pci_dev*pdev,const struct pci_device_id*id){
	esb_watchdog*esb;
	int r;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[0].flags&PCI_RESOURCE_MEM)||pci_resource_len(pdev,0)<0x10U))return ENODEV;
	if(unlikely(!(esb=zalloc(sizeof(*esb)))))return ENOMEM;
	esb->pci=pdev;
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if(!(esb->base=pci_iomap(pdev,0))){
		r=EFAULT;
		goto disable;
	}
	if(snprintf(esb->name,sizeof(esb->name),"i6300esb-%s",pdev->name)<=0){
		r=EINVAL;
		goto disable;
	}
	esb->watchdog=(watchdog_device){
		.name=esb->name,
		.dev=pdev->dev,
		.ops=&esb_ops,
		.timeout=ESB_TIMEOUT_DEFAULT,
		.min_timeout=ESB_TIMEOUT_MIN,
		.max_timeout=ESB_TIMEOUT_MAX,
	};
	if((r=esb_initialize(esb))!=0)goto disable;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_POST,esb_reboot,esb))!=0){
		goto disable;
	}
	esb->reboot_registered=true;
	if((r=watchdog_register(&esb->watchdog))!=0){
		(void)kern_reboot_notify_unregister(REBOOT_PRIO_POST,esb_reboot,esb);
		esb->reboot_registered=false;
		goto disable;
	}
	esb->watchdog_registered=true;
	pci_set_drvdata(pdev,esb);
	log_info(
		"%s: Intel 6300ESB watchdog, heartbeat %u seconds%s%s",
		pdev->name,esb->watchdog.timeout,esb->watchdog.options&WDOG_NO_WAY_OUT?", nowayout":"",esb->previous_timeout?", previous reset":""
	);
	return 0;
disable:
	pci_disable_device(pdev);
fail:
	free(esb);
	return r;
}

static int esb_quiesce(pci_dev*pdev){
	esb_watchdog*esb=pci_get_drvdata(pdev);
	if(!esb||!esb->watchdog_registered)return 0;
	return watchdog_stop(&esb->watchdog);
}

static void esb_remove(pci_dev*pdev){
	esb_watchdog*esb=pci_get_drvdata(pdev);
	int r;
	if(!esb)return;
	if(esb->watchdog_registered){
		if((r=watchdog_unregister(&esb->watchdog))!=0){
			log_warn("%s: watchdog removal blocked, retaining device: %s",pdev->name,strerror(r));
			return;
		}
		esb->watchdog_registered=false;
	}
	if(esb->reboot_registered&&(r=kern_reboot_notify_unregister(REBOOT_PRIO_POST,esb_reboot,esb))!=0){
		log_warn("%s: reboot notifier removal failed, retaining device: %s",pdev->name,strerror(r));
		return;
	}
	esb->reboot_registered=false;
	pci_set_drvdata(pdev,NULL);
	pci_disable_device(pdev);
	free(esb);
}

static const struct pci_device_id esb_ids[]={
	{
		.vendor=ESB_VENDOR_ID,
		.device=ESB_DEVICE_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static pci_driver esb_driver={
	.name="i6300esb",
	.id_table=esb_ids,
	.probe=esb_probe,
	.quiesce=esb_quiesce,
	.remove=esb_remove,
};

REGISTER_PCI_DRIVER(esb_driver);
