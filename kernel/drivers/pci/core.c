/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI host, device and driver registration
 */

#define TAG "pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#ifdef CONFIG_MODULES
#include<stdio.h>
#endif
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include <kernel/pci/pwrctrl.h>
#include<kernel/soc/iommu.h>
#include"pci-internal.h"
#include<kernel/core/device-handoff.h>

static pci_host_bridge*hosts;
static pci_driver*drivers;
static pci_dev*devices;
static spinlock pci_lock=spinlock_initiator;

#ifdef CONFIG_MODULES
static void pci_modalias(pci_dev*dev,char*buffer,size_t size){
	snprintf(buffer,size,"pci:v%08Xd%08Xsv%08Xsd%08Xbc%02Xsc%02Xi%02X",dev->vendor,dev->device,
		dev->subsystem_vendor,dev->subsystem_device,(dev->class>>16)&255,(dev->class>>8)&255,dev->class&255);
}

int pci_modalias_snapshot(char*buffer,size_t stride,size_t capacity,size_t*count){
	if(!count||stride<100||(capacity&&!buffer))return EINVAL;
	spinlock_lock(&pci_lock);
	size_t total=0;
	for(pci_dev*dev=devices;dev;dev=dev->global_next)if(!dev->removed){
		if(total<capacity)pci_modalias(dev,buffer+total*stride,stride);
		total++;
	}
	spinlock_unlock(&pci_lock);
	*count=total;
	return total>capacity?ENOSPC:0;
}
#endif

int pci_handoff_snapshot(pci_dev**out,size_t capacity,size_t*count){
	if(!count||(capacity&&!out))return EINVAL;
	spinlock_lock(&pci_lock);
	size_t total=0;
	for(pci_dev*p=devices;p;p=p->global_next)if(!p->removed){
		if(total<capacity)out[total]=p;
		total++;
	}
	spinlock_unlock(&pci_lock);
	*count=total;
	return total>capacity?ENOSPC:0;
}

int pci_describe_roots(pci_root_description*roots,size_t capacity,size_t*count){
	if(!count||(capacity&&!roots))return EINVAL;
	spinlock_lock(&pci_lock);
	size_t total=0;
	for(pci_host_bridge*at=hosts;at;at=at->domain.next?at->domain.next->host:NULL){
		if(total<capacity){
			pci_root_description*root=&roots[total];
			memzero(root,sizeof(*root));
			root->segment=at->domain.number;
			root->bus_start=at->bus_start;
			root->bus_end=at->bus_end;
			root->ecam=at->ecam;
			root->window_count=MIN(at->window_count,(unsigned)PCI_MAX_WINDOWS);
			memcpy(root->windows,at->windows,root->window_count*sizeof(*root->windows));
			root->of_fdt=at->of_fdt;
			root->of_node=at->of_node;
		}
		total++;
	}
	spinlock_unlock(&pci_lock);
	*count=total;
	return total>capacity?ENOSPC:0;
}

bool pci_host_registration_pending(pci_host_bridge *host)
{
	pci_host_bridge *at;
	bool pending = false;

	spinlock_lock(&pci_lock);
	for (at = hosts; at; at = at->domain.next ? at->domain.next->host : NULL)
		if (at == host) {
			pending = at->registering;
			break;
		}
	spinlock_unlock(&pci_lock);
	return pending;
}

int pci_host_begin_endpoint_scan(pci_host_bridge *host)
{
	pci_host_bridge *at;
	int r = ENODEV;

	spinlock_lock(&pci_lock);
	for (at = hosts; at; at = at->domain.next ? at->domain.next->host : NULL) {
		if (at != host)
			continue;
		if (!host->registering)
			break;
		if (host->endpoint_scan_active || host->scan_users) {
			r = EBUSY;
		} else if (host->endpoint_scan_done) {
			r = EALREADY;
		} else {
			host->endpoint_scan_done = true;
			host->endpoint_scan_active = true;
			r = 0;
		}
		break;
	}
	spinlock_unlock(&pci_lock);
	return r;
}

void pci_host_end_endpoint_scan(pci_host_bridge *host)
{
	spinlock_lock(&pci_lock);
	host->endpoint_scan_active = false;
	spinlock_unlock(&pci_lock);
}

int pci_host_scan_enter(pci_host_bridge *host)
{
	int r = 0;

	if (!host)
		return EINVAL;
	spinlock_lock(&pci_lock);
	if (host->endpoint_scan_active)
		r = EBUSY;
	else if (host->scan_users == UINT_MAX)
		r = EOVERFLOW;
	else
		host->scan_users++;
	spinlock_unlock(&pci_lock);
	return r;
}

void pci_host_scan_exit(pci_host_bridge *host)
{
	spinlock_lock(&pci_lock);
	assert(host->scan_users);
	host->scan_users--;
	spinlock_unlock(&pci_lock);
}

static bool id_end(const struct pci_device_id*id){
	return !id->vendor&&!id->device&&!id->subvendor&&!id->subdevice&&
		!id->class&&!id->class_mask&&!id->driver_data;
}

const struct pci_device_id*pci_match_id(
	const struct pci_device_id*ids,const pci_dev*dev
){
	if(unlikely(!ids||!dev))return NULL;
	for(;!id_end(ids);ids++){
		if(ids->vendor!=PCI_ANY_ID&&ids->vendor!=dev->vendor)continue;
		if(ids->device!=PCI_ANY_ID&&ids->device!=dev->device)continue;
		if(ids->subvendor!=PCI_ANY_ID&&ids->subvendor!=dev->subsystem_vendor)continue;
		if(ids->subdevice!=PCI_ANY_ID&&ids->subdevice!=dev->subsystem_device)continue;
		if((dev->class&ids->class_mask)!=(ids->class&ids->class_mask))continue;
		return ids;
	}
	return NULL;
}

void pci_publish_device(pci_dev*dev){
	spinlock_lock(&pci_lock);
	dev->global_next=devices;
	devices=dev;
	spinlock_unlock(&pci_lock);
	(void)pci_ipcbus_device_add(dev);
}

void pci_unpublish_device(pci_dev*dev){
	pci_dev**at;
	if(unlikely(!dev))return;
	pci_ipcbus_device_remove(dev);
	spinlock_lock(&pci_lock);
	for(at=&devices;*at;at=&(*at)->global_next)if(*at==dev){
		*at=dev->global_next;
		break;
	}
	dev->global_next=NULL;
	pci_of_clear_function(dev);
	spinlock_unlock(&pci_lock);
}

int pci_of_function_node(pci_dev *dev, of_node *out, bool *available)
{
	int r;

	if (out)
		memzero(out, sizeof(*out));
	if (available)
		*available = false;
	if (!dev || !out || !available)
		return EINVAL;
	spinlock_lock(&pci_lock);
	if (dev->removed) {
		r = ENODEV;
	} else if (dev->function_of_state == PCI_FUNCTION_OF_ABSENT) {
		r = ENOENT;
	} else if (dev->function_of_state == PCI_FUNCTION_OF_INVALID) {
		r = dev->function_of_error ? dev->function_of_error : EINVAL;
	} else if ((dev->function_of_state != PCI_FUNCTION_OF_AVAILABLE &&
		    dev->function_of_state != PCI_FUNCTION_OF_UNAVAILABLE) ||
		   !dev->function_of_fdt || dev->function_of_node < 0) {
		r = EINVAL;
	} else {
		out->fdt = &dev->function_of_fdt;
		out->node = dev->function_of_node;
		*available = dev->function_of_state == PCI_FUNCTION_OF_AVAILABLE;
		r = 0;
	}
	spinlock_unlock(&pci_lock);
	return r;
}

int pci_iommu_attach_device(pci_dev*dev){
	of_node binding;
	bool available;
	int r;
	if(!dev||!dev->dev)return EINVAL;
	r=pci_of_function_node(dev,&binding,&available);
	if(r==ENOENT)return iommu_attach_device(dev->dev);
	if(r)return r;
	if(!available)return ENODEV;
	return iommu_attach_device_from_node(dev->dev,&binding);
}

pci_dev*pci_get_device(uint16_t vendor,uint16_t device,pci_dev*from){
	pci_dev*dev;
	spinlock_lock(&pci_lock);
	dev=from?from->global_next:devices;
	for(;dev;dev=dev->global_next){
		if(vendor!=PCI_ANY_ID&&vendor!=dev->vendor)continue;
		if(device!=PCI_ANY_ID&&device!=dev->device)continue;
		break;
	}
	spinlock_unlock(&pci_lock);
	return dev;
}

/* The caller holds pci_lock. Anonymous functions still inherit bridge policy. */
static int pci_of_binding_error(pci_dev *dev)
{
	pci_host_bridge *host;
	pci_dev *at;
	unsigned int depth = 0;

	for (at = dev; at; at = at->bus->self) {
		if (at->removed || at->function_of_state == PCI_FUNCTION_OF_UNAVAILABLE)
			return ENODEV;
		if (at->function_of_state == PCI_FUNCTION_OF_INVALID)
			return at->function_of_error ? at->function_of_error : EINVAL;
		if (!at->bus || !at->bus->parent)
			break;
		if (++depth >= 256 || !at->bus->self ||
		    at->bus->self->bus != at->bus->parent)
			return EINVAL;
	}
	if (!dev->bus || !dev->bus->domain || !dev->bus->domain->host)
		return 0;
	host = dev->bus->domain->host;
	if (!host->of_fdt)
		return 0;
	if (host->of_node < 0 || fdt_check_header(host->of_fdt) ||
	    !fdt_get_name(host->of_fdt, host->of_node, NULL) || !dev->dev ||
	    of_node_get_fdt(&dev->dev->of) != host->of_fdt ||
	    dev->dev->of.node != host->of_node || !dev->dev->dma_requester_valid ||
	    dev->dev->dma_requester_id !=
		(((uint32_t)dev->bus->number << 8) | dev->devfn))
		return EINVAL;
	return 0;
}

static int pci_probe_driver(pci_dev*dev,pci_driver*drv,bool report){
	const struct pci_device_id*id;
	bool attached;
	int detach,r;
	spinlock_lock(&pci_lock);
	if (!dev || dev->removed) {
		spinlock_unlock(&pci_lock);
		return ENODEV;
	}
	if (dev->bus && dev->bus->domain && dev->bus->domain->host &&
	    dev->bus->domain->host->registering) {
		spinlock_unlock(&pci_lock);
		return EPROBE_DEFER;
	}
	r = pci_of_binding_error(dev);
	if (r) {
		spinlock_unlock(&pci_lock);
		return r;
	}
	spinlock_unlock(&pci_lock);
	if(!(id=pci_match_id(drv->id_table,dev)))return ENOENT;
#ifdef CONFIG_MODULES
	if(!module_get(drv->module))return EBUSY;
#endif
	attached=dev->dev&&iommu_device_is_attached(dev->dev);
	if(dev->dev&&(r=pci_iommu_attach_device(dev))!=0){
		if(report&&r!=EPROBE_DEFER)
			log_warn("%s: endpoint IOMMU attach failed: %s",dev->name,strerror(r));
#ifdef CONFIG_MODULES
		module_put(drv->module);
#endif
		return r;
	}
	dev->driver=drv,dev->id=id;
	if(drv->probe&&(r=drv->probe(dev,id))!=0){
		if(report){
			if(r==ENODEV)
				log_debug("%s: probe declined by %s",dev->name,drv->name);
			else log_warn("%s: probe by %s failed: %s",dev->name,drv->name,strerror(r));
		}
		if(dev->dev&&dma_device_has_mappings(dev->dev)){
			if(report)log_warn(
				"%s: failed probe by %s retained for persistent DMA ownership",
				dev->name,drv->name);
			return 0;
		}
		if (dev->msi_checked && dev->irq_mode) {
			if (report)
				log_warn("%s: failed probe by %s retains MSI ownership",
					 dev->name, drv->name);
			return 0;
		}
		if(dev->dev&&!attached&&(detach=iommu_detach_device(dev->dev))!=0){
			if(report)log_warn(
				"%s: failed probe by %s retained after IOMMU detach failed: %s",
				dev->name,drv->name,strerror(detach));
			return 0;
		}
		dev->driver=NULL,dev->id=NULL;
#ifdef CONFIG_MODULES
		module_put(drv->module);
#endif
		return r;
	}
	if(report)log_info("%s: bound to %s",dev->name,drv->name);
	return 0;
}

static void pci_bind_device_impl(pci_dev*dev){
	pci_driver*drv;
	int r;
	if (unlikely(!dev || dev->removed || dev->driver))
		return;
#ifdef CONFIG_MODULES
	spinlock_lock(&pci_lock);
	drv=drivers;
	while(drv&&!module_get(drv->module))drv=drv->next;
	spinlock_unlock(&pci_lock);
	bool matched=false;
	while(drv){
		r=pci_probe_driver(dev,drv,true);
		matched=r==0||r==EPROBE_DEFER;
		spinlock_lock(&pci_lock);
		pci_driver*next=matched?NULL:drv->next;
		while(next&&!module_get(next->module))next=next->next;
		spinlock_unlock(&pci_lock);
		module_put(drv->module);
		drv=next;
	}
	if(!matched){
		char alias[128];
		pci_modalias(dev,alias,sizeof(alias));
		module_alias_notify(alias);
	}
#else
	for(drv=drivers;drv;drv=drv->next){
		r=pci_probe_driver(dev,drv,true);
		if(r==0)return;
		if(r==ENOENT||r==ENODEV)continue;
		if(r==EPROBE_DEFER)return;
	}
#endif
}

void pci_bind_device(pci_dev*dev){
	if(device_handoff_mutation_begin())return;
	pci_bind_device_impl(dev);
	pci_ipcbus_device_changed(dev);
	device_handoff_mutation_end();
}

static void pci_bind_all_impl(pci_driver*only){
	pci_dev*dev;
	for(dev=devices;dev;dev=dev->global_next){
		if(dev->driver)continue;
		if(!only)pci_bind_device(dev);
		else (void)pci_probe_driver(dev,only,true);
	}
}

void pci_bind_all(pci_driver*only){
	if(device_handoff_mutation_begin())return;
	pci_bind_all_impl(only);
	device_handoff_mutation_end();
}

void pci_retry_deferred_devices(void){
	pci_bind_all(NULL);
}

static int pci_register_driver_impl(pci_driver*driver){
	pci_driver*d;
	if(unlikely(!driver||!driver->name||!driver->id_table))RET(EINVAL);
	spinlock_lock(&pci_lock);
	for(d=drivers;d;d=d->next)if(d==driver||strcmp(d->name,driver->name)==0){
		spinlock_unlock(&pci_lock);
		RET(EEXIST);
	}
	driver->next=drivers,drivers=driver;
	spinlock_unlock(&pci_lock);
	pci_bind_all(driver);
	return 0;
}

int pci_register_driver(pci_driver*driver){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=pci_register_driver_impl(driver);
	device_handoff_mutation_end();
	return error;
}

int pci_quiesce_bound_device(pci_dev*dev){
	int r;
	if(unlikely(!dev))return EINVAL;
	if(dev->driver&&dev->driver->quiesce&&(r=dev->driver->quiesce(dev))!=0)return r;
	/* No endpoint may reach its infallible remove callback while tracked DMA
	* objects still refer to it, including drivers without quiesce support. */
	if(dev->dev&&dma_device_has_mappings(dev->dev))return EBUSY;
	if (dev->msi_checked) {
		r = pci_free_irq_vectors_checked(dev);
		if (r)
			return r;
	}
	return 0;
}

void pci_release_bound_device(pci_dev*dev){
	pci_driver*driver;
	if(unlikely(!dev||!(driver=dev->driver)))return;
	if(driver->remove)driver->remove(dev);
	dev->driver=NULL,dev->id=NULL;
	pci_ipcbus_device_changed(dev);
#ifdef CONFIG_MODULES
	module_put(driver->module);
#endif
}

static int pci_try_unregister_driver_impl(pci_driver*driver){
	pci_driver**at;
	pci_dev*dev;
	int r,rollback=0;
	if(unlikely(!driver))return EINVAL;
	spinlock_lock(&pci_lock);
	for(at=&drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&pci_lock);
		return ENOENT;
	}
	spinlock_unlock(&pci_lock);
	for(dev=devices;dev;dev=dev->global_next)if(dev->driver==driver)
		if((r=pci_quiesce_bound_device(dev))!=0)return r;
	for(dev=devices;dev;dev=dev->global_next)if(dev->driver==driver)
		dev->cleanup_iommu_attached=dev->dev&&
			iommu_device_is_attached(dev->dev);
	for(dev=devices;dev;dev=dev->global_next)if(
	dev->driver==driver&&dev->cleanup_iommu_attached&&
	(r=iommu_detach_device(dev->dev))!=0)goto reattach;
	for(dev=devices;dev;dev=dev->global_next)if(dev->driver==driver)
		dev->cleanup_iommu_attached=false;
	for(dev=devices;dev;dev=dev->global_next)if(dev->driver==driver)
		pci_release_bound_device(dev);
	spinlock_lock(&pci_lock);
	for(at=&drivers;*at;at=&(*at)->next)if(*at==driver){
		*at=driver->next;
		break;
	}
	driver->next=NULL;
	spinlock_unlock(&pci_lock);
	return 0;
	reattach:
	for(dev=devices;dev;dev=dev->global_next)if(dev->driver==driver){
		int restore;
		if(dev->cleanup_iommu_attached&&dev->dev&&!iommu_device_is_attached(dev->dev)&&(restore=pci_iommu_attach_device(dev))!=0){
			if(!rollback)rollback=restore;
			log_error("%s: failed to restore endpoint IOMMU attachment: %s",dev->name,strerror(restore));
		}
		dev->cleanup_iommu_attached=false;
	}
	return rollback?:r;
}

int pci_try_unregister_driver(pci_driver*driver){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=pci_try_unregister_driver_impl(driver);
	device_handoff_mutation_end();
	return error;
}

void pci_unregister_driver(pci_driver*driver){
	int r;
	if(unlikely(!driver))return;
	if((r=pci_try_unregister_driver(driver))!=0)
		log_error("driver %s could not be unregistered: %s",driver->name?:"<unnamed>",strerror(r));
}

static void unlink_host(pci_host_bridge*host){
	pci_host_bridge*at,*prev=NULL;
	spinlock_lock(&pci_lock);
	for(at=hosts;at;at=at->domain.next?at->domain.next->host:NULL){
		if(at!=host){
			prev=at;
			continue;
		}
		if(prev)prev->domain.next=host->domain.next;
		else hosts=host->domain.next?host->domain.next->host:NULL;
		break;
	}
	host->domain.next=NULL;
	host->registering = false;
	spinlock_unlock(&pci_lock);
}

static int pci_unregister_host_bridge_impl(pci_host_bridge*host){
	pci_host_bridge*at;
	bool found=false;
	int r;
	if(unlikely(!host))return EINVAL;
	spinlock_lock(&pci_lock);
	for(at=hosts;at;at=at->domain.next?at->domain.next->host:NULL)
		if(at==host){
			found=true;
			break;
		}
	spinlock_unlock(&pci_lock);
	if(!found)return ENOENT;
	if((r=pci_scan_cleanup(host))!=0)return r;
	unlink_host(host);
	return 0;
}

int pci_unregister_host_bridge(pci_host_bridge*host){
	int error = pci_host_scan_enter(host);

	if (error)
		return error;
	error = device_handoff_mutation_begin();
	if (!error) {
		error = pci_unregister_host_bridge_impl(host);
		device_handoff_mutation_end();
	}
	pci_host_scan_exit(host);
	return error;
}

static int pci_register_host_bridge_impl(pci_host_bridge*host){
	pci_host_bridge*h;
	int r;
	if(unlikely(!host||!host->ops.read||!host->ops.write||host->bus_start>host->bus_end))RET(EINVAL);
	r = pci_pwrctrl_check_ready(host);
	if (r)
		return r;
	host->domain.host=host;
	spinlock_lock(&pci_lock);
	for(h=hosts;h;h=h->domain.next?h->domain.next->host:NULL)
		if(h->domain.number==host->domain.number){
			spinlock_unlock(&pci_lock);
			RET(EEXIST);
		}
	host->endpoint_scan_done = false;
	host->endpoint_scan_active = false;
	host->registering = true;
	host->domain.next=hosts?&hosts->domain:NULL;
	hosts=host;
	spinlock_unlock(&pci_lock);
	r = pci_scan_host(host);
	if (!r)
		r = pci_route_test(host);
	if (!r)
		r = pci_scan_late_endpoints(host);
	if (unlikely(r)) {
		int cleanup=pci_scan_cleanup(host);
		if(cleanup)return cleanup;
		unlink_host(host);
		return r;
	}
	if((r=pci_assign_resources(host))!=0)
		log_warn("domain %u has unassigned resources: %s",host->domain.number,strerror(r));
	if(!host->preserve_config)pci_program_bridges(host);
	spinlock_lock(&pci_lock);
	host->registering = false;
	spinlock_unlock(&pci_lock);
	pci_bind_all(NULL);
	device_probe_subtree(host->dev);
	log_info("PCI domain %u: buses %u-%u, %u functions",host->domain.number,host->bus_start,host->bus_end,host->device_count);
	return 0;
}

int pci_register_host_bridge(pci_host_bridge*host){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=pci_register_host_bridge_impl(host);
	device_handoff_mutation_end();
	return error;
}

void pci_set_drvdata(pci_dev*dev,void*data){
	if(dev)dev->driver_data=data;
}
void*pci_get_drvdata(const pci_dev*dev){
	return dev?dev->driver_data:NULL;
}
struct device*pci_dma_device(const pci_dev*dev){
	return dev?dev->dev:NULL;
}
