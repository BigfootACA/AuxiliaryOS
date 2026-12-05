/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "hwspinlock-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/soc/hwspinlock.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/task/sync.h>
#include<kernel/core/regmap.h>

#define TEST_BASE_ID 0x7f00

struct mock_hwspinlock{
	unsigned value;
};

static int mock_trylock(hwspinlock*lock){
	struct mock_hwspinlock*mock=lock?lock->priv:NULL;
	unsigned expected=0;
	return mock&&__atomic_compare_exchange_n(&mock->value,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
}

static void mock_unlock(hwspinlock*lock){
	struct mock_hwspinlock*mock=lock?lock->priv:NULL;
	if(mock)__atomic_store_n(&mock->value,0,__ATOMIC_RELEASE);
}

static const hwspinlock_ops mock_ops={
	.trylock=mock_trylock,
	.unlock=mock_unlock,
};

/* Like qcom-hwspinlock over a syscon: the lock word is reached through regmap. */
static int regmap_trylock(hwspinlock*lock){
	uint32_t owner=0;
	if(regmap_write(lock->priv,0,1)||regmap_read(lock->priv,0,&owner))return 0;
	return owner==1;
}

static void regmap_unlock(hwspinlock*lock){
	(void)regmap_write(lock->priv,0,0);
}

static const hwspinlock_ops regmap_ops={
	.trylock=regmap_trylock,
	.unlock=regmap_unlock,
};

static int regmap_lock_selftest(void){
	static const regmap_config config={.reg_bits=32,.val_bits=32,.reg_stride=4};
	uint32_t word[1]={0};
	device dev={0};
	hwspinlock_device*bank=zalloc(sizeof(*bank)+sizeof(hwspinlock));
	regmap*map=regmap_init_mmio(&dev,word,sizeof(word),&config);
	unsigned warnings;
	int failed=0,r;
	if(!bank||!map){
		free(bank);
		if(map)(void)regmap_exit(map);
		log_error("failed: regmap lock setup");
		return 1;
	}
	bank->lock[0].priv=map;
	if(hwspin_lock_register(bank,&dev,&regmap_ops,-1,1)){
		free(bank);
		(void)regmap_exit(map);
		log_error("failed: regmap lock register");
		return 1;
	}
	if(hwspin_lock_request_specific((unsigned)bank->base_id)!=&bank->lock[0]){
		(void)hwspin_lock_unregister(bank);
		free(bank);
		(void)regmap_exit(map);
		log_error("failed: regmap lock request");
		return 1;
	}
	warnings=might_sleep_warning_count();
	r=hwspin_lock_timeout(&bank->lock[0],1);
	if(!r)hwspin_unlock(&bank->lock[0]);
	if(r||might_sleep_warning_count()!=warnings||word[0]!=0){
		failed++;
		log_error("failed: an MMIO regmap must not sleep inside a hardware lock "
			"(lock %d, warnings %u, word %u)",r,might_sleep_warning_count()-warnings,word[0]);
	}
	(void)hwspin_lock_free(&bank->lock[0]);
	(void)hwspin_lock_unregister(bank);
	free(bank);
	(void)regmap_exit(map);
	return failed;
}

static int hwspinlock_selftest(void){
	uint64_t fdt_storage[256];
	fdt tree=fdt_storage,holder=tree;
	fdt32_t spec[2]={cpu_to_fdt32(1),cpu_to_fdt32(1)};
	struct mock_hwspinlock mock[2]={{0}};
	hwspinlock_device*bank=NULL,*overlap=NULL;
	device provider={0};
	const driver consumer_driver={.id="hwspinlock-selftest-consumer"};
	device*consumer=NULL;
	hwspinlock*lock=NULL;
	uintn_t irq_flags,outer_flags;
	int root,provider_node,consumer_node,failed=0,r;
	bool registered=false,overlap_registered=false;
	#define check(c) do{ \
		if(!(c)){ \
			failed++; \
			log_error("failed: %s",#c); \
		} \
	}while(0)
	bank=zalloc(sizeof(*bank)+sizeof(hwspinlock)*ARRAYLEN(mock));
	overlap=zalloc(sizeof(*overlap)+sizeof(hwspinlock));
	if(!bank||!overlap){
		failed++;
		goto out;
	}
	for(unsigned i=0;i<ARRAYLEN(mock);i++)bank->lock[i].priv=&mock[i];
	if(fdt_create_empty_tree(tree,sizeof(fdt_storage))<0){
		failed++;
		goto out;
	}
	root=fdt_path_offset(tree,"/");
	provider_node=fdt_add_subnode(tree,root,"hwlock@1000");
	if(provider_node<0||fdt_setprop_u32(tree,provider_node,"phandle",1)<0||
		fdt_setprop_u32(tree,provider_node,"#hwlock-cells",1)<0){failed++;goto out;}
	consumer_node=fdt_add_subnode(tree,root,"consumer");
	if(
		consumer_node<0||fdt_setprop(tree,consumer_node,"hwlocks",spec,sizeof(spec))<0||
		fdt_setprop_string(tree,consumer_node,"hwlock-names","test")<0
	){
		failed++;goto out;
	}
	provider_node=fdt_path_offset(tree,"/hwlock@1000");
	consumer_node=fdt_path_offset(tree,"/consumer");
	provider.of=(of_node){.fdt=&holder,.node=provider_node};
	provider.status=DEVICE_STARTED;
	consumer=device_create_by_driver(&consumer_driver);
	if(!consumer){failed++;goto out;}
	strlcpy(consumer->id,"hwspinlock-selftest-consumer",sizeof(consumer->id));
	consumer->of=(of_node){.fdt=&holder,.node=consumer_node};
	if(device_register(drv_system,consumer)){failed++;goto out;}
	consumer->probe_running=true;
	check(of_hwspin_lock_get_id(&consumer->of,0)==-EPROBE_DEFER);
	check(consumer->defer_reason&&!strcmp(consumer->defer_reason,"hwlocks")&&
		consumer->defer_node.node==provider_node);
	consumer->probe_running=false;
	r=hwspin_lock_register(bank,&provider,&mock_ops,TEST_BASE_ID,ARRAYLEN(mock));
	check(r==0);
	if(r)goto out;
	registered=true;
	check(hwspin_lock_register(overlap,&provider,&mock_ops,TEST_BASE_ID+1,1)==EEXIST);
	check(of_hwspin_lock_get_id(&(of_node){.fdt=&holder,.node=consumer_node},0)==TEST_BASE_ID+1);
	check(of_hwspin_lock_get_id_by_name(
		&(of_node){.fdt=&holder,.node=consumer_node},"test")==TEST_BASE_ID+1);
	lock=hwspin_lock_request_specific(TEST_BASE_ID);
	check(lock==&bank->lock[0]);
	check(hwspin_lock_request_specific(TEST_BASE_ID)==NULL&&errno==EBUSY);
	if(lock){
		check(hwspin_trylock(lock)==0);
		check(hwspin_trylock(lock)==EBUSY);
		hwspin_unlock(lock);
		mock[0].value=1;
		check(hwspin_lock_timeout(lock,1)==ETIMEDOUT);
		mock[0].value=0;
		outer_flags=irq_save();
		check(hwspin_lock_timeout_irqsave(lock,1,&irq_flags)==0);
		if(spinlock_locked(&lock->lock))hwspin_unlock_irqrestore(lock,irq_flags);
		check(!irq_enabled());
		irq_restore(outer_flags);
		check(hwspin_lock_unregister(bank)==EBUSY);
		check(hwspin_lock_free(lock)==0);
		lock=NULL;
	}
	check(hwspin_lock_unregister(bank)==0);
	registered=false;
	check(hwspin_lock_request_specific(TEST_BASE_ID)==NULL&&errno==ENOENT);
	r=hwspin_lock_register(overlap,&provider,&mock_ops,-1,1);
	check(r==0&&overlap->base_id>=0);
	if(!r){
		overlap_registered=true;
		check(hwspin_lock_unregister(overlap)==0);
		overlap_registered=false;
	}
	failed+=regmap_lock_selftest();
	out:
	if(consumer){
		consumer->probe_running=false;
		if(consumer->parent)(void)device_unregister(consumer);
		free(consumer);
	}
	if(lock&&spinlock_locked(&lock->lock))hwspin_unlock(lock);
	if(lock)hwspin_lock_free(lock);
	if(registered)hwspin_lock_unregister(bank);
	if(overlap_registered)hwspin_lock_unregister(overlap);
	free(overlap);
	free(bank);
	if(failed)log_error("hwspinlock self-test: %d failures",failed);
	else log_info("hwspinlock self-test: all checks passed");
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hwspinlock,"hwspinlock","hwspinlock self test",hwspinlock_selftest,SELFTEST_DEFAULT);
