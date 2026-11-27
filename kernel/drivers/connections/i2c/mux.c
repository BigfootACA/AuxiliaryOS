/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Generic I2C mux child-adapter support. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>

#ifdef CONFIG_FULL_SELFTEST
static int mux_test_fail_after=-1;

void i2c_mux_test_fail_after(int adapters){
	mux_test_fail_after=adapters;
}
#endif

typedef struct i2c_mux_child i2c_mux_child;

struct i2c_mux_child{
	i2c_mux*mux;
	unsigned channel;
	of_node of_node;
	i2c_adapter adapter;
};

static int i2c_mux_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	i2c_mux_child*child=adapter?adapter->algo_data:NULL;
	i2c_mux*mux=child?child->mux:NULL;
	int r,deselect_r;
	if(unlikely(!child||!mux||!mux->parent||!mux->select||!done))return EINVAL;
	*done=0;
	if((r=mutex_lock(&mux->lock))!=0)return r;
	if((r=mux->select(mux,child->channel))==0){
		r=i2c_transfer(mux->parent,msgs,num,done);
		deselect_r=mux->deselect?mux->deselect(mux,child->channel):0;
		if(!r)r=deselect_r;
	}else *done=0;
	mutex_unlock(&mux->lock);
	return r;
}

static uint32_t i2c_mux_functionality(i2c_adapter*adapter){
	i2c_mux_child*child=adapter?adapter->algo_data:NULL;
	return child&&child->mux?i2c_get_functionality(child->mux->parent):0;
}

static const i2c_algorithm i2c_mux_algorithm={
	.master_xfer=i2c_mux_xfer,
	.functionality=i2c_mux_functionality,
};

int i2c_mux_init(
	i2c_mux*mux,i2c_adapter*parent,unsigned channels,void*priv,
	i2c_mux_select_fn select,i2c_mux_deselect_fn deselect
){
	if(unlikely(!mux||!parent||!channels||channels>UINT_MAX/sizeof(*mux->adapters)))
		RET(EINVAL);
	if(unlikely(!select))RET(EINVAL);
	memzero(mux,sizeof(*mux));
	if(unlikely(!(mux->adapters=zalloc(sizeof(*mux->adapters)*channels))))RET(ENOMEM);
	mux->parent=parent;
	mux->select=select;
	mux->deselect=deselect;
	mux->priv=priv;
	mux->channels=channels;
	mutex_init(&mux->lock,"i2c-mux");
	return 0;
}

int i2c_mux_add_adapter(i2c_mux*mux,unsigned channel,of_node*node){
	i2c_mux_child*child;
	i2c_adapter*adapter;
	int r;
	if(unlikely(!mux||channel>=mux->channels||mux->adapters[channel]))RET(EINVAL);
#ifdef CONFIG_FULL_SELFTEST
	if(mux_test_fail_after==0)RET(ENOMEM);
	if(mux_test_fail_after>0)mux_test_fail_after--;
#endif
	if(unlikely(!(child=zalloc(sizeof(*child)))))RET(ENOMEM);
	child->mux=mux;
	child->channel=channel;
	if(node)child->of_node=*node;
	else child->of_node=(of_node){.fdt=NULL,.node=-1};
	adapter=&child->adapter;
	snprintf(adapter->name,sizeof(adapter->name),"%s-ch%u",
		mux->parent->name,channel);
	adapter->nr=-1;
	adapter->algo=&i2c_mux_algorithm;
	adapter->algo_data=child;
	adapter->dev=mux->parent->dev;
	adapter->of_node=&child->of_node;
	adapter->retries=mux->parent->retries;
	adapter->timeout_ms=mux->parent->timeout_ms;
	if((r=i2c_add_adapter(adapter))!=0){
		/* A registered adapter owns its child until teardown succeeds. */
		if(adapter->registered){
			mux->adapters[channel]=adapter;
			mux->created++;
			return r;
		}
		free(child);
		return r;
	}
	mux->adapters[channel]=adapter;
	mux->created++;
	return 0;
}

int i2c_mux_del_adapters(i2c_mux*mux){
	i2c_adapter**removed;
	unsigned removed_count=0,rollback_count;
	int r=0,current;
	if(unlikely(!mux))RET(EINVAL);
	if(unlikely(!(removed=zalloc(sizeof(*removed)*mux->channels))))RET(ENOMEM);
	for(current=(int)mux->channels-1;current>=0;current--){
		i2c_adapter*adapter=mux->adapters[current];
		if(!adapter)continue;
		/* A failed rollback may leave the child owned but unregistered. */
		if(!adapter->registered){
			if((r=i2c_add_adapter(adapter))!=0)break;
		}
		if((r=i2c_del_adapter(adapter))!=0)break;
		removed[removed_count++]=adapter;
	}
	if(r){
		rollback_count=removed_count;
		while(rollback_count){
			i2c_adapter*adapter=removed[--rollback_count];
			if(i2c_add_adapter(adapter)!=0)break;
		}
		free(removed);
		return r;
	}
	for(unsigned i=0;i<removed_count;i++){
		i2c_mux_child*child=removed[i]->algo_data;
		mux->adapters[child->channel]=NULL;
		if(mux->created)mux->created--;
		free(child);
	}
	free(removed);
	free(mux->adapters);
	mux->adapters=NULL;
	mux->channels=0;
	return 0;
}
