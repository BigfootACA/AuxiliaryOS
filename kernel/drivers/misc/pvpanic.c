/*
 * QEMU pvpanic PCI device, based on Linux drivers/misc/pvpanic.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define TAG "pvpanic"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/reboot.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>

#define PVPANIC_VENDOR_ID 0x1b36U
#define PVPANIC_DEVICE_ID 0x0011U
#define PVPANIC_PANICKED (1U<<0)
#define PVPANIC_CRASH_LOADED (1U<<1)
#define PVPANIC_SHUTDOWN (1U<<2)
#define PVPANIC_EVENTS (PVPANIC_PANICKED|PVPANIC_CRASH_LOADED|PVPANIC_SHUTDOWN)

typedef struct pvpanic_device pvpanic_device;
struct pvpanic_device{
	pci_dev*pci;
	uint8_t*base;
	uint8_t capability;
	uint8_t events;
	pvpanic_device*next;
};

static spinlock pvpanic_lock=spinlock_initiator;
static pvpanic_device*pvpanic_devices;

static void pvpanic_send_event(unsigned event){
	pvpanic_device*device;
	if(spinlock_trylock(&pvpanic_lock)!=0)return;
	for(device=pvpanic_devices;device;device=device->next)
		if(event&(device->capability&device->events))
			mmio_write8(device->base,(uint8_t)event);
	spinlock_unlock(&pvpanic_lock);
}

static void pvpanic_panic_notify(void*data,unsigned event){
	(void)data;
	pvpanic_send_event(event);
}

static void pvpanic_reboot_notify(kern_reboot_notify_data*data){
	if(data&&data->mode==REBOOT_POWER_OFF)
		pvpanic_send_event(PVPANIC_SHUTDOWN);
}

static void pvpanic_init(void){
	int r=kern_panic_notify_register(pvpanic_panic_notify,NULL);
	if(r&&r!=EEXIST)log_warn("pvpanic: panic notifier registration failed: %s",strerror(r));
	r=kern_reboot_notify_register(REBOOT_PRIO_EARLY,pvpanic_reboot_notify,NULL);
	if(r&&r!=EEXIST)log_warn("pvpanic: reboot notifier registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(pvpanic_init);

static int pvpanic_probe(pci_dev*pci,const struct pci_device_id*id){
	pvpanic_device*device;
	int r;
	(void)id;
	if(unlikely(!pci||pci_resource_len(pci,0)<1U))return ENODEV;
	if(unlikely(!(device=zalloc(sizeof(*device)))))return ENOMEM;
	device->pci=pci;
	if((r=pci_enable_device(pci))!=0)goto fail;
	if(!(device->base=pci_iomap(pci,0))){
		r=EFAULT;
		goto disable;
	}
	device->capability=mmio_read8(device->base)&PVPANIC_EVENTS;
	if(!device->capability){
		r=ENODEV;
		goto disable;
	}
	device->events=device->capability;
	spinlock_lock(&pvpanic_lock);
	device->next=pvpanic_devices;
	pvpanic_devices=device;
	spinlock_unlock(&pvpanic_lock);
	pci_set_drvdata(pci,device);
	log_info("%s: pvpanic events 0x%x",pci->name,device->capability);
	return 0;
disable:
	pci_disable_device(pci);
fail:
	free(device);
	return r;
}

static void pvpanic_remove(pci_dev*pci){
	pvpanic_device*device=pci_get_drvdata(pci),**at;
	if(!device)return;
	spinlock_lock(&pvpanic_lock);
	for(at=&pvpanic_devices;*at&&*at!=device;at=&(*at)->next);
	if(*at)*at=device->next;
	spinlock_unlock(&pvpanic_lock);
	pci_set_drvdata(pci,NULL);
	pci_disable_device(pci);
	free(device);
}

static const struct pci_device_id pvpanic_ids[]={
	{
		.vendor=PVPANIC_VENDOR_ID,
		.device=PVPANIC_DEVICE_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static pci_driver pvpanic_driver={
	.name="pvpanic-pci",
	.id_table=pvpanic_ids,
	.probe=pvpanic_probe,
	.remove=pvpanic_remove,
};

REGISTER_PCI_DRIVER(pvpanic_driver);
