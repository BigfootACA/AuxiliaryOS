/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * I2C adapter, client and driver core
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/i2c.h>

static spinlock i2c_lock=spinlock_initiator;
static i2c_adapter*adapters;
static i2c_client*clients;
static i2c_driver*drivers;
static int next_adapter_nr;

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
	for(i=0;(compatible=fdt_stringlist_get(f,client->of_node.node,
		"compatible",i,&len));i++){
		if(len<=0)continue;
		for(match=drv->of_match_table;match->compatible;match++)
			if(strlen(match->compatible)==(size_t)len&&
				strncmp(match->compatible,compatible,len)==0)return match;
	}
	return NULL;
}

static bool client_matches(i2c_driver*drv,i2c_client*client,
	const i2c_device_id**id,const of_match**of){
	*of=match_of(drv,client);
	*id=match_id(drv,client);
	return *of||*id;
}

static int bind_client(i2c_client*client){
	int r;
	i2c_driver*drv;
	const of_match*of;
	const i2c_device_id*id;
	for(;;){
		spinlock_lock(&i2c_lock);
		if(!client->registered||client->driver||client->probing){
			spinlock_unlock(&i2c_lock);
			return 0;
		}
		for(drv=drivers;drv;drv=drv->next)
			if(drv->registered&&client_matches(drv,client,&id,&of))break;
		if(!drv){
			spinlock_unlock(&i2c_lock);
			return 0;
		}
		client->probing=true;
		client->driver=drv;
		client->id=id;
		client->of_match=of;
		spinlock_unlock(&i2c_lock);
		r=drv->probe?drv->probe(client,id):0;
		spinlock_lock(&i2c_lock);
		client->probing=false;
		if(r||!drv->registered){
			client->driver=NULL;
			client->id=NULL;
			client->of_match=NULL;
		}
		spinlock_unlock(&i2c_lock);
		return r;
	}
}

uint32_t i2c_get_functionality(i2c_adapter*adap){
	if(unlikely(!adap||!adap->algo))return 0;
	if(adap->algo->functionality)return adap->algo->functionality(adap);
	return adap->algo->master_xfer?I2C_FUNC_I2C:0;
}

int i2c_transfer(i2c_adapter*adap,i2c_msg*msgs,int num,int*done){
	int i,r;
	if(unlikely(!done))RET(EINVAL);
	*done=0;
	if(unlikely(!adap||!msgs||num<=0))RET(EINVAL);
	if(unlikely(!adap->registered||!adap->algo||!adap->algo->master_xfer))RET(ENODEV);
	for(i=0;i<num;i++){
		if(unlikely(msgs[i].flags&I2C_M_TEN))RET(ENOTSUP);
		if(unlikely(msgs[i].addr>0x7f))RET(EINVAL);
		if(unlikely(msgs[i].len&&!msgs[i].buf))RET(EINVAL);
	}
	if(unlikely((r=mutex_lock(&adap->bus_lock))!=0))return r;
	r=adap->algo->master_xfer(adap,msgs,num,done);
	mutex_unlock(&adap->bus_lock);
	if(unlikely(r!=0)){*done=0;return r;}
	if(unlikely(*done<0||*done>num)){*done=0;RET(EIO);}
	return r;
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
			return errno?:EIO;
		}
	}while((off=fdt_next_subnode(f,off))>=0);
	return 0;
}

int i2c_add_adapter(i2c_adapter*adap){
	int r;
	i2c_adapter*it;
	if(unlikely(!adap||!adap->algo||!adap->algo->master_xfer))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	if(adap->registered){
		spinlock_unlock(&i2c_lock);
		RET(EALREADY);
	}
	for(it=adapters;it;it=it->next)if(it==adap||
		(adap->nr>=0&&it->nr==adap->nr))break;
	if(it){
		spinlock_unlock(&i2c_lock);
		RET(EEXIST);
	}
	if(adap->nr<0)adap->nr=next_adapter_nr++;
	else if(adap->nr>=next_adapter_nr)next_adapter_nr=adap->nr+1;
	mutex_init(&adap->bus_lock,adap->name);
	adap->next=adapters;
	adapters=adap;
	adap->registered=true;
	spinlock_unlock(&i2c_lock);
	r=enumerate_children(adap);
	return r;
}

int i2c_del_adapter(i2c_adapter*adap){
	i2c_adapter**at;
	i2c_client*client,*next;
	if(unlikely(!adap))RET(EINVAL);
	for(client=clients;client;client=next){
		next=client->next;
		if(client->adapter==adap)i2c_unregister_client(client);
	}
	spinlock_lock(&i2c_lock);
	for(at=&adapters;*at&&*at!=adap;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&i2c_lock);
		RET(ENOENT);
	}
	*at=adap->next;
	adap->next=NULL;
	adap->registered=false;
	spinlock_unlock(&i2c_lock);
	return 0;
}

int i2c_register_client(i2c_client*client){
	i2c_client*it;
	if(unlikely(!client||!client->adapter||!client->name[0]))RET(EINVAL);
	if(unlikely(client->flags&I2C_M_TEN))RET(ENOTSUP);
	if(unlikely(client->addr>0x7f))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	if(!client->adapter->registered){
		spinlock_unlock(&i2c_lock);
		RET(EPROBE_DEFER);
	}
	for(it=clients;it;it=it->next)if(it==client||
		(it->adapter==client->adapter&&it->addr==client->addr))break;
	if(it){
		spinlock_unlock(&i2c_lock);
		RET(EEXIST);
	}
	client->next=clients;
	clients=client;
	client->registered=true;
	spinlock_unlock(&i2c_lock);
	bind_client(client);
	return 0;
}

int i2c_unregister_client(i2c_client*client){
	i2c_client**at;
	i2c_driver*drv;
	bool allocated;
	if(unlikely(!client))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	for(at=&clients;*at&&*at!=client;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&i2c_lock);
		RET(ENOENT);
	}
	*at=client->next;
	client->next=NULL;
	client->registered=false;
	drv=client->driver;
	client->driver=NULL;
	allocated=client->allocated;
	spinlock_unlock(&i2c_lock);
	if(drv&&drv->remove)drv->remove(client);
	if(allocated)free(client);
	return 0;
}

int i2c_register_driver(i2c_driver*drv){
	i2c_driver*it;
	i2c_client*client;
	if(unlikely(!drv||!drv->name[0]))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	for(it=drivers;it;it=it->next)if(it==drv||strcmp(it->name,drv->name)==0)break;
	if(it){
		spinlock_unlock(&i2c_lock);
		RET(EEXIST);
	}
	drv->next=drivers;
	drivers=drv;
	drv->registered=true;
	spinlock_unlock(&i2c_lock);
	for(client=clients;client;client=client->next)bind_client(client);
	return 0;
}

int i2c_unregister_driver(i2c_driver*drv){
	i2c_driver**at;
	i2c_client*client;
	if(unlikely(!drv))RET(EINVAL);
	spinlock_lock(&i2c_lock);
	for(at=&drivers;*at&&*at!=drv;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&i2c_lock);
		RET(ENOENT);
	}
	*at=drv->next;
	drv->next=NULL;
	drv->registered=false;
	spinlock_unlock(&i2c_lock);
	for(client=clients;client;client=client->next)if(client->driver==drv){
		if(drv->remove)drv->remove(client);
		spinlock_lock(&i2c_lock);
		client->driver=NULL;
		client->id=NULL;
		client->of_match=NULL;
		spinlock_unlock(&i2c_lock);
	}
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
		if(client->adapter==adap&&client->addr==addr){ret=client;break;}
	spinlock_unlock(&i2c_lock);
	return ret;
}
