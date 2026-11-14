/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "fdt-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<kernel/soc/clock.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/numa.h>
#include<kernel/firmware/acpi-dt.h>
#include<stdio.h>
#include"../../drivers/base/bus-private.h"

typedef struct driver_lifecycle_state{
	unsigned probes;
	unsigned removes;
	unsigned remove_failures;
	int probe_error;
	bool remove_locked;
	bool remove_published;
}driver_lifecycle_state;

static int driver_lifecycle_probe(device*dev){
	driver_lifecycle_state*state=dev?dev->data:NULL;
	if(!state)return EINVAL;
	state->probes++;
	return state->probe_error;
}

static int driver_lifecycle_remove(device*dev){
	driver_lifecycle_state*state=dev?dev->data:NULL;
	if(!state)return EINVAL;
	state->removes++;
	state->remove_locked|=spinlock_locked(&dev->lock)!=0;
	state->remove_published|=device_find_by_id(dev->id)==dev;
	if(state->remove_failures){
		state->remove_failures--;
		return EBUSY;
	}
	return 0;
}

static const driver driver_lifecycle_mock={
	.id="driver-lifecycle-selftest",
	.name="Driver lifecycle self test",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(driver_lifecycle_state),
	.probe=driver_lifecycle_probe,
	.remove=driver_lifecycle_remove,
};

static of_match describe_only_matches[]={
	{"aux,selftest-describe-only",NULL},
	{"aux,selftest-shared-driver",NULL},
	{NULL,NULL},
};

static of_match real_driver_matches[]={
	{"aux,selftest-shared-driver",NULL},
	{NULL,NULL},
};

static void mock_dt_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	(void)scope;(void)context;(void)node;(void)index;
}

static const driver_acpi_ops describe_only_acpi={.dt_describe=mock_dt_add};
static const driver_acpi_ops real_driver_acpi={.dt_describe=mock_dt_add};

static const driver describe_only_mock={
	.acpi=&describe_only_acpi,
	.id="driver-describe-only-selftest",
	.of=describe_only_matches,
	.features={.describe_only=true},
};
REGISTER_DRIVER(describe_only_mock);

static const driver real_driver_mock={
	.acpi=&real_driver_acpi,
	.id="driver-real-match-selftest",
	.type=DRIVER_GENERIC,
	.of=real_driver_matches,
	.data_size=sizeof(driver_lifecycle_state),
	.probe=driver_lifecycle_probe,
	.remove=driver_lifecycle_remove,
};
REGISTER_DRIVER(real_driver_mock);

static device*driver_lifecycle_device(const char*id){
	device*dev=device_create_by_driver(&driver_lifecycle_mock);
	if(dev)strlcpy(dev->id,id,sizeof(dev->id));
	return dev;
}

static void driver_lifecycle_dispose(device*dev){
	driver_lifecycle_state*state;
	if(!dev)return;
	state=dev->data;
	if(state)state->remove_failures=0;
	if(dev->parent||dev->unregistering)(void)device_unregister(dev);
	if(dev->parent||dev->unregistering)return;
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

static __attribute__((noinline)) int driver_probe_status_selftest(void);

static __attribute__((noinline)) int driver_probe_status_selftest(void){
	device dev={
		.driver=&driver_lifecycle_mock,
		.status=DEVICE_STOPPED,
		.probe_errno=EPROTO,
		.probe_step="driver-probe",
	};
	char text[128]={0},expected[128];
	int written;
	written=snprintf(expected,sizeof(expected),"stopped at driver-probe: %s (errno %d)",
		strerror(EPROTO),EPROTO);
	if(written<=0||(size_t)written>=sizeof(expected)||
		!device_probe_status_text(&dev,text,sizeof(text))||strcmp(text,expected)){
		log_error("driver self-test: stopped probe summary was '%s'",text);
		return EIO;
	}
	dev.status=DEVICE_FAILED;
	dev.probe_errno=EIO;
	written=snprintf(expected,sizeof(expected),"failed at driver-probe: %s (errno %d)",
		strerror(EIO),EIO);
	if(written<=0||(size_t)written>=sizeof(expected)||
		!device_probe_status_text(&dev,text,sizeof(text))||strcmp(text,expected)){
		log_error("driver self-test: failed probe summary was '%s'",text);
		return EIO;
	}
	log_info("driver probe status self-test: stopped and failed reasons are formatted");
	return 0;
}

static int driver_describe_only_selftest(void){
	static const char compatible[]="aux,selftest-describe-only\0aux,selftest-shared-driver";
	uint64_t storage[128];
	fdt tree=storage;
	of_match*match=NULL;
	const driver*found;
	device*dev=NULL;
	acpi_dt_context*context=NULL;
	int node,r;
	if((r=fdt_create_empty_tree(storage,sizeof(storage)))<0)goto fail;
	if((node=fdt_add_subnode(storage,0,"device"))<0){
		r=node;
		goto fail;
	}
	if((r=fdt_setprop(storage,node,"compatible",compatible,sizeof(compatible)))<0)goto fail;
	if(driver_find_by_compatible(describe_only_matches[0].compatible,strlen(describe_only_matches[0].compatible),NULL))goto bad;
	if(driver_find_by_compatible(real_driver_matches[0].compatible,strlen(real_driver_matches[0].compatible),&match)!=&real_driver_mock)
		goto bad;
	if(match!=real_driver_matches)goto bad;
	found=driver_find_by_node(storage,node,&match);
	if(found!=&real_driver_mock||match!=real_driver_matches)goto bad;
	if(!(context=calloc(1,sizeof(*context))))goto bad;
	context->fdt=storage;
	if(acpi_dt_collect_owners(&context->owners,&context->owner_count))goto bad;
	if(acpi_dt_next_matching(context,&real_driver_acpi,-1)!=node||
		acpi_dt_next_matching(context,&describe_only_acpi,-1)>=0)goto bad;
	if(fdt_setprop_string(storage,node,"compatible","aux,selftest-shared-driver-suffix"))goto bad;
	if(acpi_dt_next_matching(context,&real_driver_acpi,-1)>=0)goto bad;
	if(fdt_setprop(storage,node,"compatible",compatible,sizeof(compatible)))goto bad;
	free(context->owners);
	free(context);
	context=NULL;
	if(!(dev=device_create_by_driver(found)))goto bad;
	of_node of={.fdt=&tree,.node=node,.match=match};
	if(device_fill_of_node(dev,&of)||device_register(drv_system,dev)||driver_call_probe(dev))goto bad;
	if(dev->driver!=&real_driver_mock||((driver_lifecycle_state*)dev->data)->probes!=1)goto bad;
	driver_lifecycle_dispose(dev);
	log_info("describe-only matching self-test: real driver bound the shared node");
	log_info("ACPI owner matching self-test: exact runtime match selected");
	return 0;
bad:
	if(context){free(context->owners);free(context);}
	driver_lifecycle_dispose(dev);
	log_error("describe-only matching self-test: firmware driver shadowed a runtime match");
	return EIO;
fail:
	log_error("describe-only matching self-test: %s",fdt_strerror(r));
	return EIO;
}

static int driver_scan_fallback_selftest(void){
	uint64_t storage[128];
	fdt tree=storage;
	device*placeholder=NULL,*owner=NULL;
	int node,r=EIO;
	if(fdt_create_empty_tree(storage,sizeof(storage)))return EIO;
	if((node=fdt_add_subnode(storage,0,"scan-target"))<0)return EIO;
	placeholder=driver_lifecycle_device("scan-placeholder");
	owner=driver_lifecycle_device("scan-owner");
	if(!placeholder||!owner)goto out;
	of_node of={.fdt=&tree,.node=node};
	if(device_fill_of_node(placeholder,&of)||device_fill_of_node(owner,&of))goto out;
	placeholder->bus_unmatched=true;
	if(device_register(drv_system,placeholder)||device_register(drv_system,owner))goto out;
	if(driver_scan_test_find(tree,node)!=owner)goto out;
	driver_scan_test_fail(DRIVER_SCAN_FAIL_ADD);
	if(driver_scan_test_find(tree,node)!=owner)goto out;
	driver_scan_test_fail(DRIVER_SCAN_FAIL_SNAPSHOT);
	if(driver_scan_test_find(tree,node)!=owner)goto out;
	r=0;
out:
	driver_scan_test_resume();
	driver_lifecycle_dispose(owner);
	driver_lifecycle_dispose(placeholder);
	return r;
}

static uint64_t early_clock_rate(clk_hw*hw,uint64_t parent_rate){
	(void)parent_rate;
	return *(uint64_t*)hw->private;
}

static int early_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	(void)parent_rate;
	*(uint64_t*)hw->private=rate;
	return 0;
}

static const clk_ops early_clock_ops={.recalc_rate=early_clock_rate,.set_rate=early_clock_set_rate};

static const driver early_clock_supplier_driver={
	.id="driver-selftest-clocks-supplier",
	.type=DRIVER_GENERIC,
};

static int early_clock_defaults_selftest(void){
	uint64_t storage[256];
	fdt tree=storage;
	fdt32_t spec[]={cpu_to_fdt32(1U),0U};
	device*dev=NULL;
	device*supplier=NULL;
	uint64_t rate=6000000U;
	clk_hw hw={.name="driver-selftest-assigned",.ops=&early_clock_ops,.private=&rate};
	clk_hw*slot=&hw;
	clk_provider provider={.clocks=&slot,.num_clocks=1,.clock_cells=1};
	bool hw_registered=false;
	int node,error=EIO;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	node=fdt_add_subnode(tree,0,"clock");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1U)||
		fdt_setprop_u32(tree,node,"#clock-cells",1U))return EIO;
	node=fdt_add_subnode(tree,0,"consumer");
	if(node<0||fdt_setprop(tree,node,"assigned-clocks",spec,sizeof(spec))||
		fdt_setprop_u32(tree,node,"assigned-clock-rates",24000000U))return EIO;
	supplier=device_create_by_driver(&early_clock_supplier_driver);
	if(!supplier)return ENOMEM;
	strlcpy(supplier->id,"driver-selftest-clocks-supplier",sizeof(supplier->id));
	supplier->of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/clock")};
	if(device_register(drv_system,supplier)||driver_call_probe(supplier))goto out;
	provider.dev=supplier;
	provider.of_node_valid=true;
	provider.of_fdt=tree;
	provider.of_node=supplier->of.node;
	for(unsigned early=0;early<2U;early++){
		dev=driver_lifecycle_device("driver-selftest-clocks");
		if(!dev)goto out;
		dev->features.early=early;
		dev->of=(of_node){.fdt=&tree,.node=node};
		if(device_register(drv_system,dev))goto out;
		int result=driver_call_probe(dev);
		driver_lifecycle_state*state=dev->data;
		if(!early){
			if(result!=EPROBE_DEFER||state->probes)goto out;
			driver_lifecycle_dispose(dev);
			dev=NULL;
			continue;
		}
		if(result||state->probes!=1U||!dev->clocks_deferred||rate!=6000000U)goto out;
		if(driver_retry_clock_defaults(dev)!=EPROBE_DEFER||!dev->clocks_deferred)goto out;
		dev->remove_pending=true;
		int retained=driver_retry_clock_defaults(dev);
		dev->remove_pending=false;
		if(retained||!dev->clocks_deferred||rate!=6000000U)goto out;
		if(clk_hw_register(&hw))goto out;
		hw_registered=true;
		if(clk_provider_register(&provider))goto out;
		if(driver_retry_clock_defaults(dev)||dev->clocks_deferred||state->probes!=1U||rate!=24000000U)goto out;
		if(driver_retry_clock_defaults(dev))goto out;
	}
	error=0;
out:
	if(provider.registered)(void)clk_provider_unregister(&provider);
	if(hw_registered)(void)clk_hw_unregister(&hw);
	driver_lifecycle_dispose(dev);
	if(supplier){
		if(supplier->parent||supplier->unregistering)(void)device_unregister(supplier);
		if(!(supplier->parent||supplier->unregistering)){
			device_mem_free_all(supplier);
			free(supplier->data);
			free(supplier);
		}
	}
	if(error)log_error("early clock defaults self-test failed");
	return error;
}

static uint64_t assigned_rate_at_probe;
static unsigned assigned_probes;
static uint64_t*assigned_rate_source;

static int assigned_clock_probe(device*dev){
	(void)dev;
	assigned_probes++;
	assigned_rate_at_probe=assigned_rate_source?*assigned_rate_source:0;
	return 0;
}

static int assigned_clock_remove(device*dev){
	(void)dev;
	return 0;
}

static const driver assigned_clock_driver={
	.id="driver-selftest-assigned-probe",
	.type=DRIVER_GENERIC,
	.probe=assigned_clock_probe,
	.remove=assigned_clock_remove,
};

static const clk_ops fixed_rate_only_ops={.recalc_rate=early_clock_rate};

/*
 * As Linux of_clk_set_defaults: rates and parents apply before probe, a lookup
 * failure fails the probe, and a clock that refuses a rate does not.
 */
static __attribute__((noinline)) int assigned_clock_probe_selftest(void){
	/* Not on the stack: an earlier fixture's tree at the same address must not alias. */
	static uint64_t storage[256];
	fdt tree=storage;
	fdt32_t settable[]={cpu_to_fdt32(1U),0U};
	fdt32_t fixed[]={cpu_to_fdt32(1U),cpu_to_fdt32(1U)};
	fdt32_t missing[]={cpu_to_fdt32(2U),0U};
	device*dev=NULL;
	device*supplier=NULL;
	uint64_t rate=6000000U;
	uint64_t fixed_rate=19200000U;
	clk_hw hw={.name="driver-selftest-assigned-probe-clk",.ops=&early_clock_ops,.private=&rate};
	clk_hw fixed_hw={.name="driver-selftest-assigned-fixed-clk",.ops=&fixed_rate_only_ops,.private=&fixed_rate};
	clk_hw*slots[]={&hw,&fixed_hw};
	clk_provider provider={.clocks=slots,.num_clocks=2,.clock_cells=1};
	bool hw_registered=false,fixed_registered=false;
	int clock,consumer,unprovided,refused,error=EIO;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	clock=fdt_add_subnode(tree,0,"clock");
	if(clock<0||fdt_setprop_u32(tree,clock,"phandle",1U)||
		fdt_setprop_u32(tree,clock,"#clock-cells",1U))return EIO;
	unprovided=fdt_add_subnode(tree,0,"unprovided");
	if(unprovided<0||fdt_setprop_u32(tree,unprovided,"phandle",2U)||
		fdt_setprop_u32(tree,unprovided,"#clock-cells",1U))return EIO;
	consumer=fdt_add_subnode(tree,0,"consumer");
	if(consumer<0||fdt_setprop(tree,consumer,"assigned-clocks",settable,sizeof(settable))||
		fdt_setprop_u32(tree,consumer,"assigned-clock-rates",24000000U))return EIO;
	refused=fdt_add_subnode(tree,0,"refused");
	if(refused<0||fdt_setprop(tree,refused,"assigned-clocks",fixed,sizeof(fixed))||
		fdt_setprop_u32(tree,refused,"assigned-clock-rates",24000000U))return EIO;
	/* A new subnode goes before its siblings, so look every node up again. */
	clock=fdt_path_offset(tree,"/clock");
	consumer=fdt_path_offset(tree,"/consumer");
	supplier=device_create_by_driver(&early_clock_supplier_driver);
	if(!supplier)return ENOMEM;
	strlcpy(supplier->id,"driver-selftest-assigned-supplier",sizeof(supplier->id));
	supplier->of=(of_node){.fdt=&tree,.node=clock};
	int registered=device_register(drv_system,supplier);
	int probed=registered?0:driver_call_probe(supplier);
	if(registered||probed){
		log_error("FAIL: register the assigned clock supplier: %d %d",registered,probed);
		goto out;
	}
	provider.dev=supplier;
	provider.of_node_valid=true;
	provider.of_fdt=tree;
	provider.of_node=clock;
	hw_registered=!clk_hw_register(&hw);
	fixed_registered=hw_registered&&!clk_hw_register(&fixed_hw);
	if(!fixed_registered||clk_provider_register(&provider)){
		log_error("FAIL: register the assigned clock provider");
		goto out;
	}
	assigned_rate_source=&rate;
	assigned_probes=0;
	dev=device_create_by_driver(&assigned_clock_driver);
	if(!dev){
		log_error("FAIL: create the assigned clock consumer");
		goto out;
	}
	strlcpy(dev->id,"driver-selftest-assigned-probe",sizeof(dev->id));
	dev->of=(of_node){.fdt=&tree,.node=consumer};
	if(device_register(drv_system,dev)||driver_call_probe(dev)||assigned_probes!=1U||
		assigned_rate_at_probe!=24000000U){
		log_error("FAIL: assigned clock rate set before probe");
		goto out;
	}
	(void)device_unregister(dev);
	free(dev->data);
	free(dev);
	dev=NULL;
	if(fdt_setprop(tree,consumer,"assigned-clocks",missing,sizeof(missing))){
		log_error("FAIL: point the consumer at a missing provider");
		goto out;
	}
	assigned_probes=0;
	dev=device_create_by_driver(&assigned_clock_driver);
	if(!dev)goto out;
	strlcpy(dev->id,"driver-selftest-assigned-missing",sizeof(dev->id));
	dev->of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/consumer")};
	if(device_register(drv_system,dev)||driver_call_probe(dev)!=EPROBE_DEFER||assigned_probes){
		log_error("FAIL: an assigned clock without a provider defers the probe");
		goto out;
	}
	(void)device_unregister(dev);
	free(dev->data);
	free(dev);
	dev=NULL;
	assigned_probes=0;
	dev=device_create_by_driver(&assigned_clock_driver);
	if(!dev)goto out;
	strlcpy(dev->id,"driver-selftest-assigned-refused",sizeof(dev->id));
	dev->of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/refused")};
	if(device_register(drv_system,dev)||driver_call_probe(dev)||assigned_probes!=1U||fixed_rate!=19200000U){
		log_error("FAIL: a clock that refuses an assigned rate still lets the device probe");
		goto out;
	}
	error=0;
out:
	assigned_rate_source=NULL;
	if(dev){
		if(dev->parent||dev->unregistering)(void)device_unregister(dev);
		if(!(dev->parent||dev->unregistering)){
			free(dev->data);
			free(dev);
		}
	}
	if(provider.registered)(void)clk_provider_unregister(&provider);
	if(fixed_registered)(void)clk_hw_unregister(&fixed_hw);
	if(hw_registered)(void)clk_hw_unregister(&hw);
	if(supplier){
		if(supplier->parent||supplier->unregistering)(void)device_unregister(supplier);
		if(!(supplier->parent||supplier->unregistering)){
			device_mem_free_all(supplier);
			free(supplier->data);
			free(supplier);
		}
	}
	if(error)log_error("assigned clock probe self-test failed");
	return error;
}

static int manual_power_selftest(void){
	uint64_t storage[128];
	fdt tree=storage;
	fdt32_t domain[]={cpu_to_fdt32(1U),0U};
	driver manual=driver_lifecycle_mock;
	device*dev=NULL;
	int supplier,node,error=EIO;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	supplier=fdt_add_subnode(tree,0,"power");
	if(supplier<0||fdt_setprop_u32(tree,supplier,"phandle",1U)||
		fdt_setprop_u32(tree,supplier,"#power-domain-cells",1U))return EIO;
	node=fdt_add_subnode(tree,0,"consumer");
	if(node<0||fdt_setprop(tree,node,"power-domains",domain,sizeof(domain)))return EIO;
	for(unsigned mode=0;mode<2U;mode++){
		dev=driver_lifecycle_device("driver-selftest-power");
		if(!dev)return ENOMEM;
		manual.features.manual_power=true;
		if(mode)dev->driver=&manual;
		dev->of=(of_node){.fdt=&tree,.node=node};
		if(device_register(drv_system,dev))goto out;
		int result=driver_call_probe(dev);
		driver_lifecycle_state*state=dev->data;
		if((!mode&&(result!=EPROBE_DEFER||state->probes))||
			(mode&&(result||state->probes!=1U||dev->domains_deferred)))goto out;
		driver_lifecycle_dispose(dev);
		dev=NULL;
	}
	error=0;
out:
	driver_lifecycle_dispose(dev);
	return error;
}

/* Mailbox, SMEM state, NVMEM cell and reserved region references join the
 * same supplier relation as clocks: removal waits for the consumer and an
 * unbound supplier defers the consumer's probe. */
static int supplier_reference_selftest(void){
	static const struct{const char*property,*id;bool cells,cell_node;}cases[]={
		{"mboxes","driver-selftest-ref-mboxes",true,false},
		{"qcom,smem-states","driver-selftest-ref-smem-states",true,false},
		{"nvmem-cells","driver-selftest-ref-nvmem-cells",false,true},
		{"memory-region","driver-selftest-ref-memory-region",false,true},
	};
	uint64_t storage[256];
	fdt tree=storage;
	int failed=0,supplier_node,cell;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	supplier_node=fdt_add_subnode(tree,0,"supplier");
	if(supplier_node<0||fdt_setprop_u32(tree,supplier_node,"phandle",1U)||
		fdt_setprop_u32(tree,supplier_node,"#mbox-cells",1U)||
		fdt_setprop_u32(tree,supplier_node,"#qcom,smem-state-cells",1U))return EIO;
	cell=fdt_add_subnode(tree,supplier_node,"cell");
	if(cell<0||fdt_setprop_u32(tree,cell,"phandle",2U))return EIO;
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		fdt32_t with_cell[]={cpu_to_fdt32(1U),0U},to_cell[]={cpu_to_fdt32(2U)};
		int node=fdt_add_subnode(tree,0,cases[i].id);
		if(node<0)return EIO;
		if(cases[i].cells?fdt_setprop(tree,node,cases[i].property,with_cell,sizeof(with_cell)):
			fdt_setprop(tree,node,cases[i].property,to_cell,sizeof(to_cell)))return EIO;
	}
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		device*supplier=driver_lifecycle_device("driver-selftest-ref-supplier");
		device*consumer=driver_lifecycle_device(cases[i].id);
		bool ok=supplier&&consumer;
		if(ok){
			supplier->of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/supplier")};
			char path[64];
			snprintf(path,sizeof(path),"/%s",cases[i].id);
			consumer->of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,path)};
			ok=!device_register(drv_system,supplier)&&!device_register(drv_system,consumer)&&
				!driver_call_probe(supplier)&&!driver_call_probe(consumer);
		}
		ok=ok&&device_bus_has_supplier(consumer,supplier);
		if(!ok)log_error("driver self-test: %s names its supplier",cases[i].property);
		bool removal=ok&&driver_call_remove(supplier)==EBUSY&&supplier->status==DEVICE_STARTED;
		if(!removal)log_error("driver self-test: a %s consumer keeps its supplier bound",cases[i].property);
		bool gating=ok&&!driver_call_remove(consumer)&&!driver_call_remove(supplier)&&
			driver_call_probe(consumer)==EPROBE_DEFER&&consumer->status==DEVICE_DEFERRED&&
			!driver_call_probe(supplier)&&!driver_call_probe(consumer);
		if(!gating)log_error("driver self-test: an unbound supplier defers a %s consumer",cases[i].property);
		if(!ok||!removal||!gating)failed++;
		driver_lifecycle_dispose(consumer);
		driver_lifecycle_dispose(supplier);
	}
	if(failed)return EIO;
	log_info("supplier reference self-test: mboxes, smem states, nvmem cells and memory regions gate removal and probe");
	return 0;
}

static int driver_lifecycle_selftest(void){
	device*ordinary=NULL,*retry=NULL,*parent=NULL,*child=NULL;
	device*root=NULL,*subtree=NULL,*outside=NULL;
	device*late_parent=NULL,*late_child=NULL,*absent_parent=NULL,*absent_child=NULL,*failed_parent=NULL,*failed_child=NULL;
	driver_lifecycle_state*state;
	int failed=0,r;
	#define check(condition,message) do{ \
		if(!(condition)){ \
			failed++; \
			log_error("driver self-test: %s",message); \
		} \
	}while(0)
	check(!manual_power_selftest(),"only runtime-managed drivers bypass automatic power attachment");

	ordinary=driver_lifecycle_device("driver-selftest-ordinary");
	check(ordinary!=NULL,"allocate an ordinary device");
	if(ordinary){
		state=ordinary->data;
		check(device_register(drv_system,ordinary)==0&&driver_call_probe(ordinary)==0,"register and probe an ordinary device");
		{
			char path[160];
			file*node=NULL;
			snprintf(path,sizeof(path),
				"/sys/devices/platform/%s/numa_node",ordinary->id);
			check(file_open(NULL,&node,path,FILE_READ)!=0,
				"non-NUMA devices do not publish numa_node");
			if(node)file_unref(node);
		}
		check(device_unregister(ordinary)==0,"unregister a started device");
		check(
			state->probes==1&&state->removes==1&&!state->remove_locked&&!state->remove_published&&ordinary->status==DEVICE_STOPPED&&
			!ordinary->parent&&device_find_by_id(ordinary->id)==NULL,
			"remove runs once outside locks after registry removal"
		);
	}

	retry=driver_lifecycle_device("driver-selftest-retry");
	check(retry!=NULL,"allocate a remove-retry device");
	if(retry){
		state=retry->data;
		state->remove_failures=1;
		check(device_register(drv_system,retry)==0&&driver_call_probe(retry)==0,"register and probe a remove-retry device");
		r=device_unregister(retry);
		check(
			r==EBUSY&&state->removes==1&&retry->unregistering&&retry->status==DEVICE_FAILED&&device_find_by_id(retry->id)==NULL,
			"a failed remove stays unpublished and retryable"
		);
		check(
			device_unregister(retry)==0&&state->removes==2&&!retry->unregistering&&!retry->parent&&retry->status==DEVICE_STOPPED,
			"retry completes an unpublished device removal"
		);
	}

	parent=driver_lifecycle_device("driver-selftest-parent");
	child=driver_lifecycle_device("driver-selftest-child");
	check(parent&&child,"allocate parent and child devices");
	if(parent&&child){
		parent->numa_nid=0;
		child->numa_nid=0;
		check(device_register(drv_system,parent)==0&&device_register(parent,child)==0,"register a parent-child device pair");
		if(parent->parent==drv_system&&child->parent==parent){
			char path[160],text[32]={0};
			file*node=NULL;
			size_t done=0;
			snprintf(path,sizeof(path),
				"/sys/devices/platform/%s/%s/numa_node",
				parent->id,child->id);
			check(!file_open(NULL,&node,path,FILE_READ)&&
				!file_read(node,text,sizeof(text)-1,&done)&&
				!strcmp(text,"0\n"),
				"device numa_node follows the Linux parent hierarchy");
			if(node)file_unref(node);
		}
		check(device_unregister(parent)==EBUSY,"refuse to unregister a parent with a child");
		check(device_unregister(child)==0&&device_unregister(parent)==0,"unregister children before their parent");
		check(
			((driver_lifecycle_state*)child->data)->removes==0&&((driver_lifecycle_state*)parent->data)->removes==0,
			"stopped devices do not invoke remove callbacks"
		);
	}

	driver_lifecycle_dispose(child);
	driver_lifecycle_dispose(parent);

	late_parent=driver_lifecycle_device("driver-selftest-late-parent");
	late_child=driver_lifecycle_device("driver-selftest-late-child");
	absent_parent=driver_lifecycle_device("driver-selftest-absent-parent");
	absent_child=driver_lifecycle_device("driver-selftest-absent-child");
	failed_parent=driver_lifecycle_device("driver-selftest-failed-parent");
	failed_child=driver_lifecycle_device("driver-selftest-failed-child");
	check(late_parent&&late_child&&absent_parent&&absent_child&&failed_parent&&failed_child,
		"allocate parent state devices");
	if(late_parent&&late_child){
		check(device_register(drv_system,late_parent)==0&&device_register(late_parent,late_child)==0,
			"register a child below an unstarted parent");
		check(driver_call_probe(late_child)==EPROBE_DEFER&&
			((driver_lifecycle_state*)late_child->data)->probes==0,
			"defer a child while its present parent is still coming up");
		check(driver_call_probe(late_parent)==0&&driver_call_probe(late_child)==0&&
			((driver_lifecycle_state*)late_parent->data)->probes==1&&
			((driver_lifecycle_state*)late_child->data)->probes==1,
			"start the child after its late parent");
		check(device_unregister(late_child)==0&&device_unregister(late_parent)==0,
			"unregister late parent devices");
	}
	if(absent_parent&&absent_child){
		((driver_lifecycle_state*)absent_parent->data)->probe_error=ENODEV;
		check(device_register(drv_system,absent_parent)==0&&
			device_register(absent_parent,absent_child)==0,"register an absent parent hierarchy");
		check(driver_call_probe(absent_parent)==ENODEV&&absent_parent->absent,
			"record a parent whose hardware is absent");
		check(driver_call_probe(absent_child)==ENODEV&&absent_child->absent&&
			((driver_lifecycle_state*)absent_child->data)->probes==0&&
			!strcmp(device_bus_status(absent_child),"absent"),
			"propagate an absent parent without deferring its child");
		check(device_unregister(absent_child)==0&&device_unregister(absent_parent)==0,
			"unregister absent parent devices");
	}
	if(failed_parent&&failed_child){
		driver_lifecycle_state*parent_state=failed_parent->data,*child_state=failed_child->data;
		parent_state->probe_error=EIO;
		check(device_register(drv_system,failed_parent)==0&&
			device_register(failed_parent,failed_child)==0,"register a failed parent hierarchy");
		check(driver_call_probe(failed_parent)==EIO&&!failed_parent->absent&&
			failed_parent->status==DEVICE_FAILED,"record a parent whose probe failed");
		check(driver_call_probe(failed_child)==ENODEV&&!failed_child->absent&&
			failed_child->status==DEVICE_STOPPED&&failed_child->parent_failed&&
			failed_parent->children_held&&child_state->probes==0,
			"hold the child of a failed parent at once instead of deferring it forever");
		check(driver_call_probe(failed_parent)==EIO&&failed_parent->status==DEVICE_FAILED&&
			failed_parent->children_held&&failed_child->status==DEVICE_STOPPED&&
			child_state->probes==0,"keep the child held while its parent fails again");
		parent_state->probe_error=0;
		check(driver_call_probe(failed_parent)==0&&failed_parent->status==DEVICE_STARTED&&
			!failed_parent->children_held,"start the parent on a later probe");
		check(failed_child->status==DEVICE_STARTED&&!failed_child->parent_failed&&
			child_state->probes==1,"probe the held child as soon as its parent starts");
		check(driver_call_remove(failed_child)==0&&driver_call_remove(failed_parent)==0&&
			failed_parent->status!=DEVICE_STARTED&&failed_child->status!=DEVICE_STARTED,
			"unbind the recovered hierarchy");
		parent_state->probe_error=EIO;
		int rp=driver_call_probe(failed_parent),rc=driver_call_probe(failed_child);
		check(rp==EIO&&rc==ENODEV&&failed_child->parent_failed&&child_state->probes==1,
			"hold the child again when the rebound parent fails");
		if(rp!=EIO||rc!=ENODEV||!failed_child->parent_failed||child_state->probes!=1)
			log_error("driver self-test: rebound parent %d (status %d), child %d (status %d, held %d, probes %u)",
				rp,(int)failed_parent->status,rc,(int)failed_child->status,failed_child->parent_failed,child_state->probes);
		parent_state->probe_error=0;
		rp=driver_call_probe(failed_parent);
		check(rp==0&&failed_child->status==DEVICE_STARTED&&
			child_state->probes==2,"probe it again when the parent rebinds");
		if(rp||failed_child->status!=DEVICE_STARTED||child_state->probes!=2)
			log_error("driver self-test: rebind %d, child status %d, probes %u",
				rp,(int)failed_child->status,child_state->probes);
		check(device_unregister(failed_child)==0&&device_unregister(failed_parent)==0,
			"unregister failed parent devices");
	}
	driver_lifecycle_dispose(failed_child);
	driver_lifecycle_dispose(failed_parent);
	driver_lifecycle_dispose(absent_child);
	driver_lifecycle_dispose(absent_parent);
	driver_lifecycle_dispose(late_child);
	driver_lifecycle_dispose(late_parent);

	root=driver_lifecycle_device("driver-selftest-root");
	subtree=driver_lifecycle_device("driver-selftest-subtree");
	outside=driver_lifecycle_device("driver-selftest-outside");
	check(root&&subtree&&outside,"allocate subtree probe devices");
	if(root&&subtree&&outside){
		check(device_register(drv_system,root)==0&&device_register(drv_system,outside)==0,
			"register a subtree probe parent");
		check(driver_call_probe(root)==0,"start the subtree probe parent");
		check(device_register(root,subtree)==0,"register a child below the started parent");
		unsigned root_probes=((driver_lifecycle_state*)root->data)->probes;
		check(device_probe_subtree(root)==1,"probe only a descendant created after the boot pass");
		check(
			((driver_lifecycle_state*)subtree->data)->probes==1&&
			((driver_lifecycle_state*)root->data)->probes==root_probes&&
			((driver_lifecycle_state*)outside->data)->probes==0,
			"subtree probe starts the child without its parent or unrelated devices"
		);
		check(device_unregister(subtree)==0&&device_unregister(root)==0&&
			device_unregister(outside)==0,"unregister subtree probe devices");
	}
	driver_lifecycle_dispose(outside);
	driver_lifecycle_dispose(subtree);
	driver_lifecycle_dispose(root);
	driver_lifecycle_dispose(retry);
	driver_lifecycle_dispose(ordinary);
	#undef check
	if(failed){
		log_error("driver lifecycle self-test: %d failures",failed);
		return EIO;
	}
	log_info("driver lifecycle self-test: all checks passed");
	return 0;
}

/* A driver that defers on a plain software condition, not on another
 * device. The driver core must still retry it once the condition changes
 * and device_schedule_deferred_probe() is called, even when no other
 * device starts in the retry pass. */
typedef struct deferred_condition_state{
	unsigned probes;
	bool ready;
}deferred_condition_state;

static int deferred_condition_probe(device*dev){
	deferred_condition_state*state=dev?dev->data:NULL;
	if(!state)return EINVAL;
	state->probes++;
	return state->ready?0:EPROBE_DEFER;
}

static const driver deferred_condition_mock={
	.id="driver-deferred-condition-selftest",
	.name="Deferred condition self test",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(deferred_condition_state),
	.probe=deferred_condition_probe,
};

static device*deferred_condition_device(const char*id){
	device*dev=device_create_by_driver(&deferred_condition_mock);
	if(dev)strlcpy(dev->id,id,sizeof(dev->id));
	return dev;
}

static int deferred_condition_selftest(void){
	device*dev=NULL;
	deferred_condition_state*state;
	int failed=0;
	#define check(condition,message) do{ \
		if(!(condition)){ \
			failed++; \
			log_error("driver self-test: %s",message); \
		} \
	}while(0)
	dev=deferred_condition_device("driver-selftest-deferred-condition");
	check(dev!=NULL,"allocate the deferred condition device");
	if(!dev)goto out;
	check(device_register(drv_system,dev)==0,"register the deferred condition device");
	state=dev->data;
	check(driver_call_probe(dev)==EPROBE_DEFER&&
		dev->status==DEVICE_DEFERRED&&state->probes==1,
		"the first probe defers on the unset condition");
	/* No other device exists in this pass: a retry can only come from the
	 * explicit trigger, not from another device having started. */
	state->ready=true;
	device_schedule_deferred_probe();
	device_flush_deferred_probe();
	check(dev->status==DEVICE_STARTED&&state->probes==2,
		"the changed condition triggers exactly one retry that starts the device");
out:
	if(dev)(void)device_unregister(dev);
	if(dev){free(dev->data);free(dev);}
	#undef check
	if(failed)return EIO;
	log_info("deferred condition self-test: all checks passed");
	return 0;
}

static int fdt_selftest(void){
	uint64_t storage[128];
	fdt32_t reg[]={cpu_to_fdt32(0x12340000),cpu_to_fdt32(0x1000)};
	fdt32_t values[]={cpu_to_fdt32(0x11223344),cpu_to_fdt32(0x55667788)};
	uint64_t base=0,size=0;
	uint32_t value=0;
	int root,bus,node,r;
	if((r=fdt_create_empty_tree(storage,sizeof(storage)))<0)goto fail;
	root=of_path_offset(storage,"/");
	if(root<0||(r=fdt_setprop_u32(storage,root,"#address-cells",2))<0||(r=fdt_setprop_u32(storage,root,"#size-cells",2))<0)goto fail;
	if((bus=fdt_add_subnode(storage,root,"bus"))<0||(r=fdt_setprop_u32(
		storage,bus,"#address-cells",1))<0||(r=fdt_setprop_u32(
		storage,bus,"#size-cells",1))<0)goto fail;
	if(
		(node=fdt_add_subnode(storage,bus,"device@12340000"))<0||(r=fdt_setprop(storage,node,"reg",reg,sizeof(reg)))<0||
		(r=fdt_setprop(storage,node,"values",values,sizeof(values)))<0||
		(r=fdt_setprop_u32(storage,node,"#address-cells",1))<0||
		(r=fdt_setprop_u32(storage,node,"#size-cells",0))<0
	)goto fail;
	if(!fdt_get_reg(storage,node,0,&base,&size)||base!=0x12340000||size!=0x1000)goto bad;
	if(
		fdt_getprop_u32(storage,node,"values",0,&value)!=0||
		value!=0x11223344||
		fdt_getprop_u32(storage,node,"values",1,&value)!=0||
		value!=0x55667788||
		fdt_getprop_u32(storage,node,"values",2,&value)!=-FDT_ERR_BADOFFSET||
		fdt_getprop_u32(storage,node,"values",-1,&value)!=-FDT_ERR_BADOFFSET
	)
		goto bad;
	if(driver_probe_status_selftest()!=0||driver_lifecycle_selftest()!=0||
	   driver_describe_only_selftest()!=0||driver_scan_fallback_selftest()!=0||
	   early_clock_defaults_selftest()!=0||assigned_clock_probe_selftest()!=0||
	   deferred_condition_selftest()!=0||supplier_reference_selftest()!=0)return EIO;
	log_info("FDT self-test: all checks passed");
	return 0;
bad:
	log_error("FDT self-test: decoded property mismatch");
	return EIO;
fail:
	log_error("FDT self-test: fixture creation failed: %s",fdt_strerror(r));
	return EIO;
}

REGISTER_DRIVER_SELFTEST(fdt,"fdt","FDT self test",fdt_selftest,SELFTEST_DEFAULT);
