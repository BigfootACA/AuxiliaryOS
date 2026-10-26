/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mfd-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/mfd.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>

typedef struct mfd_fixture{
	fdt tree;
	void*buffer;
	device*parent;
	device*existing;
	int parent_node;
	int name_node;
	int compat_node;
	int existing_node;
	int unwind_good_node;
	int unwind_fail_node;
	int parent_remove_node;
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

static int mfd_test_tree(mfd_fixture*f){
	int root;
	f->buffer=zalloc(8192);
	if(!f->buffer)return ENOMEM;
	f->tree=f->buffer;
	if(fdt_create_empty_tree(f->tree,8192))return EINVAL;
	root=fdt_path_offset(f->tree,"/");
	f->parent_node=mfd_test_add_node(f->tree,root,"mfd-parent",NULL);
	if(f->parent_node<0)return EINVAL;
	f->name_node=mfd_test_add_node(f->tree,f->parent_node,"name-child@0",NULL);
	f->compat_node=mfd_test_add_node(f->tree,f->parent_node,"compat-child@1","test,mfd-compatible");
	f->existing_node=mfd_test_add_node(f->tree,f->parent_node,"existing-child@2",NULL);
	f->unwind_good_node=mfd_test_add_node(f->tree,f->parent_node,"unwind-good@3",NULL);
	f->unwind_fail_node=mfd_test_add_node(f->tree,f->parent_node,"unwind-fail@4",NULL);
	f->parent_remove_node=mfd_test_add_node(f->tree,f->parent_node,"parent-remove@5",NULL);
	if(f->name_node<0||f->compat_node<0||f->existing_node<0||
		f->unwind_good_node<0||f->unwind_fail_node<0||f->parent_remove_node<0)return EINVAL;
	f->parent_node=fdt_path_offset(f->tree,"/mfd-parent");
	f->name_node=fdt_path_offset(f->tree,"/mfd-parent/name-child@0");
	f->compat_node=fdt_path_offset(f->tree,"/mfd-parent/compat-child@1");
	f->existing_node=fdt_path_offset(f->tree,"/mfd-parent/existing-child@2");
	f->unwind_good_node=fdt_path_offset(f->tree,"/mfd-parent/unwind-good@3");
	f->unwind_fail_node=fdt_path_offset(f->tree,"/mfd-parent/unwind-fail@4");
	f->parent_remove_node=fdt_path_offset(f->tree,"/mfd-parent/parent-remove@5");
	return f->parent_node<0||f->name_node<0||f->compat_node<0||f->existing_node<0||
		f->unwind_good_node<0||f->unwind_fail_node<0||f->parent_remove_node<0?EINVAL:0;
}

static int mfd_selftest(void){
	mfd_fixture*f=zalloc(sizeof(*f));
	device*child;
	unsigned failed=0;
	int r;
	#define check(condition,message) do{if(!(condition)){failed++;log_error("FAIL: %s",message);}}while(0)
	if(!f)return ENOMEM;
	mfd_child_probes=0;
	mfd_child_removes=0;
	mfd_probe_lock_held=false;
	if((r=mfd_test_tree(f))!=0)goto out;
	f->parent=mfd_test_device(&mfd_parent_driver,"mfd-selftest-parent-device");
	if(!f->parent){r=ENOMEM;goto out;}
	of_node parent_of={.fdt=&f->tree,.node=f->parent_node};
	if((r=device_fill_of_node_with_parent(f->parent,&parent_of,0))!=0)goto out;
	if((r=device_register(drv_system,f->parent))!=0)goto out;
	f->existing=mfd_test_device(&mfd_child_driver,"mfd-selftest-existing-device");
	if(!f->existing){r=ENOMEM;goto out;}
	of_node existing_of={.fdt=&f->tree,.node=f->existing_node};
	if((r=device_fill_of_node_with_parent(f->existing,&existing_of,f->parent_node))!=0)goto out;
	if((r=device_register(f->parent,f->existing))!=0)goto out;
	check(driver_call_probe(f->parent)==0,"parent probe adds MFD children");
	check(!mfd_probe_lock_held,"MFD registration from probe does not hold the parent lock");
	child=device_find_by_node(f->tree,f->name_node);
	check(child&&child->driver==&mfd_child_driver&&child->parent==f->parent,"node-name match creates a child device");
	check(child&&child->status==DEVICE_STOPPED&&mfd_child_probes==0,"MFD children wait for the normal probe pass");
	child=device_find_by_node(f->tree,f->compat_node);
	check(child&&child->driver==&mfd_child_driver&&child->parent==f->parent,"compatible match creates a child device");
	check(child&&child->of.match==&mfd_child_matches[0],"compatible child keeps its driver match data");
	check(device_find_by_node(f->tree,f->existing_node)==f->existing,"existing child node is not duplicated");
	check(list_count((list*)f->parent->children)==3,"overlapping compatible and name cells create each node once");
	check(!mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))&&
		list_count((list*)f->parent->children)==3,"repeated registration preserves the existing children");
	if((child=device_find_by_node(f->tree,f->name_node)))check(driver_call_probe(child)==0,"registered MFD child uses the normal probe entry point");
	mfd_remove_fail=true;
	check(mfd_remove_devices(f->parent)==EBUSY,"failed child teardown retains MFD ownership");
	check(!mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))&&
		list_count((list*)f->parent->children)<=3,"retry cannot duplicate an unpublished child retained after failure");
	mfd_remove_fail=false;
	check(mfd_remove_devices(f->parent)==0,"MFD children remove before their parent");
	check(!device_find_by_node(f->tree,f->name_node)&&!device_find_by_node(f->tree,f->compat_node),"MFD removal unregisters created children");
	check(device_find_by_node(f->tree,f->existing_node)==f->existing,"MFD removal leaves an existing child intact");
	check(mfd_child_removes==2,"failed child removal is retried once");
	check(mfd_add_devices(f->parent,mfd_unwind_cells,ARRAY_SIZE(mfd_unwind_cells))==ENOENT,"missing child driver fails the MFD transaction");
	check(!device_find_by_node(f->tree,f->unwind_good_node),"MFD add failure unwinds earlier children");
	check(mfd_add_devices(f->parent,mfd_unwind_cells,ARRAY_SIZE(mfd_unwind_cells))==ENOENT&&
		!device_find_by_node(f->tree,f->unwind_good_node),"partial add failure remains idempotent on retry");
	check(!mfd_remove_begin(f->parent),"reserve parent teardown before child cleanup");
	check(mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))==EBUSY,
		"parent teardown excludes child registration before unpublication");
	check(device_unregister(f->parent)==EBUSY,"concurrent parent removal cannot release another reservation");
	mfd_remove_end(f->parent);
	check(mfd_add_devices(f->parent,&mfd_parent_remove_cell,1)==0,"register a child for parent teardown");
	check(device_unregister(f->existing)==0,"remove a pre-existing child before its parent");
	check(device_unregister(f->parent)==0,"parent unregister removes MFD children first");
	check(mfd_remove_add==ENODEV,"parent remove callback cannot add children after unpublication");
	check(mfd_add_devices(f->parent,mfd_test_cells,ARRAY_SIZE(mfd_test_cells))==ENODEV,
		"unregistered parents cannot acquire new MFD children");
	check(!device_find_by_node(f->tree,f->parent_remove_node),"parent teardown unregisters its MFD children");
	r=0;
out:
	if(f->parent&&f->existing&&f->existing->parent)(void)device_unregister(f->existing);
	mfd_test_free_device(f->existing);
	if(f->parent&&f->parent->parent)(void)device_unregister(f->parent);
	mfd_test_free_device(f->parent);
	free(f->buffer);
	free(f);
	#undef check
	if(r)return r;
	if(failed)log_error("MFD self test: %u failed",failed);
	else log_info("MFD self test passed");
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mfd,"mfd","MFD child device framework",mfd_selftest,SELFTEST_DEFAULT);
