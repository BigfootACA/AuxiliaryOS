/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "fdt-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>

typedef struct driver_lifecycle_state{
	unsigned probes;
	unsigned removes;
	unsigned remove_failures;
	bool remove_locked;
	bool remove_published;
}driver_lifecycle_state;

static int driver_lifecycle_probe(device*dev){
	driver_lifecycle_state*state=dev?dev->data:NULL;
	if(!state)return EINVAL;
	state->probes++;
	return 0;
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

static int driver_lifecycle_selftest(void){
	device*ordinary=NULL,*retry=NULL,*parent=NULL,*child=NULL;
	driver_lifecycle_state*state;
	int failed=0,r;
	#define check(condition,message) do{ \
		if(!(condition)){ \
			failed++; \
			log_error("driver self-test: %s",message); \
		} \
	}while(0)

	ordinary=driver_lifecycle_device("driver-selftest-ordinary");
	check(ordinary!=NULL,"allocate an ordinary device");
	if(ordinary){
		state=ordinary->data;
		check(device_register(drv_system,ordinary)==0&&driver_call_probe(ordinary)==0,"register and probe an ordinary device");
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
		check(device_register(drv_system,parent)==0&&device_register(parent,child)==0,"register a parent-child device pair");
		check(device_unregister(parent)==EBUSY,"refuse to unregister a parent with a child");
		check(device_unregister(child)==0&&device_unregister(parent)==0,"unregister children before their parent");
		check(
			((driver_lifecycle_state*)child->data)->removes==0&&((driver_lifecycle_state*)parent->data)->removes==0,
			"stopped devices do not invoke remove callbacks"
		);
	}

	driver_lifecycle_dispose(child);
	driver_lifecycle_dispose(parent);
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

static int fdt_selftest(void){
	uint64_t storage[128];
	fdt32_t reg[]={cpu_to_fdt32(0x12340000),cpu_to_fdt32(0x1000)};
	fdt32_t values[]={cpu_to_fdt32(0x11223344),cpu_to_fdt32(0x55667788)};
	uint64_t base=0,size=0;
	uint32_t value=0;
	int root,bus,node,r;
	if((r=fdt_create_empty_tree(storage,sizeof(storage)))<0)goto fail;
	root=fdt_path_offset(storage,"/");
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
	if(driver_lifecycle_selftest()!=0)return EIO;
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
