/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/connections/i2c.h>
#include"../../drivers/connections/i2c/core/i2c-core-private.h"

#ifdef CONFIG_FULL_SELFTEST
static int pca954x_test_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	(void)adapter;
	(void)msgs;
	if(!done)return EINVAL;
	*done=num;
	return 0;
}

static uint32_t pca954x_test_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C;
}

static bool pca954x_test_assert(bool condition,const char*name,int*failed){
	log_info("I2C_BUSY_ROLLBACK %s: %s",condition?"PASS":"FAIL",name);
	if(!condition)(*failed)++;
	return condition;
}

int pca954x_test_busy_rollback(void){
	static const i2c_algorithm algo={
		.master_xfer=pca954x_test_xfer,
		.functionality=pca954x_test_functionality,
	};
	uint64_t*storage;
	fdt tree;
	of_node mux_node={0};
	i2c_adapter parent={.name="i2c-pca954x-test",.nr=-1,.algo=&algo};
	i2c_client*pca=NULL,*owner=NULL;
	i2c_adapter*child=NULL;
	void*child_data=NULL;
	int mux,channel,owned,r,child_nr=-1,failed=0;
	storage=zalloc(sizeof(*storage)*2048);
	if(!storage)return ENOMEM;
	tree=storage;
	if(fdt_create_empty_tree(tree,sizeof(*storage)*2048)){
		log_error("pca954x busy rollback FAIL: create FDT");
		free(storage);
		return EINVAL;
	}
	mux=fdt_add_subnode(tree,0,"mux@70");
	channel=fdt_add_subnode(tree,mux,"channel@0");
	if(mux<0||channel<0||fdt_setprop_u32(tree,channel,"reg",0)){
		log_error("pca954x busy rollback FAIL: create channel fixture");
		free(storage);
		return EINVAL;
	}
	mux=fdt_subnode_offset(tree,0,"mux@70");
	channel=fdt_subnode_offset(tree,mux,"channel@0");
	if(mux<0||channel<0){
		log_error("pca954x busy rollback FAIL: refresh channel fixture");
		free(storage);
		return EINVAL;
	}
	owned=fdt_add_subnode(tree,channel,"owned@40");
	if(owned<0||fdt_setprop_u32(tree,owned,"reg",0x40)){
		log_error("pca954x busy rollback FAIL: create owner fixture");
		free(storage);
		return EINVAL;
	}
	mux=fdt_subnode_offset(tree,0,"mux@70");
	if(mux<0){
		log_error("pca954x busy rollback FAIL: refresh mux fixture");
		free(storage);
		return EINVAL;
	}
	mux_node=(of_node){.fdt=&tree,.node=mux};
	parent.of_node=NULL;
	if((r=i2c_add_adapter(&parent))!=0){
		log_error("pca954x busy rollback FAIL: add parent adapter");
		free(storage);
		return r;
	}
	pca=zalloc(sizeof(*pca));
	if(!pca){
		i2c_del_adapter(&parent);
		free(storage);
		return ENOMEM;
	}
	strlcpy(pca->name,"pca9548",sizeof(pca->name));
	pca->adapter=&parent;
	pca->addr=0x70;
	pca->of_node=mux_node;
	pca->allocated=true;
	i2c_enumerate_test_hold_owner(true);
	i2c_mux_test_fail_after(1);
	r=i2c_register_client(pca);
	i2c_mux_test_fail_after(-1);
	i2c_enumerate_test_hold_owner(false);
	child=i2c_get_adapter(parent.nr+1);
	if(child){
		child_nr=child->nr;
		child_data=child->algo_data;
		i2c_put_adapter(child);
	}
	owner=child?i2c_find_client(child,0x40):NULL;
	pca954x_test_assert(r==0,"register pca954x rollback fixture",&failed);
	pca954x_test_assert(pca->driver!=NULL,
		"pca954x remains bound when child rollback is busy",&failed);
	pca954x_test_assert(pca->data!=NULL,
		"pca954x retains owner data for a retry",&failed);
	pca954x_test_assert(child&&child->registered,
		"mux retains the registered child adapter",&failed);
	pca954x_test_assert(owner&&owner->owned_users,
		"mux retains the busy child owner",&failed);
	if(owner)owner->owned_users=0,owner->dev=NULL;
	if(pca->driver){
		r=i2c_unregister_client(pca);
		pca954x_test_assert(r==0,
			"pca954x retry removes children after owner release",&failed);
		pca=NULL;
	}else{
		if(child&&child->registered){
			r=i2c_del_adapter(child);
			pca954x_test_assert(r==0,
				"clean up the pre-fix retained child adapter",&failed);
			free(child_data);
		}
		r=i2c_unregister_client(pca);
		pca954x_test_assert(r==0,
			"unregister the failed pca954x client",&failed);
		pca=NULL;
	}
	if(child_nr>=0){
		i2c_adapter*held=i2c_get_adapter(child_nr);
		pca954x_test_assert(!held,
			"busy rollback leaves no child after final teardown",&failed);
		if(held)i2c_put_adapter(held);
	}
	if(parent.registered){
		r=i2c_del_adapter(&parent);
		pca954x_test_assert(r==0,
			"remove the pca954x rollback parent adapter",&failed);
	}
	free(storage);
	return failed?EIO:0;
}
#endif
