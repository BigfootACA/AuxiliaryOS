/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "i2c-core-private.h"

int i2c_register_driver(i2c_driver*drv){
	i2c_driver*it;
	i2c_client*client;
	if(unlikely(!drv||!drv->name[0]))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	for(it=i2c_drivers;it;it=it->next)if(it==drv||strcmp(it->name,drv->name)==0)break;
	if(it){
		spinlock_unlock(&i2c_lock);
		RET(EEXIST);
	}
	drv->next=i2c_drivers;
	i2c_drivers=drv;
	drv->registered=true;
	spinlock_unlock(&i2c_lock);
	for(client=clients;client;client=client->next)i2c_bind_client(client);
	return 0;
}

int i2c_unregister_driver(i2c_driver*drv){
	i2c_driver**at;
	i2c_client*client;
	int r=0;
	if(unlikely(!drv))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	for(at=&i2c_drivers;*at&&*at!=drv;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&i2c_lock);
		RET(ENOENT);
	}
	drv->registered=false;
	spinlock_unlock(&i2c_lock);
	for(;;){
		spinlock_lock(&i2c_lock);
		for(client=clients;client&&client->driver!=drv;client=client->next);
		if(client&&client->probing)r=EBUSY;
		else if(client)client->probing=true;
		spinlock_unlock(&i2c_lock);
		if(!client||r)break;
		if(drv->remove)r=drv->remove(client);
		else r=0;
		spinlock_lock(&i2c_lock);
		client->probing=false;
		if(!r)client->driver=NULL,client->id=NULL,client->of_match=NULL;
		spinlock_unlock(&i2c_lock);
		if(r)break;
	}
	if(unlikely(r)){
		spinlock_lock(&i2c_lock);
		drv->registered=true;
		spinlock_unlock(&i2c_lock);
		for(client=clients;client;client=client->next)i2c_bind_client(client);
		return r;
	}
	spinlock_lock(&i2c_lock);
	for(at=&i2c_drivers;*at&&*at!=drv;at=&(*at)->next);
	if(*at)*at=drv->next;
	drv->next=NULL;
	spinlock_unlock(&i2c_lock);
	return 0;
}

i2c_client*i2c_new_client_device(i2c_adapter*adap,const char*name,uint16_t addr){
	i2c_client*client;
	if(unlikely(!adap||!name||!*name||addr>0x7f))EPRET(EINVAL);
	if(unlikely(!(client=zalloc(sizeof(*client)))))EPRET(ENOMEM);
	strncpy(client->name,name,sizeof(client->name)-1);
	client->adapter=adap;
	client->addr=addr;
	client->allocated=true;
	if(i2c_register_client(client)!=0){
		free(client);
		return NULL;
	}
	return client;
}

i2c_client*i2c_find_client(i2c_adapter*adap,uint16_t addr){
	i2c_client*client,*ret=NULL;
	spinlock_lock(&i2c_lock);
	for(client=clients;client;client=client->next)
		if(client->adapter==adap&&client->addr==addr){
			ret=client;
			break;
		}
	spinlock_unlock(&i2c_lock);
	return ret;
}

/*
 * Whether the client a tree node describes has finished probing, bound or not.
 * A consumer that depends on a chip by tree relationship instead of a phandle
 * waits on this, as Linux fw_devlink waits on a supplier. A client is created
 * and probed when its adapter registers, so none yet means not settled.
 */
int i2c_client_probe_settled(const of_node*node){
	i2c_client*client;
	int r=EPROBE_DEFER;
	if(unlikely(!node))return EINVAL;
	spinlock_lock(&i2c_lock);
	for(client=clients;client;client=client->next){
		if(!client->registered)continue;
		if(client->of_node.fdt!=node->fdt)continue;
		if(client->of_node.node!=node->node)continue;
		if(!client->settling&&!client->probing&&!client->deferred)r=0;
		break;
	}
	spinlock_unlock(&i2c_lock);
	return r;
}
