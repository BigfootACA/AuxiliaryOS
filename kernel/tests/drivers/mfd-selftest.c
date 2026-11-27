/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mfd-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/mfd.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/base/bus-private.h"

typedef struct mfd_fixture{
	of_tree*tree;
	void*buffer;
	device*parent;
	device*existing;
	of_node parent_node,name_node,compat_node,existing_node;
	of_node unwind_good_node,unwind_fail_node,parent_remove_node;
}mfd_fixture;

static unsigned mfd_child_probes;
static unsigned mfd_child_removes;
static bool mfd_probe_lock_held;
static bool mfd_remove_fail;
static int mfd_remove_add;

static int mfd_child_probe(device*dev){
	if(!dev)return EINVAL;
	mfd_child_probes++;
	return 0;
}

static int mfd_child_remove(device*dev){
	if(!dev)return EINVAL;
	mfd_child_removes++;
	if(mfd_remove_fail)return EBUSY;
	return 0;
}

static of_match mfd_child_matches[]={
	{"test,mfd-compatible",NULL},
	{NULL,NULL},
};

static driver mfd_child_driver={
	.id="mfd-selftest-child",
	.name="MFD self test child",
	.type=DRIVER_GENERIC,
	.probe=mfd_child_probe,
	.remove=mfd_child_remove,
	.of=mfd_child_matches,
};

REGISTER_DRIVER(mfd_child_driver);

static const mfd_cell mfd_test_cells[]={
	{.driver_id="mfd-selftest-child",.of_name="name-child"},
	{.driver_id="mfd-selftest-child",.of_compatible="test,mfd-compatible"},
	{.driver_id="mfd-selftest-child",.of_name="compat-child"},
	{.driver_id="mfd-selftest-child",.of_name="name-child",.of_compatible="test,mfd-compatible"},
	{.driver_id="mfd-selftest-child",.of_name="existing-child"},
};

static const mfd_cell mfd_unwind_cells[]={
	{.driver_id="mfd-selftest-child",.of_name="unwind-good"},
	{.driver_id="mfd-selftest-missing",.of_name="unwind-fail"},
};

static const mfd_cell mfd_parent_remove_cell={
	.driver_id="mfd-selftest-child",
	.of_name="parent-remove",
};

static int mfd_parent_probe(device*dev){
	mfd_probe_lock_held=spinlock_locked(&dev->lock)!=0;
	return mfd_add_devices(dev,mfd_test_cells,ARRAY_SIZE(mfd_test_cells));
}

static int mfd_parent_remove(device*dev){
	mfd_remove_add=mfd_add_devices(dev,&mfd_parent_remove_cell,1);
	return mfd_remove_devices(dev);
}

static driver mfd_parent_driver={
	.id="mfd-selftest-parent",
	.name="MFD self test parent",
	.type=DRIVER_GENERIC,
	.probe=mfd_parent_probe,
	.remove=mfd_parent_remove,
};

REGISTER_DRIVER(mfd_parent_driver);

static int mfd_test_add_node(fdt tree,int parent,const char*name,const char*compatible){
	int node=fdt_add_subnode(tree,parent,name);
	if(node<0)return node;
	if(compatible&&fdt_setprop_string(tree,node,"compatible",compatible))return -1;
	return node;
}

static device*mfd_test_device(const driver*drv,const char*id){
	device*dev=device_create_by_driver(drv);
	if(dev)strlcpy(dev->id,id,sizeof(dev->id));
	return dev;
}

static void mfd_test_free_device(device*dev){
	if(!dev)return;
	if(dev->parent||dev->unregistering)(void)device_unregister(dev);
	if(dev->parent||dev->unregistering)return;
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

typedef struct mfd_snapshot_race{
	device*parent;
	completion snapshot_entered;
	completion snapshot_release;
	completion remove_started;
	completion remove_done;
	int remove_result;
}mfd_snapshot_race;

static int mfd_snapshot_worker(void*data){
	mfd_snapshot_race*race=data;
	device_probe_test_hold_snapshot(&race->snapshot_entered,&race->snapshot_release);
	return 0;
}

static int mfd_remove_worker(void*data){
	mfd_snapshot_race*race=data;
	complete(&race->remove_started);
	race->remove_result=mfd_remove_devices(race->parent);
	complete(&race->remove_done);
	return 0;
}

static int mfd_snapshot_lifetime_selftest(device*parent){
	mfd_snapshot_race race={.parent=parent};
	task*snapshot=NULL,*remove=NULL;
	bool snapshot_started=false,remove_started=false;
	int r=EIO;
	completion_init(&race.snapshot_entered,"mfd-snapshot-entered");
	completion_init(&race.snapshot_release,"mfd-snapshot-release");
	completion_init(&race.remove_started,"mfd-snapshot-remove-started");
	completion_init(&race.remove_done,"mfd-snapshot-remove-done");
	snapshot=task_create_kernel_ex("mfd-snapshot-holder",mfd_snapshot_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	remove=task_create_kernel_ex("mfd-snapshot-remover",mfd_remove_worker,
		&race,TASK_PRIORITY_HIGHEST,false);
	if(!snapshot||!remove)goto out;
	if(task_start(snapshot))goto out;
	snapshot_started=true;
	if(selftest_wait_completion(&race.snapshot_entered))goto out;
	if(task_start(remove))goto out;
	remove_started=true;
	if(selftest_wait_completion(&race.remove_started))goto out;
	if(wait_for_completion_timeout(&race.remove_done,100)!=ETIMEDOUT){
		log_error("MFD removal completed while probe snapshot was held");
		goto out;
	}
	r=0;
out:
	complete_all(&race.snapshot_release);
	if(snapshot_started)task_join(snapshot,NULL);
	else if(snapshot)task_free(snapshot);
	if(remove_started)task_join(remove,NULL);
	else if(remove)task_free(remove);
	return r;
}

static int mfd_test_tree(mfd_fixture*f,of_backend backend){
	f->buffer=zalloc(8192);
	if(!f->buffer)return ENOMEM;
	fdt blob=f->buffer;
	if(fdt_create_empty_tree(blob,8192))return EINVAL;
	int parent=mfd_test_add_node(blob,0,"mfd-parent",NULL);
	if(parent<0||mfd_test_add_node(blob,parent,"name-child@0",NULL)<0||
	   mfd_test_add_node(blob,parent,"compat-child@1","test,mfd-compatible")<0||
	   mfd_test_add_node(blob,parent,"existing-child@2",NULL)<0||
	   mfd_test_add_node(blob,parent,"unwind-good@3",NULL)<0||
	   mfd_test_add_node(blob,parent,"unwind-fail@4",NULL)<0||
	   mfd_test_add_node(blob,parent,"parent-remove@5",NULL)<0)return EINVAL;
	if(!(f->tree=of_tree_create(blob,backend)))return errno?:ENOMEM;
	of_node root;
	if(of_tree_get_root(f->tree,&root)||of_get_child_by_name(&root,"mfd-parent",&f->parent_node)||
	   of_get_child_by_name(&f->parent_node,"name-child@0",&f->name_node)||
	   of_get_child_by_name(&f->parent_node,"compat-child@1",&f->compat_node)||
	   of_get_child_by_name(&f->parent_node,"existing-child@2",&f->existing_node)||
	   of_get_child_by_name(&f->parent_node,"unwind-good@3",&f->unwind_good_node)||
	   of_get_child_by_name(&f->parent_node,"unwind-fail@4",&f->unwind_fail_node)||
	   of_get_child_by_name(&f->parent_node,"parent-remove@5",&f->parent_remove_node))return EINVAL;
	if(backend==OF_BACKEND_UNFLATTENED){
		int name=fdt_path_offset(blob,"/mfd-parent/name-child@0");
		int compat=fdt_path_offset(blob,"/mfd-parent/compat-child@1");
		char*value=(char*)fdt_getprop(blob,compat,"compatible",NULL);
		if(name<0||!value||fdt_set_name(blob,name,"xxxx-child@0"))return EINVAL;
		*value='x';
	}
	return 0;
}

static int mfd_backend_selftest(of_backend backend){
	mfd_fixture*f=zalloc(sizeof(*f));
	device*child;
	unsigned failed=0;
	int r;
	#define check(condition,message) do{if(!(condition)){failed++;log_error("FAIL: %s",message);}}while(0)
	if(!f)return ENOMEM;
	mfd_child_probes=0;
	mfd_child_removes=0;
	mfd_probe_lock_held=false;
	if((r=mfd_test_tree(f,backend))!=0)goto out;
	f->parent=mfd_test_device(&mfd_parent_driver,"mfd-selftest-parent-device");
	if(!f->parent){r=ENOMEM;goto out;}
	if((r=device_fill_of_node(f->parent,&f->parent_node))!=0)goto out;
	if((r=device_register(drv_system,f->parent))!=0)goto out;
	f->existing=mfd_test_device(&mfd_child_driver,"mfd-selftest-existing-device");
	if(!f->existing){r=ENOMEM;goto out;}
	if((r=device_fill_of_node(f->existing,&f->existing_node))!=0)goto out;
	if((r=device_register(f->parent,f->existing))!=0)goto out;
	check(driver_call_probe(f->parent)==0,"parent probe adds MFD children");
	check(!mfd_probe_lock_held,"MFD registration from probe does not hold the parent lock");
	child=device_find_by_of_node(&f->name_node);
	check(child&&child->driver==&mfd_child_driver&&child->parent==f->parent,"node-name match creates a child device");
	check(child&&child->status==DEVICE_STOPPED&&mfd_child_probes==0,"MFD children wait for the normal probe pass");
	child=device_find_by_of_node(&f->compat_node);
	check(child&&child->driver==&mfd_child_driver&&child->parent==f->parent,"compatible match creates a child device");
	check(child&&child->of.match==&mfd_child_matches[0],"compatible child keeps its driver match data");
	check(device_find_by_of_node(&f->existing_node)==f->existing,"existing child node is not duplicated");
	check(list_count((list*)f->parent->children)==3,"overlapping compatible and name cells create each node once");
	check(!mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))&&
		list_count((list*)f->parent->children)==3,"repeated registration preserves the existing children");
	if((child=device_find_by_of_node(&f->name_node)))check(driver_call_probe(child)==0,"registered MFD child uses the normal probe entry point");
	mfd_remove_fail=true;
	check(mfd_remove_devices(f->parent)==EBUSY,"failed child teardown retains MFD ownership");
	check(!mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))&&
		list_count((list*)f->parent->children)<=3,"retry cannot duplicate an unpublished child retained after failure");
	mfd_remove_fail=false;
	check(mfd_remove_devices(f->parent)==0,"MFD children remove before their parent");
	check(!device_find_by_of_node(&f->name_node)&&!device_find_by_of_node(&f->compat_node),"MFD removal unregisters created children");
	check(device_find_by_of_node(&f->existing_node)==f->existing,"MFD removal leaves an existing child intact");
	check(mfd_child_removes==2,"failed child removal is retried once");
	check(mfd_add_devices(f->parent,mfd_unwind_cells,ARRAY_SIZE(mfd_unwind_cells))==ENOENT,"missing child driver fails the MFD transaction");
	check(!device_find_by_of_node(&f->unwind_good_node),"MFD add failure unwinds earlier children");
	check(mfd_add_devices(f->parent,mfd_unwind_cells,ARRAY_SIZE(mfd_unwind_cells))==ENOENT&&
		!device_find_by_of_node(&f->unwind_good_node),"partial add failure remains idempotent on retry");
	check(!mfd_remove_begin(f->parent),"reserve parent teardown before child cleanup");
	check(mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))==EBUSY,
		"parent teardown excludes child registration before unpublication");
	check(device_unregister(f->parent)==EBUSY,"concurrent parent removal cannot release another reservation");
	mfd_remove_end(f->parent);
	check(mfd_add_devices(f->parent,&mfd_parent_remove_cell,1)==0&&
		!mfd_snapshot_lifetime_selftest(f->parent),
		"probe snapshots retain MFD children until traversal completes");
	check(mfd_add_devices(f->parent,&mfd_parent_remove_cell,1)==0,"register a child for parent teardown");
	check(device_unregister(f->existing)==0,"remove a pre-existing child before its parent");
	check(device_unregister(f->parent)==0,"parent unregister removes MFD children first");
	check(mfd_remove_add==ENODEV,"parent remove callback cannot add children after unpublication");
	check(mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))==ENODEV,
		"unregistered parents cannot acquire new MFD children");
	check(!device_find_by_of_node(&f->parent_remove_node),"parent teardown unregisters its MFD children");
	r=0;
out:
	if(f->parent&&f->existing&&f->existing->parent)(void)device_unregister(f->existing);
	mfd_test_free_device(f->existing);
	if(f->parent&&f->parent->parent)(void)device_unregister(f->parent);
	mfd_test_free_device(f->parent);
	of_tree_destroy(f->tree);
	free(f->buffer);
	free(f);
	#undef check
	if(r)return r;
	if(failed)log_error("MFD self test: %u failed",failed);
	else log_info("MFD self test passed");
	return failed?EIO:0;
}

static int mfd_selftest(void){
	for(of_backend backend=OF_BACKEND_BLOB;backend<=OF_BACKEND_UNFLATTENED;backend++){
		int r=mfd_backend_selftest(backend);
		if(r)return r;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(mfd,"mfd","MFD child device framework",mfd_selftest,SELFTEST_DEFAULT);
