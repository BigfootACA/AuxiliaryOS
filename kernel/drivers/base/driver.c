/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel driver base functions
 *
 */

#define TAG "driver"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<libfdt.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<hashmap.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/iommu.h>
#include<kernel/power/power_domain.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/device-snapshot.h>
#include<kernel/interaction/display/display-core.h>
#include<kernel/tty/tty-stream.h>
#include<platform.h>
#include<kernel/core/device-handoff.h>
#include<kernel/time/timer.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/tty/serdev.h>
#include<kernel/tty/tty.h>
#include"bus-private.h"
#include"pm-private.h"

typedef struct driver_match_index{
	list node;
	const char*compatible;
	const driver*driver;
	of_match*match;
	size_t order;
}driver_match_index;

typedef struct driver_scan_node{
	list node;
	device*dev;
	of_node of;
	uint64_t hash;
}driver_scan_node;

typedef struct driver_scan_index{
	hashmap nodes;
	bool fallback;
}driver_scan_index;

#define DRIVER_NODE_INDEX_BUCKETS 256U

static hashmap driver_matches=hashmap_initiator;
static const driver unbound_driver={.id="unbound",.name="Unmatched device",.type=DRIVER_NONE,.features.describe_only=true};
static bool driver_matches_tried=false;
static char trace_probe_driver[64];
static char trace_probe_after_driver[64];
static bool trace_probe_started;
#ifdef CONFIG_FULL_SELFTEST
static unsigned driver_scan_test_failure;
#endif

static bool driver_scan_index_add(driver_scan_index*index,device*dev){
	driver_scan_node*entry;
	if(!index||!dev||!dev->driver||!of_node_get_fdt(&dev->of)||dev->of.node<0)
		return true;
#ifdef CONFIG_FULL_SELFTEST
	if(driver_scan_test_failure==DRIVER_SCAN_FAIL_ADD){
		return false;
	}
#endif
	if(!index->nodes.buckets||!(entry=zalloc(sizeof(*entry))))return false;
	entry->dev=dev;
	entry->of=dev->of;
	entry->hash=of_node_hash(&entry->of);
	hashmap_add(&index->nodes,&entry->node,entry->hash);
	return true;
}

static device*driver_scan_find(driver_scan_index*index,of_node*of){
	device*placeholder=NULL;
	if(!index->nodes.buckets)return device_find_by_of_node(of);
	uint64_t hash=of_node_hash(of);
	for(list*l=hashmap_bucket(&index->nodes,hash);l;l=list_next(l)){
		container_val(entry,l,driver_scan_node,node);
		if(!of_node_equal(&entry->of,of))continue;
		if(!entry->dev->bus_unmatched)return entry->dev;
		if(!placeholder)placeholder=entry->dev;
	}
	if(index->fallback)return device_find_by_of_node(of);
	return placeholder;
}

static void driver_scan_index_init(driver_scan_index*index){
	device_snapshot*snapshot;
	size_t count;
	if(!index)return;
	index->nodes=hashmap_initiator;
	index->fallback=true;
	if(hashmap_init(&index->nodes,DRIVER_NODE_INDEX_BUCKETS)!=0)return;
#ifdef CONFIG_FULL_SELFTEST
	if(driver_scan_test_failure==DRIVER_SCAN_FAIL_SNAPSHOT){
		driver_scan_test_failure=0;
		return;
	}
#endif
	if(!(snapshot=device_snapshot_take()))return;
	index->fallback=false;
	count=device_snapshot_count(snapshot);
	for(size_t i=0;i<count;i++)
		if(!driver_scan_index_add(index,device_snapshot_at(snapshot,i)))
			index->fallback=true;
	device_snapshot_release(snapshot);
}

static void driver_scan_index_free(driver_scan_index*index){
	if(!index||!index->nodes.buckets)return;
	for(size_t i=0;i<index->nodes.nbuckets;i++){
		while(index->nodes.buckets[i]){
			container_val(entry,index->nodes.buckets[i],driver_scan_node,node);
			hashmap_del(&index->nodes,&entry->node,entry->hash);
			free(entry);
		}
	}
	hashmap_free(&index->nodes);
}

#ifdef CONFIG_FULL_SELFTEST
void driver_scan_test_fail(unsigned stage){
	driver_scan_test_failure=stage;
}

void driver_scan_test_resume(void){
	driver_scan_test_failure=0;
}

device*driver_scan_test_find(fdt tree,int offset){
	driver_scan_index index;
	device*found;
	of_node of={.fdt=&tree,.node=offset};
	driver_scan_index_init(&index);
	found=driver_scan_find(&index,&of);
	driver_scan_index_free(&index);
	return found;
}
#endif

REGISTER_CMDLINE(device_trace_probe){
	.key="device.trace_probe=",.type=cmd_cb_str,
	.target.ptr=trace_probe_driver,.val_len=sizeof(trace_probe_driver),
};

REGISTER_CMDLINE(device_trace_probe_after){
	.key="device.trace_probe_after=",.type=cmd_cb_str,
	.target.ptr=trace_probe_after_driver,.val_len=sizeof(trace_probe_after_driver),
};

static bool trace_probe(device*dev){
	if(!dev||!dev->driver||!dev->driver->id[0])return false;
	if(trace_probe_after_driver[0]&&strstr(dev->driver->id,trace_probe_after_driver))
		__atomic_store_n(&trace_probe_started,true,__ATOMIC_RELEASE);
	return __atomic_load_n(&trace_probe_started,__ATOMIC_ACQUIRE)||
		(trace_probe_driver[0]&&strstr(dev->driver->id,trace_probe_driver));
}

void device_trace_probe(device*dev,const char*step){
	if(step&&trace_probe(dev))dev_debug(dev,"probe stage: %s",step);
}

bool device_trace_probe_enabled(device*dev){
	return trace_probe(dev);
}

void device_trace_probe_printf(device*dev,const char*fmt,...){
	va_list arguments;
	if(!fmt||!trace_probe(dev))return;
	va_start(arguments,fmt);
	dev_vprintf(dev,LOG_DEBUG,fmt,arguments);
	va_end(arguments);
}

void device_trace_probe_printf(device*dev,const char*fmt,...){
	va_list arguments;
	if(!fmt||!trace_probe(dev))return;
	va_start(arguments,fmt);
	dev_vprintf(dev,LOG_INFO,fmt,arguments);
	va_end(arguments);
}

void device_defer_supplier(device*dev,const of_node*node,const char*reason){
	if(!dev)return;
	spinlock_lock(&dev->lock);
	if(dev->probe_running){
		dev->defer_node=node?*node:(of_node){0};
		dev->defer_reason=reason;
	}
	spinlock_unlock(&dev->lock);
}

static void probe_step(device*dev,const char*step){
	spinlock_lock(&dev->lock);
	dev->probe_step=step;
	spinlock_unlock(&dev->lock);
	device_trace_probe(dev,step);
}

static void driver_match_index_clear(void){
	list*l,*next;
	if(driver_matches.buckets)for(size_t i=0;i<driver_matches.nbuckets;i++){
		l=driver_matches.buckets[i];
		while(l){
			next=list_next(l);
			free(container_of(l,driver_match_index,node));
			l=next;
		}
	}
	hashmap_free(&driver_matches);
}

static bool driver_match_index_build(void){
	driver_match_index*entry;
	size_t count=0,order=0;
	driver*drv;
	of_match*match;
	if(driver_matches_tried)return driver_matches.buckets!=NULL;
	driver_matches_tried=true;
	FOREACH_INITDATA(INITDATA_DRIVER,item){
		if(!(drv=item.data->value)||!drv->of||drv->features.describe_only)continue;
		for(match=drv->of;match->compatible;match++)count++;
	}
	if(!count||hashmap_init(&driver_matches,count*2U)!=0)return false;
	FOREACH_INITDATA(INITDATA_DRIVER,item){
		if(!(drv=item.data->value)||!drv->of||drv->features.describe_only)continue;
		for(match=drv->of;match->compatible;match++,order++){
			if(!(entry=zalloc(sizeof(*entry)))){
				driver_match_index_clear();
				return false;
			}
			entry->compatible=match->compatible;
			entry->driver=drv;
			entry->match=match;
			entry->order=order;
			hashmap_add(&driver_matches,&entry->node,hash_string(entry->compatible));
		}
	}
	return true;
}

static const driver*driver_find_by_compatible_linear(const char*comp,int len,of_match**result){
	size_t i;
	of_match*match;
	driver*drv;
	FOREACH_INITDATA(INITDATA_DRIVER,item){
		if(!(drv=item.data->value)||!drv->of||drv->features.describe_only)continue;
		for(i=0;(match=&drv->of[i])->compatible;i++){
			if(strlen(match->compatible)!=(size_t)len)continue;
			if(strncmp(match->compatible,comp,(size_t)len)!=0)continue;
			if(result)*result=match;
			return drv;
		}
	}
	return NULL;
}

static void scan_described(driver_scan_index*index,device*parent,of_node*node);

static void scan_driver(driver_scan_index*index,device*parent,of_node*node){
	of_node child;
	device*dev=NULL;
	of_match*match=NULL;
	const driver*drv=NULL;
	if(!parent)parent=drv_system;
	if(!of_is_enabled(node))return;
	if((dev=driver_scan_find(index,node))){if(!dev->bus_unmatched)parent=dev;}
	else if((drv=driver_find_by_of_node(node,&match))||of_get_property(node,"compatible",NULL)){
		bool unmatched=!drv;
		if(unmatched)drv=&unbound_driver;
		if(unlikely(!(dev=device_create_by_driver(drv))))
			EDONE(log_warn("create device failed: %s",strerr));
		dev->bus_unmatched=dev->bus_unbound=unmatched;
		node->match=match;
		if(unlikely(device_fill_of_node(dev,node)!=0)){
			int error=errno;
			device_mem_free_all(dev);
			free(dev->data);
			free(dev);
			EDONE(log_warn("fill of node failed: %s",strerror(error)));
		}
		if(unlikely(device_register(parent,dev)!=0))
			EDONE(log_warn("register device %s failed: %s",dev->id,strerr));
		if(!driver_scan_index_add(index,dev))index->fallback=true;
		if(!unmatched)parent=dev;
	}
	for(int r=of_get_next_child(node,NULL,&child);!r;
		r=of_get_next_child(node,&child,&child))
		scan_driver(index,parent,&child);
	scan_described(index,parent,node);
	done:;
}

/* Described children (machine-description section 4.4) follow the live ones, with the same parent. */
static void scan_described(driver_scan_index*index,device*parent,of_node*node){
	for(int bus=0;bus<MACHINE_DESCRIPTION_BUS_COUNT;bus++){
		of_node described[4];
		int count=machine_description_children(node,bus,described,4);
		for(int i=0;i<count&&i<4;i++)scan_driver(index,parent,&described[i]);
	}
}

#ifdef CONFIG_FULL_SELFTEST
int driver_scan_test_node(of_node*node,device**created,int max){
	driver_scan_index index;
	int count=0;
	if(!node)return 0;
	/*
	 * The production scan of one node, as driver_scan_all() runs it for every
	 * node: an existing device of node becomes the parent of what is created
	 * below it, live children first, then described children.
	 */
	driver_scan_index_init(&index);
	scan_driver(&index,drv_system,node);
	for(int bus=0;bus<MACHINE_DESCRIPTION_BUS_COUNT;bus++){
		of_node described[4];
		int n=machine_description_children(node,bus,described,4);
		for(int i=0;i<n&&i<4;i++){
			device*dev=driver_scan_find(&index,&described[i]);
			if(dev&&created&&count<max)created[count]=dev;
			if(dev)count++;
		}
	}
	driver_scan_index_free(&index);
	return count;
}
#endif

void driver_scan_all(void){
	driver_scan_index index;
	of_node root;
	if(of_get_root(&root))return;
	driver_scan_index_init(&index);
	scan_driver(&index,drv_system,&root);
	driver_scan_index_free(&index);
}

const driver*driver_find_by_id(const char*id){
	driver*driver;
	if(unlikely(!id||!*id))return NULL;
	FOREACH_INITDATA(INITDATA_DRIVER,l){
		if(unlikely(!(driver=l.data->value)))continue;
		if(strcmp(driver->id,id)!=0)continue;
		return driver;
	}
	return NULL;
}

const driver*driver_find_by_compatible(const char*comp,int len,of_match**match){
	driver_match_index*best=NULL;
	list*l;
	if(unlikely(!comp||len<=0))return NULL;
	if(!driver_match_index_build())return driver_find_by_compatible_linear(comp,len,match);
	for(l=hashmap_bucket(&driver_matches,hash_bytes(comp,(size_t)len));l;l=list_next(l)){
		container_val(entry,l,driver_match_index,node);
		if(strlen(entry->compatible)!=(size_t)len)continue;
		if(strncmp(entry->compatible,comp,(size_t)len)!=0)continue;
		if(!best||entry->order<best->order)best=entry;
	}
	if(!best)return NULL;
	if(match)*match=best->match;
	return best->driver;
}

const driver*driver_find_by_acpi_id(const char*hid,of_match**match){
	if(!hid||!hid[0])return NULL;
	FOREACH_INITDATA(INITDATA_DRIVER,item){
		const driver*driver=item.data->value;
		if(!driver||driver->features.describe_only||!driver->acpi_ids)continue;
		for(const acpi_device_id*id=driver->acpi_ids;id->hid;id++){
			if(strcmp(id->hid,hid))continue;
			if(match)*match=id->match;
			return driver;
		}
	}
	return NULL;
}

const driver*driver_find_by_node(fdt fdt,int off,of_match**match){
	of_node node={.fdt=&fdt,.node=off};
	return driver_find_by_of_node(&node,match);
}

const driver*driver_find_by_of_node(of_node*node,of_match**match){
	int i,r,cnt;
	const char*comp;
	const driver*driver;
	of_match*found;
	if(!of_is_enabled(node))return NULL;
	r=of_count_string(node,"compatible");
	if(unlikely(r<=0))return NULL;
	for(i=0,cnt=r;i<cnt;i++){
		if(!(comp=of_property_string(
			node,"compatible",i,&r
		))||r<=0)continue;
		found=NULL;
		driver=driver_find_by_compatible(comp,r,&found);
		if(driver&&(!driver->of_check||driver->of_check(of_node_get_fdt(node),of_node_legacy_offset(node),found))){
			if(match)*match=found;
			return driver;
		}
	}
	return NULL;
}

static int driver_detach_resources(device *dev)
{
	int r;

	r = iommu_detach_device(dev);
	if (!r)
		r = power_domain_detach_all(dev);
	if (r) {
		dev->remove_pending = true;
		dev->remove_detach_only = true;
	}
	return r;
}

/*
 * A parent whose probe failed is not deferred on: no pass retries it, so
 * the child would wait forever. The child stays stopped and the parent
 * probes it again once it starts; both sides decide under the parent's
 * lock. Gives true when dev is held so; started says whether the parent runs.
 */
static bool hold_on_failed_parent(device*dev,bool*started){
	bool held=false;
	if(started)*started=false;
	if(!dev->parent)return false;
	spinlock_lock(&dev->parent->lock);
	if(dev->parent->status==DEVICE_FAILED&&!dev->parent->absent){
		dev->status=DEVICE_STOPPED;
		dev->parent_failed=true;
		dev->parent->children_held=true;
		held=true;
	}
	if(started)*started=dev->parent->status==DEVICE_STARTED;
	spinlock_unlock(&dev->parent->lock);
	return held;
}

static int driver_call_probe_unlocked(device*dev,bool*admitted){
	int r=0;
	of_node parent;
	device*provider;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	dev_verbose(dev,"probe begin (%s)",dev->driver->id);
	if(unlikely(dev->unregistering))RET(ENODEV);
	if(unlikely(dev->remove_pending))RET(EBUSY);
	switch(dev->status){
		case DEVICE_PROBING:
		case DEVICE_REMOVING:
			RET(EBUSY);
		case DEVICE_STARTED:
			RET(EALREADY);
		case DEVICE_DEFERRED:
			dev_verbose(dev,"try re-probe failed device");
		default:;
	}
	dev->remove_detach_only = false;
	if(dev->parent&&dev->parent->status!=DEVICE_STARTED){
		/* A parent the driver found absent takes its whole subtree with it:
		 * there is no hardware below it to wait for. */
		if(dev->parent->absent){
			dev->absent=true;
			dev->status=DEVICE_FAILED;
			RET(ENODEV);
		}
		/* nor a failed one (see hold_on_failed_parent()); one coming up defers */
		bool started;
		if(hold_on_failed_parent(dev,&started))RET(ENODEV);
		if(!started){
			device_defer_supplier(dev,&dev->parent->of,"parent");
			RET(EPROBE_DEFER);
		}
	}
	if(dev->parent){
		spinlock_lock(&dev->parent->lock);
		dev->parent_failed=false;
		spinlock_unlock(&dev->parent->lock);
	}
	probe_step(dev,"probe-check");
	if (dev->driver->probe_check) {
		r = dev->driver->probe_check(dev);
		if (r)
			return r;
	}
	*admitted=true;
	probe_step(dev,"interrupt-parent");
	if(dev->driver->features.irq){
		/* ACPI GSIs are dispatched by the primary controller rather than a
		 * device-tree interrupt-parent link. */
		if(dev->acpi){
			if(!irq_is_ready())RET(EPROBE_DEFER);
			goto irq_ready;
		}
		/* IRQ consumers must not register against an uninitialised domain.
		 * Resolve the DT parent to a device so probe order follows the actual
		 * hardware topology rather than the FDT traversal order. */
		r=of_irq_get_parent(&dev->of,&parent);
		if(unlikely(r!=0))RET(r==ENOENT?ENODEV:r);
		provider=device_find_owner_by_of_node(&parent);
		if(unlikely(!provider||!provider->driver||provider->driver->type!=DRIVER_INTC||provider->status!=DEVICE_STARTED||!irq_is_ready())){
			device_defer_supplier(dev,&parent,"interrupt-parent");
			RET(EPROBE_DEFER);
		}
	}
irq_ready:
	dev_verbose(dev,"probe irq prerequisites ready");
	probe_step(dev,"clock-defaults");
	if((r=clk_set_defaults(dev,false))!=0){
		if(dev->features.early&&r==EPROBE_DEFER){
			dev->clocks_deferred=true;
			dev_debug(dev,"clock defaults deferred, keeping firmware state");
		}else{
			dev->status=r==EPROBE_DEFER?DEVICE_DEFERRED:DEVICE_FAILED;
			return r;
		}
	}else{
		dev->clocks_deferred=false;
	}
	dev_verbose(dev,"probe clock defaults ready");
	device_retranslate_locked(dev);
	dev_verbose(dev,"probe resources translated");
	probe_step(dev,"power-domains");
	if(!dev->driver->features.manual_power&&(r=power_domain_attach_all(dev))!=0){
		/* Boot consoles run before domain providers exist; firmware keeps them on. */
		if (dev->features.early && !dev->remove_pending && r == EPROBE_DEFER) {
			dev->domains_deferred = true;
			dev_debug(dev, "power domains not registered yet, firmware keeps them on until they are");
		} else if (dev->features.early && !dev->remove_pending) {
			dev_warn(dev, "power domains unavailable, keeping firmware state: %s", strerror(r));
		} else {
			if (dev->remove_pending)
				dev->remove_detach_only = true;
			dev->status = !dev->remove_pending && r == EPROBE_DEFER ?
				DEVICE_DEFERRED : DEVICE_FAILED;
			return r;
		}
	}
	dev_verbose(dev,"probe power domains ready");
	probe_step(dev,"iommu");
	if((r=iommu_attach_device(dev))!=0){
		int cleanup = power_domain_detach_all(dev);

		if (cleanup) {
			dev->remove_pending = true;
			dev->remove_detach_only = true;
			r = cleanup;
		}
		dev->status = !dev->remove_pending && r == EPROBE_DEFER ?
			DEVICE_DEFERRED : DEVICE_FAILED;
		return r;
	}
	dev_verbose(dev,"probe iommu ready");
	dev->status=DEVICE_PROBING;
	probe_step(dev,"driver-probe");
	dev_verbose(dev,"probe callback begin");
	if(likely(dev->driver->probe))
		r=dev->driver->probe(dev);
	dev_verbose(dev,"probe callback returned %d",r);
	if(trace_probe(dev))dev_debug(dev,"probe callback result: %d",r);
	if(unlikely(r&&dev->remove_pending)){
		/* The probe callback could not roll back all published or active
		 * resources.  Keep its IOMMU and power-domain attachments until the
		 * retryable remove callback has released that ownership. */
		dev->status=DEVICE_FAILED;
		dev_warn(dev,"probe of %s (%s) failed with retained ownership: %s",dev->id,dev->driver->id,strerror(r<0?-r:r));
		goto done;
	}
	if(likely(r==0)){
		dev->status=DEVICE_STARTED;
		dev->remove_pending=false;
		device_trace_probe(dev,"boot-handoff");
		power_domain_boot_handoff_complete(dev);
	}
	else if(r==EPROBE_DEFER){
		device_trace_probe(dev,"detach-resources");
		int detach = driver_detach_resources(dev);
		if(unlikely(detach!=0)){
			dev->status=DEVICE_FAILED;
			dev->remove_pending=true;
			dev_warn(dev,"probe of %s (%s) deferred with retained ownership: %s",dev->id,dev->driver->id,strerror(detach));
			r=detach;
			goto done;
		}
		dev->status=DEVICE_DEFERRED;
	}
	else{
		int probe_error=r;
		device_trace_probe(dev,"detach-resources");
		int detach = driver_detach_resources(dev);
		if(unlikely(detach!=0)){
			dev->status=DEVICE_FAILED;
			dev->remove_pending=true;
			dev_warn(
				dev,"probe of %s (%s) failed: %s; ownership retained: %s",
				dev->id,dev->driver->id,strerror(probe_error),strerror(detach)
			);
			r=detach;
			goto done;
		}
		dev->status=DEVICE_FAILED;
		/* As Linux, ENODEV is a driver's verdict that the hardware is not fitted, not a failure. */
		dev->absent=r==ENODEV;
		if(dev->absent)dev_dbg(dev,"%s is not present",dev->id);
		else dev_warn(
			dev,"probe of %s (%s) failed: %s",
			dev->id,dev->driver->id,strerror(r)
		);
	}
	done:
	mem_barrier();
	return r;
}

int driver_retry_clock_defaults(device*dev){
	int r=device_handoff_mutation_begin();
	if(r)return r;
	if(!dev){device_handoff_mutation_end();return EINVAL;}
	/* A suspended device gets its clock defaults after resume kicks a pass. */
	bool suspended=device_links_pm_suspended(dev);
	spinlock_lock(&dev->lock);
	if(suspended||!dev->clocks_deferred||dev->status!=DEVICE_STARTED||dev->unregistering||dev->remove_pending){
		spinlock_unlock(&dev->lock);
		device_handoff_mutation_end();
		return 0;
	}
	if(dev->probe_running||dev->remove_running){
		spinlock_unlock(&dev->lock);
		device_handoff_mutation_end();
		return EBUSY;
	}
	dev->probe_running=true;
	spinlock_unlock(&dev->lock);
	r=clk_set_defaults(dev,false);
	spinlock_lock(&dev->lock);
	if(r!=EPROBE_DEFER)dev->clocks_deferred=false;
	dev->probe_running=false;
	spinlock_unlock(&dev->lock);
	device_handoff_mutation_end();
	return r;
}

int driver_call_probe(device*dev){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	device_trace_probe(dev,"admission");
	int error=device_handoff_mutation_begin();
	if(error)return error;
	of_node blocked={0};
	device_trace_probe(dev,"supplier-links");
	int dependency=device_links_probe_begin(dev,&blocked);
	if(dependency&&dependency!=EPROBE_DEFER){
		device_handoff_mutation_end();
		return dependency;
	}
	spinlock_lock(&dev->lock);
	if(dev->probe_running||dev->remove_running||dev->bus_unbound||dev->unregistering||dev->status==DEVICE_PROBING||dev->status==DEVICE_REMOVING||dev->status==DEVICE_STARTED){
		int unavailable=dev->status==DEVICE_STARTED?EALREADY:dev->unregistering?ENODEV:EBUSY;
		spinlock_unlock(&dev->lock);
		device_links_probe_end(dev);
		device_handoff_mutation_end();
		return unavailable;
	}
	dev->probe_running=true;
	dev->probe_attempts++;
	dev->probe_step="parent";
	dev->probe_errno=0;
	dev->defer_reason=NULL;
	dev->defer_node=(of_node){0};
	spinlock_unlock(&dev->lock);
	if(trace_probe(dev))dev_debug(dev,"probe begin: %s",dev->driver->id);
	uint64_t start=timer_is_initialized()?timer_read_milliseconds():0;
	bool admitted=false;
	if(dependency){
		/* a parent unbound and then failed keeps its links blocked */
		if(hold_on_failed_parent(dev,NULL))error=ENODEV;
		else{
			probe_step(dev,"supplier-teardown");
			device_defer_supplier(dev,&blocked,"supplier-teardown");
			error=dependency;
		}
	}else error=driver_call_probe_unlocked(dev,&admitted);
	if(!error&&dev->driver->type==DRIVER_DISPLAY&&display_from_device(dev))
		display_notify(dev,DISPLAY_NOTIFY_READY);
	spinlock_lock(&dev->lock);
	dev->probe_errno=error<0?-error:error;
	dev->probe_time_ms=start?timer_read_milliseconds()-start:0;
	if(error==EPROBE_DEFER&&dev->status!=DEVICE_FAILED)dev->status=DEVICE_DEFERRED;
	else if(
		admitted&&error&&error!=EBUSY&&error!=EALREADY&&dev->status!=DEVICE_STARTED
	)dev->status=DEVICE_FAILED;
	/* children held on this parent's earlier failure: probed below */
	bool reprobe=dev->status==DEVICE_STARTED&&dev->children_held;
	if(reprobe)dev->children_held=false;
	dev->probe_running=false;
	const char*step=dev->probe_step;
	const char*reason=dev->defer_reason;
	of_node supplier=dev->defer_node;
	spinlock_unlock(&dev->lock);
	if(trace_probe(dev)){
		char path[160]="";
		if(of_node_full_name(&supplier,path,sizeof(path)))path[0]=0;
		dev_debug(dev,"probe result %d at %s, supplier %s %s",
			error,step?:"",reason?:"",path);
	}
	/* A described child's outcome is part of its description's Info (machine-description 4.4). */
	if(machine_description_is_described(&dev->of))
		machine_description_child_status(&dev->of,!error?"bound":error==EPROBE_DEFER?"deferred":"failed");
	/* A failed or deferred probe leaves no serial client behind: serdev core releases it. */
	if(error)serdev_consumer_unbound(dev);
	device_trace_probe(dev,"links-end");
	device_links_probe_end(dev);
	device_trace_probe(dev,"bus-event");
	device_bus_event(dev,!error?"bind":"change");
	if(!error){
		device_trace_probe(dev,"sync-state");
		device_sync_state_changed(dev);
	}
	device_handoff_mutation_end();
	if(reprobe)(void)device_probe_held_children(dev);
	/* A UART that fell back from serdev after the tty population gets its own root-only tty now. */
	if(!error&&dev->driver->type==DRIVER_SERIAL&&dev->features.tty_restricted&&tty_is_initialized())
		(void)tty_populate_backend(dev);
	device_trace_probe(dev,"complete");
	return error;
}

int driver_call_probe_locked(device*dev){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	/* Probe callbacks resolve providers and may look up this device again.
	 * They must run without dev->lock held; the suffix is retained for API
	 * compatibility with older callers. */
	return driver_call_probe(dev);
}

static int driver_remove_complete(device*dev,device_status status,int result){
	spinlock_lock(&dev->lock);
	if(!result){
		dev->remove_pending=false;
		dev->remove_detach_only = false;
		dev->unregistering=false;
		dev->clocks_deferred=false;
	}
	__atomic_store_n(&dev->status,status,__ATOMIC_RELEASE);
	dev->remove_running=false;
	spinlock_unlock(&dev->lock);
	return result?SETERR(result):0;
}

static int driver_call_remove_impl(device*dev){
	bool callback_pending;
	device_status retry_status;
	int r=0;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	spinlock_lock(&dev->lock);
	if(dev->remove_running||dev->probe_running){
		spinlock_unlock(&dev->lock);
		RET(EBUSY);
	}
	switch(dev->status){
		case DEVICE_PROBING:
			spinlock_unlock(&dev->lock);
			RET(EBUSY);
		case DEVICE_REMOVING:
			callback_pending = dev->remove_pending && !dev->remove_detach_only;
			retry_status=dev->unregistering?DEVICE_FAILED:DEVICE_STARTED;
			break;
		case DEVICE_STARTED:
			callback_pending=true;
			retry_status=DEVICE_STARTED;
			dev->remove_pending=true;
			dev->remove_detach_only = false;
			__atomic_store_n(&dev->status,DEVICE_REMOVING,__ATOMIC_RELEASE);
			break;
		case DEVICE_STOPPED:
			callback_pending=false;
			retry_status=DEVICE_STOPPED;
			__atomic_store_n(&dev->status,DEVICE_REMOVING,__ATOMIC_RELEASE);
			break;
		case DEVICE_FAILED:
			callback_pending = dev->remove_pending && !dev->remove_detach_only;
			retry_status=DEVICE_FAILED;
			__atomic_store_n(&dev->status,DEVICE_REMOVING,__ATOMIC_RELEASE);
			break;
		case DEVICE_DEFERRED:
			callback_pending=false;
			retry_status=DEVICE_DEFERRED;
			__atomic_store_n(&dev->status,DEVICE_REMOVING,__ATOMIC_RELEASE);
			break;
		default:
			spinlock_unlock(&dev->lock);
			RET(EINVAL);
	}
	dev->remove_running=true;
	spinlock_unlock(&dev->lock);
	if(dev->driver->type==DRIVER_SERIAL){
		/* Keep REMOVING visible until every receiver has observed cancellation. */
		if((r=tty_unregister_backend(dev)))return driver_remove_complete(dev,DEVICE_REMOVING,r);
		clk_boot_handoff_cancel(dev);
		retry_status=DEVICE_REMOVING;
	}
	/* Remove callbacks may wait for IRQs and worker tasks. */
	if(callback_pending&&dev->driver->remove)r=dev->driver->remove(dev);
	if(r){
		if(r<0)r=-r;
		return driver_remove_complete(dev,retry_status,r);
	}
	if (dev->driver->type != DRIVER_SERIAL)
		clk_boot_handoff_cancel(dev);
	if(callback_pending){
		spinlock_lock(&dev->lock);
		dev->remove_pending=false;
		spinlock_unlock(&dev->lock);
	}
	r = driver_detach_resources(dev);
	if (r) {
		if (r < 0)
			r = -r;
		/* The callback has completed; retry only framework attachments. */
		return driver_remove_complete(dev, DEVICE_REMOVING, r);
	}
	mem_barrier();
	return driver_remove_complete(dev,DEVICE_STOPPED,0);
}

int driver_call_remove_reserved(device*dev){
	bool bound=dev->status==DEVICE_STARTED;
	int error=driver_call_remove_impl(dev);
	if(!error&&dev->bus_registered)device_bus_event(dev,bound?"unbind":"change");
	return error;
}

int driver_call_remove(device*dev){
	if(!dev||!dev->driver)return SETERR(EINVAL);
	int error=device_handoff_mutation_begin();
	if(error)return error;
	if(!(error=device_links_remove_begin(dev))){
		error=driver_call_remove_reserved(dev);
		device_links_remove_end(dev);
	}
	device_handoff_mutation_end();
	/* A removed driver leaves no serial client behind unless it handed it on. */
	if(!error)serdev_consumer_unbound(dev);
	return error;
}
