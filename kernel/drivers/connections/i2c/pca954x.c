/* SPDX-License-Identifier: GPL-2.0-or-later */
/* PCA954x/MAX735x/PCA984x I2C switch and mux driver. */

#define TAG "pca954x"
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
#ifdef CONFIG_FULL_SELFTEST
#include"core/i2c-core-private.h"
#endif

#define PCA954X_MAX_CHANNELS 8U
#define PCA954X_IDLE_AS_IS (-1)
#define PCA954X_IDLE_DISCONNECT (-2)

typedef struct pca954x_chip pca954x_chip;
typedef struct pca954x_data pca954x_data;

struct pca954x_chip{
	uint8_t channels;
	uint8_t enable;
	bool mux;
};

struct pca954x_data{
	i2c_client*client;
	const pca954x_chip*chip;
	i2c_mux mux;
	uint8_t last;
	int idle_state;
};

#define PCA954X_CHIP(_name,_channels,_enable,_mux) \
	static const pca954x_chip _name={(_channels),(_enable),(_mux)}
PCA954X_CHIP(max7356_chip,8,0,false);
PCA954X_CHIP(max7357_chip,8,0,false);
PCA954X_CHIP(max7358_chip,8,0,false);
PCA954X_CHIP(max7367_chip,4,4,true);
PCA954X_CHIP(max7368_chip,4,0,false);
PCA954X_CHIP(max7369_chip,4,4,true);
PCA954X_CHIP(pca9540_chip,2,4,true);
PCA954X_CHIP(pca9542_chip,2,4,true);
PCA954X_CHIP(pca9543_chip,2,0,false);
PCA954X_CHIP(pca9544_chip,4,4,true);
PCA954X_CHIP(pca9545_chip,4,0,false);
PCA954X_CHIP(pca9546_chip,4,0,false);
PCA954X_CHIP(pca9547_chip,8,8,true);
PCA954X_CHIP(pca9548_chip,8,0,false);
PCA954X_CHIP(pca9846_chip,4,0,false);
PCA954X_CHIP(pca9847_chip,8,8,true);
PCA954X_CHIP(pca9848_chip,8,0,false);
PCA954X_CHIP(pca9849_chip,4,4,true);
#undef PCA954X_CHIP

enum pca954x_type{
	PCA954X_MAX7356,
	PCA954X_MAX7357,
	PCA954X_MAX7358,
	PCA954X_MAX7367,
	PCA954X_MAX7368,
	PCA954X_MAX7369,
	PCA954X_PCA9540,
	PCA954X_PCA9542,
	PCA954X_PCA9543,
	PCA954X_PCA9544,
	PCA954X_PCA9545,
	PCA954X_PCA9546,
	PCA954X_PCA9547,
	PCA954X_PCA9548,
	PCA954X_PCA9846,
	PCA954X_PCA9847,
	PCA954X_PCA9848,
	PCA954X_PCA9849,
};

static const pca954x_chip*pca954x_chips[] = {
	&max7356_chip,&max7357_chip,&max7358_chip,&max7367_chip,
	&max7368_chip,&max7369_chip,&pca9540_chip,&pca9542_chip,
	&pca9543_chip,&pca9544_chip,&pca9545_chip,&pca9546_chip,
	&pca9547_chip,&pca9548_chip,&pca9846_chip,&pca9847_chip,
	&pca9848_chip,&pca9849_chip,
};

#define PCA954X_ID(_name,_type) {.name=(_name),.driver_data=(_type)}
static const i2c_device_id pca954x_ids[]={
	PCA954X_ID("max7356",PCA954X_MAX7356),PCA954X_ID("max7357",PCA954X_MAX7357),
	PCA954X_ID("max7358",PCA954X_MAX7358),PCA954X_ID("max7367",PCA954X_MAX7367),
	PCA954X_ID("max7368",PCA954X_MAX7368),PCA954X_ID("max7369",PCA954X_MAX7369),
	PCA954X_ID("pca9540",PCA954X_PCA9540),PCA954X_ID("pca9542",PCA954X_PCA9542),
	PCA954X_ID("pca9543",PCA954X_PCA9543),PCA954X_ID("pca9544",PCA954X_PCA9544),
	PCA954X_ID("pca9545",PCA954X_PCA9545),PCA954X_ID("pca9546",PCA954X_PCA9546),
	PCA954X_ID("pca9547",PCA954X_PCA9547),PCA954X_ID("pca9548",PCA954X_PCA9548),
	PCA954X_ID("pca9846",PCA954X_PCA9846),PCA954X_ID("pca9847",PCA954X_PCA9847),
	PCA954X_ID("pca9848",PCA954X_PCA9848),PCA954X_ID("pca9849",PCA954X_PCA9849),
	{{0},0},
};
#undef PCA954X_ID

#define PCA954X_OF(_name,_chip) {.compatible=(_name),.data=&(_chip)}
static const of_match pca954x_of_matches[]={
	PCA954X_OF("maxim,max7356",max7356_chip),PCA954X_OF("maxim,max7357",max7357_chip),
	PCA954X_OF("maxim,max7358",max7358_chip),PCA954X_OF("maxim,max7367",max7367_chip),
	PCA954X_OF("maxim,max7368",max7368_chip),PCA954X_OF("maxim,max7369",max7369_chip),
	PCA954X_OF("nxp,pca9540",pca9540_chip),PCA954X_OF("nxp,pca9542",pca9542_chip),
	PCA954X_OF("nxp,pca9543",pca9543_chip),PCA954X_OF("nxp,pca9544",pca9544_chip),
	PCA954X_OF("nxp,pca9545",pca9545_chip),PCA954X_OF("nxp,pca9546",pca9546_chip),
	PCA954X_OF("nxp,pca9547",pca9547_chip),PCA954X_OF("nxp,pca9548",pca9548_chip),
	PCA954X_OF("nxp,pca9846",pca9846_chip),PCA954X_OF("nxp,pca9847",pca9847_chip),
	PCA954X_OF("nxp,pca9848",pca9848_chip),PCA954X_OF("nxp,pca9849",pca9849_chip),
	{NULL,NULL},
};
#undef PCA954X_OF

static int pca954x_write(pca954x_data*data,uint8_t value){
	i2c_msg msg={
		.addr=data->client->addr,
		.flags=data->client->flags&I2C_M_TEN,
		.len=1,
		.buf=&value,
	};
	int done,r=i2c_transfer(data->client->adapter,&msg,1,&done);
	if(r)return r;
	return done==1?0:EIO;
}

static uint8_t pca954x_regval(const pca954x_data*data,unsigned channel){
	return data->chip->mux?(uint8_t)(data->chip->enable|channel):
		(uint8_t)BIT(channel);
}

static int pca954x_select(i2c_mux*mux,unsigned channel){
	pca954x_data*data=mux?mux->priv:NULL;
	uint8_t value;
	int r;
	if(unlikely(!data||channel>=data->chip->channels))return EINVAL;
	value=pca954x_regval(data,channel);
	if(value==data->last)return 0;
	r=pca954x_write(data,value);
	if(!r)data->last=value;
	return r;
}

static int pca954x_deselect(i2c_mux*mux,unsigned channel){
	pca954x_data*data=mux?mux->priv:NULL;
	(void)channel;
	if(unlikely(!data))return EINVAL;
	if(data->idle_state>=0)return pca954x_select(mux,(unsigned)data->idle_state);
	if(data->idle_state==PCA954X_IDLE_DISCONNECT){
		int r=pca954x_write(data,0);
		if(!r)data->last=0;
		return r;
	}
	return 0;
}

static of_node*pca954x_channel_node(pca954x_data*data,unsigned channel,of_node*out){
	fdt tree;
	int child;
	uint32_t value;
	if(!data||!out||(tree=of_node_get_fdt(&data->client->of_node))==NULL)return NULL;
	for(child=fdt_first_subnode(tree,data->client->of_node.node);child>=0;
		child=fdt_next_subnode(tree,child)){
		if(fdt_getprop_u32(tree,child,"reg",0,&value)<0||value!=channel)continue;
		*out=(of_node){.fdt=data->client->of_node.fdt,.node=child};
		return out;
	}
	return NULL;
}

static int pca954x_probe(i2c_client*client,const i2c_device_id*id){
	pca954x_data*data;
	of_node node;
	const pca954x_chip*chip=NULL;
	unsigned channel;
	uint32_t value;
	int length;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	if(client->of_match)chip=client->of_match->data;
	else if(id&&id->driver_data<ARRAY_SIZE(pca954x_chips))chip=pca954x_chips[id->driver_data];
	if(unlikely(!chip))return ENODEV;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->chip=chip;
	data->last=0xff;
	data->idle_state=PCA954X_IDLE_AS_IS;
	if(of_read_u32(&client->of_node,"idle-state",&value)==0){
		if(value>=chip->channels){r=EINVAL;goto fail;}
		data->idle_state=(int)value;
	}
	if(fdt_getprop(of_node_get_fdt(&client->of_node),client->of_node.node,
		"i2c-mux-idle-disconnect",&length))data->idle_state=PCA954X_IDLE_DISCONNECT;
	if((r=pca954x_write(data,0))!=0)goto fail;
	data->last=0;
	if((r=i2c_mux_init(&data->mux,client->adapter,chip->channels,data,
		pca954x_select,pca954x_deselect))!=0)goto fail;
	/* Keep the mux owner attached until every child adapter is gone. */
	client->data=data;
	for(channel=0;channel<chip->channels;channel++){
		of_node*child=pca954x_channel_node(data,channel,&node);
		if((r=i2c_mux_add_adapter(&data->mux,channel,child))!=0)goto fail_mux;
	}
	client->data=data;
	dev_info(client->adapter->dev,"%s at 0x%02x: registered %u channels",
		client->name,client->addr,chip->channels);
	return 0;
fail_mux:
	if(i2c_mux_del_adapters(&data->mux)!=0){
		/* Keep the client bound; remove retries while children stay owned. */
		dev_warn(client->adapter->dev,
			"mux child teardown deferred: %s",strerror(r));
		return 0;
	}
	client->data=NULL;
fail:
	free(data);
	return r;
}

static int pca954x_remove(i2c_client*client){
	pca954x_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=i2c_mux_del_adapters(&data->mux))!=0){
		return r;
	}
	client->data=NULL;
	free(data);
	return 0;
}

static i2c_driver pca954x_driver={
	.name="pca954x",
	.id_table=pca954x_ids,
	.of_match_table=pca954x_of_matches,
	.probe=pca954x_probe,
	.remove=pca954x_remove,
};

static void pca954x_init(void){
	int r=i2c_register_driver(&pca954x_driver);
	if(r&&r!=EEXIST)log_warn("PCA954x driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(pca954x_init);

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
	if(fdt_create_empty_tree(tree,sizeof(*storage)*2048)){log_error("pca954x busy rollback FAIL: create FDT");free(storage);return EINVAL;}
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
	if((r=i2c_add_adapter(&parent))!=0){log_error("pca954x busy rollback FAIL: add parent adapter");free(storage);return r;}
	pca=zalloc(sizeof(*pca));
	if(!pca){i2c_del_adapter(&parent);free(storage);return ENOMEM;}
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
