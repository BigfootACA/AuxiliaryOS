/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * I2C adapter, client and driver core
 *
 */

#include "i2c-core-private.h"
#include <kernel/task/task-api.h>
#include<kernel/core/of-tree.h>

spinlock i2c_lock=spinlock_initiator;
i2c_adapter *i2c_adapters;
i2c_client*clients;
i2c_driver*i2c_drivers;
static int next_adapter_nr;
#ifdef CONFIG_FULL_SELFTEST
static int enumerate_test_fail_after=-1;
static bool enumerate_test_hold_owner;

void i2c_enumerate_test_fail_after(int children){
	enumerate_test_fail_after=children;
}

void i2c_enumerate_test_hold_owner(bool hold){
	enumerate_test_hold_owner=hold;
}
#endif

bool i2c_of_node_absent(of_node*node){
	bool absent=false;
	if(!node)return false;
	spinlock_lock(&i2c_lock);
	for(i2c_client*client=clients;client&&!absent;client=client->next)
		absent=client->absent&&of_node_equal(&client->of_node,node);
	spinlock_unlock(&i2c_lock);
	return absent;
}

static int detach_client_locked(
	i2c_client*client,i2c_driver**drv,bool*allocated
){
	i2c_client**at;
	for(at=&clients;*at&&*at!=client;at=&(*at)->next);
	if(!*at)return ENOENT;
	if (client->owned_users || client->dev)
		return EBUSY;
	if(client->probing)return EBUSY;
	*at=client->next;
	client->next=NULL;
	client->registered=false;
	client->deferred=false;
	client->absent=false;
	*drv=client->driver;
	client->driver=NULL;
	client->id=NULL;
	client->of_match=NULL;
	*allocated=client->allocated;
	return 0;
}

static void finish_detached_client(i2c_client*client,bool allocated){
	if(allocated)free(client);
}

static const i2c_device_id*match_id(i2c_driver*drv,i2c_client*client){
	const i2c_device_id*id;
	if(!drv->id_table)return NULL;
	for(id=drv->id_table;id->name[0];id++)
		if(strcmp(id->name,client->name)==0)return id;
	return NULL;
}

static const of_match*match_of(i2c_driver*drv,i2c_client*client){
	int i,len;
	const char*compatible;
	const of_match*match;
	fdt f=of_node_get_fdt(&client->of_node);
	if(!f||!drv->of_match_table)return NULL;
	for(i=0;(compatible=fdt_stringlist_get(f,client->of_node.node,"compatible",i,&len));i++){
		if(len<=0)continue;
		for(match=drv->of_match_table;match->compatible;match++)
			if(strlen(match->compatible)==(size_t)len&&strncmp(match->compatible,compatible,len)==0)return match;
	}
	return NULL;
}

static bool client_matches(i2c_driver*drv,i2c_client*client,const i2c_device_id**id,const of_match**of){
	if(drv->probe_addr&&drv->probe_addr!=client->addr)return false;
	*of=match_of(drv,client);
	*id=match_id(drv,client);
	return *of||*id;
}

static bool driver_tried(i2c_driver *const *tried, size_t count, i2c_driver *drv){
	for(size_t i=0;i<count;i++)
		if(tried[i]==drv)return true;
	return false;
}

static int bind_client_once(i2c_client*client){
	i2c_driver*stack_tried[16];
	i2c_driver**tried=stack_tried;
	size_t tried_count=0,tried_cap=ARRAY_SIZE(stack_tried);
	bool saw_defer=false;
	bool saw_absent=false;
	bool saw_other=false;
	int last_err=0;
	int r;
	i2c_driver*drv;
	const of_match*of;
	const i2c_device_id*id;
	spinlock_lock(&i2c_lock);
	if (!client->registered || client->driver || client->dev ||
	    client->owned_users || client->probing || !client->adapter ||
	    client->adapter->unregistering ||
	    i2c_remote_addr_busy_locked(client->adapter, client->addr)) {
		spinlock_unlock(&i2c_lock);
		return 0;
	}
	/* Keep client->probing held across all driver probes and array growth so
	 * concurrent unregistration or adapter removal cannot free the client. */
	client->probing=true;
	for(;;){
		if (!client->registered || client->driver || client->dev ||
		    client->owned_users || !client->adapter ||
		    client->adapter->unregistering ||
		    i2c_remote_addr_busy_locked(client->adapter, client->addr)) {
			client->probing=false;
			spinlock_unlock(&i2c_lock);
			if(tried!=stack_tried)free(tried);
			return 0;
		}
		for(drv=i2c_drivers;drv;drv=drv->next){
			if(!drv->registered||driver_tried(tried,tried_count,drv))continue;
			if(client_matches(drv,client,&id,&of))break;
		}
		if(!drv){
			if(tried_count){
				client->deferred=saw_defer;
				client->absent=!saw_defer&&saw_absent&&!saw_other;
			}
			client->probing=false;
			spinlock_unlock(&i2c_lock);
			if(tried!=stack_tried)free(tried);
			return last_err;
		}
		if(tried_count==tried_cap){
			size_t new_cap=tried_cap*2U;
			i2c_driver**grown;
			spinlock_unlock(&i2c_lock);
			grown=realloc(tried==stack_tried?NULL:tried,new_cap*sizeof(*grown));
			spinlock_lock(&i2c_lock);
			if(!grown){
				client->deferred=saw_defer;
				client->absent=false;
				client->probing=false;
				spinlock_unlock(&i2c_lock);
				if(tried!=stack_tried)free(tried);
				return ENOMEM;
			}
			if(tried==stack_tried)
				memcpy(grown,stack_tried,tried_count*sizeof(*grown));
			tried=grown;
			tried_cap=new_cap;
			continue;
		}
		tried[tried_count++]=drv;
		client->driver=drv;
		client->id=id;
		client->of_match=of;
		spinlock_unlock(&i2c_lock);
		if(drv->probe)r=drv->probe(client,id);
		else r=0;
		spinlock_lock(&i2c_lock);
		if(!r&&drv->registered){
			client->deferred=false;
			client->absent=false;
			client->probing=false;
			spinlock_unlock(&i2c_lock);
			if(tried!=stack_tried)free(tried);
			return 0;
		}
		client->driver=NULL;
		client->id=NULL;
		client->of_match=NULL;
		last_err=r;
		if(r==EPROBE_DEFER)saw_defer=true;
		else if(r==ENODEV)saw_absent=true;
		else saw_other=true;
	}
}

/*
 * As Linux retries deferred probes after any successful bind, a client that
 * waited on a sibling (a backlight on its follower) is retried here.
 */
static size_t retry_deferred_clients(void){
	static bool retrying,again;
	i2c_client*client;
	size_t bound=0;
	bool progress;
	spinlock_lock(&i2c_lock);
	if(retrying){
		again=true;
		spinlock_unlock(&i2c_lock);
		return 0;
	}
	retrying=true;
	spinlock_unlock(&i2c_lock);
	do{
		progress=false;
		spinlock_lock(&i2c_lock);
		again=false;
		spinlock_unlock(&i2c_lock);
		for(client=clients;client;client=client->next){
			if(!__atomic_load_n(&client->deferred,__ATOMIC_ACQUIRE))continue;
			if(!bind_client_once(client)&&client->driver)progress=true,bound++;
		}
		spinlock_lock(&i2c_lock);
		progress|=again;
		if(!progress)retrying=false;
		spinlock_unlock(&i2c_lock);
	}while(progress);
	return bound;
}

/* Clients deferred on something other than an I2C sibling: storage for firmware, a platform supplier. */
REGISTER_DEFERRED_RETRY(i2c,retry_deferred_clients);

int i2c_bind_client(i2c_client*client){
	int r=bind_client_once(client);
	bool bound;
	spinlock_lock(&i2c_lock);
	bound=!r&&client->driver;
	spinlock_unlock(&i2c_lock);
	if(bound)(void)retry_deferred_clients();
	return r;
}

static int unbind_client(i2c_client*client){
	i2c_client*it;
	i2c_driver*drv;
	int r;
	spinlock_lock(&i2c_lock);
	for(it=clients;it&&it!=client;it=it->next);
	if(!it||!client->registered)r=ENOENT;
	else if (client->owned_users || client->dev)
		r = EBUSY;
	else if(client->probing)r=EBUSY;
	else client->probing=true,drv=client->driver,r=0;
	spinlock_unlock(&i2c_lock);
	if(unlikely(r))return r;
	if(drv&&drv->remove)r=drv->remove(client);
	else r=0;
	spinlock_lock(&i2c_lock);
	client->probing=false;
	if(!r)client->driver=NULL,client->id=NULL,client->of_match=NULL;
	spinlock_unlock(&i2c_lock);
	return r;
}

uint32_t i2c_get_functionality(i2c_adapter*adap){
	if(unlikely(!adap||!adap->algo))return 0;
	if(adap->algo->functionality)return adap->algo->functionality(adap);
	if(adap->algo->master_xfer)return I2C_FUNC_I2C;
	return 0;
}

i2c_adapter*i2c_get_adapter(int nr){
	i2c_adapter*adap;
	spinlock_lock(&i2c_lock);
	for (adap = i2c_adapters; adap && adap->nr != nr; adap = adap->next)
		;
	if(adap&&adap->registered&&!adap->unregistering)adap->users++;
	else adap=NULL;
	spinlock_unlock(&i2c_lock);
	return adap;
}

void i2c_put_adapter(i2c_adapter*adap){
	i2c_adapter_release_fn release=NULL;
	if(!adap)return;
	spinlock_lock(&i2c_lock);
	if(adap->users)adap->users--;
	if(!adap->users&&adap->release_pending&&adap->release_ready){
		release=adap->release;
		adap->release_pending=false;
	}
	spinlock_unlock(&i2c_lock);
	if(release)release(adap);
}

int i2c_finalize_adapter(i2c_adapter*adap){
	i2c_adapter_release_fn release=NULL;
	int r=0;
	if(unlikely(!adap))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	if(adap->registered||!adap->release||!adap->release_pending)r=EINVAL;
	else if(adap->release_ready)r=EALREADY;
	else{
		adap->release_ready=true;
		if(!adap->users){
			adap->release_pending=false;
			release=adap->release;
		}
	}
	spinlock_unlock(&i2c_lock);
	if(unlikely(r))return r;
	if(release)release(adap);
	return 0;
}

bool i2c_addr_busy(i2c_adapter*adap,uint16_t addr){
	i2c_client*client;
	bool busy=false;
	spinlock_lock(&i2c_lock);
	for(client=clients;client;client=client->next)
		if (client->registered && (client->driver || client->owned_users) &&
		    client->adapter == adap && client->addr == addr) {
			busy=true;
			break;
		}
	busy = busy || i2c_remote_addr_busy_locked(adap, addr);
	spinlock_unlock(&i2c_lock);
	return busy;
}

int i2c_transfer(i2c_adapter*adap,i2c_msg*msgs,int num,int*done){
	return i2c_transfer_ex(adap,msgs,num,done,NULL);
}

static bool i2c_transfer_admit(i2c_adapter*adap,task*caller){
	bool admitted=false;
	spinlock_lock(&i2c_lock);
	if(adap->registered&&(!adap->unregistering||
		(adap->remove_task&&adap->remove_task==caller))){
		if(!adap->transfer_users)completion_reinit(&adap->transfer_idle);
		adap->transfer_users++;
		admitted=true;
	}
	spinlock_unlock(&i2c_lock);
	return admitted;
}

static void i2c_transfer_release(i2c_adapter*adap){
	bool idle=false;
	spinlock_lock(&i2c_lock);
	if(adap->transfer_users&&!--adap->transfer_users)idle=true;
	spinlock_unlock(&i2c_lock);
	if(idle)complete_all(&adap->transfer_idle);
}

static void i2c_wait_transfers(i2c_adapter*adap){
	for(;;){
		spinlock_lock(&i2c_lock);
		bool idle=!adap->transfer_users;
		spinlock_unlock(&i2c_lock);
		if(idle)return;
		(void)wait_for_completion(&adap->transfer_idle);
	}
}

int i2c_transfer_ex(i2c_adapter*adap,i2c_msg*msgs,int num,int*done,
	const struct i2c_transfer_policy*policy){
	uint32_t functions;
	uint64_t started=0;
	uint16_t protocol_flags=I2C_M_NO_RD_ACK|I2C_M_IGNORE_NAK|
		I2C_M_REV_DIR_ADDR|I2C_M_STOP;
	uint16_t valid_flags=I2C_M_RD|I2C_M_TEN|I2C_M_DMA_SAFE|
		I2C_M_RECV_LEN|protocol_flags|I2C_M_NOSTART;
	unsigned retry_limit,timeout_ms;
	bool timed;
	task*caller;
	int i,r,tries;
	if(unlikely(!done))RET(EINVAL);
	*done=0;
	if(unlikely(!adap||!msgs||num<=0))RET(EINVAL);
	caller=task_current();
	if(unlikely(!i2c_transfer_admit(adap,caller)))RET(ENODEV);
	if(unlikely(!adap->algo||!adap->algo->master_xfer)){
		i2c_transfer_release(adap);
		RET(ENODEV);
	}
	functions=i2c_get_functionality(adap);
	for(i=0;i<num;i++){
		if(unlikely(msgs[i].flags&~valid_flags))goto invalid;
		if(unlikely((msgs[i].flags&I2C_M_TEN)&&!(functions&I2C_FUNC_10BIT_ADDR)))goto unsupported;
		if(unlikely(msgs[i].addr>((msgs[i].flags&I2C_M_TEN)?0x3ff:0x7f)))
			goto invalid;
		if(unlikely((msgs[i].flags&protocol_flags)&&!(functions&I2C_FUNC_PROTOCOL_MANGLING)))goto unsupported;
		if(unlikely((msgs[i].flags&I2C_M_NOSTART)&&!(functions&I2C_FUNC_NOSTART)))goto unsupported;
		if(unlikely((msgs[i].flags&I2C_M_RECV_LEN)&&!(functions&I2C_FUNC_SMBUS_READ_BLOCK_DATA)))goto unsupported;
		if(unlikely(msgs[i].len&&!msgs[i].buf))goto invalid;
	}
	if(unlikely((r=mutex_lock(&adap->bus_lock))!=0))goto out;
	spinlock_lock(&i2c_lock);
	bool admitted=adap->registered&&
		(!adap->unregistering||
		(adap->remove_task&&adap->remove_task==caller));
	spinlock_unlock(&i2c_lock);
	if(unlikely(!admitted)){
		mutex_unlock(&adap->bus_lock);
		r=ENODEV;
		goto out;
	}
	timed=timer_is_initialized();
	if(timed)started=timer_read_milliseconds();
	timeout_ms=policy&&policy->timeout_set?policy->timeout_ms:adap->timeout_ms;
	retry_limit=policy&&policy->retries_set?policy->retries:
		(unsigned)adap->retries;
	for(tries=0;;tries++){
		*done=0;
		r=adap->algo->master_xfer(adap,msgs,num,done);
		if(r!=EAGAIN||tries>=retry_limit)break;
		if(!timeout_ms||(timed&&
			timer_read_milliseconds()-started>=timeout_ms))break;
	}
	mutex_unlock(&adap->bus_lock);
	if(unlikely(r!=0)){
		*done=0;
		goto out;
	}
	if(unlikely(*done<0||*done>num)){
		*done=0;
		r=EIO;
	}
	out:
	i2c_transfer_release(adap);
	return r;
	invalid:
	r=EINVAL;
	goto out;
	unsupported:
	r=ENOTSUP;
	goto out;
}

static int enumerate_children(i2c_adapter*adap){
	int off;
	uint32_t addr;
	const char*name;
	i2c_client*client;
	fdt f;
	if(!adap->of_node||(f=of_node_get_fdt(adap->of_node))==NULL)return 0;
	if((off=fdt_first_subnode(f,adap->of_node->node))<0)return 0;
	do{
#ifdef CONFIG_FULL_SELFTEST
		if(enumerate_test_fail_after==0)return ENOMEM;
		if(enumerate_test_fail_after>0)enumerate_test_fail_after--;
#endif
		int len=0;
		if(!fdt_is_enabled(f,off))continue;
		if(fdt_getprop_u32(f,off,"reg",0,&addr)<0||addr>0x7f)continue;
		name=fdt_stringlist_get(f,off,"compatible",0,&len);
		if(!name||len<=0)name=fdt_get_name(f,off,&len);
		if(!name||len<=0)continue;
		if(i2c_find_client(adap,(uint16_t)addr))continue;
		if(unlikely(!(client=zalloc(sizeof(*client)))))return ENOMEM;
		strncpy(client->name,name,MIN((size_t)len,sizeof(client->name)-1));
		client->addr=(uint16_t)addr;
		client->adapter=adap;
		client->of_node.fdt=adap->of_node->fdt;
		client->of_node.node=off;
		client->allocated=true;
		if(i2c_register_client(client)!=0){
			free(client);
			if(errno)return errno;
			return EIO;
		}
	#ifdef CONFIG_FULL_SELFTEST
		if(enumerate_test_hold_owner){
			client->owned_users=1;
			client->dev=(device*)1;
		}
	#endif
	}while((off=fdt_next_subnode(f,off))>=0);
	return 0;
}

int i2c_add_adapter(i2c_adapter*adap){
	int r;
	i2c_adapter*it,**at;
	if(unlikely(!adap||!adap->algo||!adap->algo->master_xfer))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	if(adap->registered){
		spinlock_unlock(&i2c_lock);
		RET(EALREADY);
	}
	if(unlikely(adap->nr>0xfffff||(adap->nr<0&&next_adapter_nr>0xfffff))){
		spinlock_unlock(&i2c_lock);
		if(adap->nr<0)RET(ENOSPC);
		RET(EINVAL);
	}
	for (it = i2c_adapters; it; it = it->next)
		if (it == adap || (adap->nr >= 0 && it->nr == adap->nr))
			break;
	if(it){
		spinlock_unlock(&i2c_lock);
		RET(EEXIST);
	}
	if(adap->nr<0)adap->nr=next_adapter_nr++;
	else if(adap->nr>=next_adapter_nr)next_adapter_nr=adap->nr+1;
	mutex_init(&adap->bus_lock,adap->name);
	if(!adap->timeout_ms)adap->timeout_ms=1000;
	adap->users=0,adap->transfer_users=0,adap->unregistering=false;
	adap->remove_task=NULL;
	adap->release_pending=adap->release_ready=false;
	completion_init(&adap->transfer_idle,"i2c-transfer-idle");
	adap->next = i2c_adapters;
	i2c_adapters = adap;
	adap->registered = false;
	spinlock_unlock(&i2c_lock);
	if(unlikely((r=i2c_dev_add_adapter(adap))!=0)){
		spinlock_lock(&i2c_lock);
		for (at = &i2c_adapters; *at && *at != adap; at = &(*at)->next)
			;
		if(*at)*at=adap->next;
		adap->next=NULL,adap->registered=false;
		spinlock_unlock(&i2c_lock);
		return r;
	}
	spinlock_lock(&i2c_lock);
	adap->registered = true;
	spinlock_unlock(&i2c_lock);
	if((r=i2c_bus_add_adapter(adap))){
		spinlock_lock(&i2c_lock);
		for (at = &i2c_adapters; *at && *at != adap; at = &(*at)->next)
			;
		if(*at)*at=adap->next;
		adap->next=NULL;
		adap->registered=false;
		spinlock_unlock(&i2c_lock);
		(void)i2c_dev_remove_adapter(adap);
		return r;
	}
	if((r=enumerate_children(adap))){
		/* A busy owner keeps the adapter published for a later retry. */
		int rollback=i2c_del_adapter(adap);
		if(rollback)return r;
	}
	return r;
}

static int remove_adapter(i2c_adapter*adap,bool shutdown){
	i2c_adapter**at;
	i2c_client*client,*detached=NULL,*next;
	int r;
	if(unlikely(!adap))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	for (at = &i2c_adapters; *at && *at != adap; at = &(*at)->next)
		;
	for (client = clients; client; client = client->next)
		if (client->adapter == adap &&
		    (client->probing || client->owned_users || client->dev))
			break;
	if(!*at||!adap->registered||adap->unregistering)r=ENOENT;
	else if ((adap->users && !shutdown) || client || i2c_remote_adapter_busy_locked(adap))
		r = EBUSY;
	else adap->unregistering=true,adap->remove_task=NULL,r=0;
	spinlock_unlock(&i2c_lock);
	if(unlikely(r))return r;
	do{
		r=mutex_lock(&adap->bus_lock);
	}while(r==EINTR);
	if(unlikely(r))goto rollback;
	mutex_unlock(&adap->bus_lock);
	i2c_wait_transfers(adap);
	spinlock_lock(&i2c_lock);
	adap->remove_task=task_current();
	spinlock_unlock(&i2c_lock);
	for(;;){
		spinlock_lock(&i2c_lock);
		for(client=clients;client;client=client->next)
			if(client->adapter==adap&&client->driver)break;
		spinlock_unlock(&i2c_lock);
		if(!client)break;
		if(unlikely((r=unbind_client(client))!=0))goto rollback;
	}
	spinlock_lock(&i2c_lock);
	adap->remove_task=NULL;
	spinlock_unlock(&i2c_lock);
	i2c_wait_transfers(adap);
	if(unlikely((r=i2c_dev_remove_adapter(adap))!=0))goto rollback;
	i2c_bus_remove_adapter(adap);
	spinlock_lock(&i2c_lock);
	for (at = &i2c_adapters; *at && *at != adap; at = &(*at)->next)
		;
	if(!*at){
		spinlock_unlock(&i2c_lock);
		RET(ENODEV);
	}
	for(i2c_client**cp=&clients;*cp;){
		client=*cp;
		if(client->adapter!=adap){
			cp=&client->next;
			continue;
		}
		*cp=client->next;
		client->next=detached;
		detached=client;
		client->registered=false;
		client->deferred=false;
		client->absent=false;
		client->driver=NULL,client->id=NULL,client->of_match=NULL;
	}
	*at=adap->next;
	adap->next=NULL;
	adap->registered=false,adap->unregistering=false,adap->remove_task=NULL;
	if(shutdown&&adap->release)
		adap->release_pending=true,adap->release_ready=false;
	spinlock_unlock(&i2c_lock);
	for(client=detached;client;client=next){
		next=client->next;
		client->next=NULL;
		finish_detached_client(client,client->allocated);
	}
	return 0;
rollback:
	spinlock_lock(&i2c_lock);
	adap->unregistering=false,adap->remove_task=NULL;
	spinlock_unlock(&i2c_lock);
	i2c_wait_transfers(adap);
	for(client=clients;client;client=client->next)
		if(client->adapter==adap)(void)i2c_bind_client(client);
	return r;
}

int i2c_del_adapter(i2c_adapter*adap){
	return remove_adapter(adap,false);
}

int i2c_shutdown_adapter(i2c_adapter*adap){
	return remove_adapter(adap,true);
}

int i2c_register_client(i2c_client*client){
	i2c_client*it;
	if(unlikely(!client||!client->adapter||!client->name[0]))RET(EINVAL);
	if(unlikely(client->flags&I2C_M_TEN))RET(ENOTSUP);
	if(unlikely(client->addr>0x7f))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	if(!client->adapter->registered||client->adapter->unregistering){
		spinlock_unlock(&i2c_lock);
		RET(EPROBE_DEFER);
	}
	if (i2c_remote_addr_busy_locked(client->adapter, client->addr)) {
		spinlock_unlock(&i2c_lock);
		RET(EBUSY);
	}
	for(it=clients;it;it=it->next)if(it==client||(it->adapter==client->adapter&&it->addr==client->addr))break;
	if(it){
		spinlock_unlock(&i2c_lock);
		RET(EEXIST);
	}
	client->next=clients;
	clients=client;
	client->registered=true;
	client->settling=true;
	client->deferred=false;
	client->absent=false;
	spinlock_unlock(&i2c_lock);
	i2c_bus_clients_changed(client->adapter);
	i2c_bind_client(client);
	spinlock_lock(&i2c_lock);
	client->settling=false;
	spinlock_unlock(&i2c_lock);
	return 0;
}

int i2c_unregister_client(i2c_client*client){
	i2c_driver*drv;
	bool allocated;
	int r;
	if(unlikely(!client))RET(EINVAL);
	if(unlikely((r=unbind_client(client))!=0))return r;
	spinlock_lock(&i2c_lock);
	r=detach_client_locked(client,&drv,&allocated);
	spinlock_unlock(&i2c_lock);
	if(unlikely(r))return r;
	i2c_bus_clients_changed(client->adapter);
	finish_detached_client(client,allocated);
	return 0;
}
