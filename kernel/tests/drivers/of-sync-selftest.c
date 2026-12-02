/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "of-sync-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-sync.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/base/bus-private.h"

static driver of_sync_driver={
	.id="of-sync-test",.name="OF sync test",.type=DRIVER_GENERIC,
};
REGISTER_DRIVER(of_sync_driver);

static size_t sync_index(const of_phandle_args*args,void*data){
	(void)data;
	return args->args_count==1&&args->args[0]==0?0:SIZE_MAX;
}

static void sync_notify(size_t index,void*data){
	if(!index)(*(unsigned*)data)++;
}

static device*make_device(device*parent,of_node*node,const char*id,bool bound){
	device*dev=device_create_by_driver(&of_sync_driver);
	if(!dev)return NULL;
	int r=device_fill_of_node(dev,node);
	if(!r){
		strlcpy(dev->id,id,sizeof(dev->id));
		if(bound)dev->status=DEVICE_STARTED;
		r=device_register(parent,dev);
	}
	if(!r)return dev;
	device_mem_free_all(dev);free(dev->data);free(dev);
	errno=r;
	return NULL;
}

static int free_device(device*dev){
	if(!dev)return 0;
	int r=device_unregister(dev);
	if(r)return r;
	device_mem_free_all(dev);free(dev->data);free(dev);
	return 0;
}

static int backend_test(of_backend backend){
	fdt blob=zalloc(4096);
	of_tree*tree=NULL;
	device*root=NULL,*supplier=NULL,*consumer=NULL;
	device_sync_provider*provider=NULL;
	unsigned calls=0;
	int r=ENOMEM;
	if(!blob)return r;
	if(fdt_create_empty_tree(blob,4096)){r=EINVAL;goto out;}
	int node=fdt_add_subnode(blob,0,"supplier");
	if(node<0||fdt_setprop_u32(blob,node,"phandle",1)||
	   fdt_setprop_u32(blob,node,"#power-domain-cells",1)){r=EINVAL;goto out;}
	node=fdt_add_subnode(blob,0,"consumer");
	fdt32_t reference[]={cpu_to_fdt32(1),0};
	if(node<0||fdt_setprop(blob,node,"power-domains",reference,sizeof(reference))){r=EINVAL;goto out;}
	tree=of_tree_create(blob,backend);
	if(!tree){r=errno?:ENOMEM;goto out;}
	of_node root_node,supplier_node,consumer_node;
	if(of_tree_get_root(tree,&root_node)||of_get_child_by_name(&root_node,"supplier",&supplier_node)||
	   of_get_child_by_name(&root_node,"consumer",&consumer_node)){r=EINVAL;goto out;}
	if(backend==OF_BACKEND_UNFLATTENED){
		reference[0]=0;
		if(fdt_setprop_inplace(blob,node,"power-domains",reference,sizeof(reference))){r=EINVAL;goto out;}
	}
	root=make_device(drv_system,&root_node,"of-sync-root",true);
	if(!root){r=errno?:ENOMEM;goto out;}
	supplier=make_device(root,&supplier_node,"of-sync-supplier",true);
	if(!supplier){r=errno?:ENOMEM;goto out;}
	consumer=make_device(root,&consumer_node,"of-sync-consumer",false);
	if(!consumer){r=errno?:ENOMEM;goto out;}
	provider=device_sync_register(supplier,&supplier->of,"power-domains",1,sync_index,sync_notify,&calls);
	if(!provider){r=errno?:ENOMEM;goto out;}
	device_sync_enable(true);
	device_sync_flush();
	if(calls){r=EIO;goto out;}
	spinlock_lock(&consumer->lock);
	consumer->status=DEVICE_STARTED;
	spinlock_unlock(&consumer->lock);
	device_sync_state_changed(consumer);
	device_sync_flush();
	if(calls!=1){r=EIO;goto out;}
	device_sync_state_changed(consumer);
	device_sync_flush();
	r=calls==1?0:EIO;
out:
	device_sync_unregister(provider);
	int cleanup=free_device(consumer);
	if(!cleanup)cleanup=free_device(supplier);
	if(!cleanup)cleanup=free_device(root);
	device_sync_flush();
	if(cleanup)return cleanup;
	of_tree_destroy(tree);free(blob);
	log_debug("backend %u: consumer-gated synchronization %s",backend,r?"FAIL":"PASS");
	return r;
}

static int of_sync_selftest(void){
	for(of_backend backend=OF_BACKEND_BLOB;backend<=OF_BACKEND_UNFLATTENED;backend++){
		int r=backend_test(backend);
		if(r)return r;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(of_sync,"of-sync","OF backend synchronization",of_sync_selftest,SELFTEST_EXPLICIT);
