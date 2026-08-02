/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO I2C adapter
 */

#define TAG "virtio-i2c"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/log.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/i2c.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/virtio.h>
#include"virtio-internal.h"

#define VIRTIO_ID_I2C_ADAPTER 34
#define VIRTIO_I2C_F_ZERO_LENGTH_REQUEST 0

#define VIRTIO_I2C_FLAGS_FAIL_NEXT BIT(0)
#define VIRTIO_I2C_FLAGS_M_RD      BIT(1)
#define VIRTIO_I2C_MSG_OK  0
#define VIRTIO_I2C_MSG_ERR 1

#define VIRTIO_I2C_SUPPORTED_FLAGS (I2C_M_RD|I2C_M_DMA_SAFE)

typedef struct virtio_i2c_out_hdr{
	uint16_t addr;
	uint16_t padding;
	uint32_t flags;
}cdecl_attr_packed virtio_i2c_out_hdr;

typedef struct virtio_i2c_in_hdr{
	uint8_t status;
}cdecl_attr_packed virtio_i2c_in_hdr;

static_assert(sizeof(virtio_i2c_out_hdr)==8,"VirtIO I2C request header layout mismatch");
static_assert(sizeof(virtio_i2c_in_hdr)==1,"VirtIO I2C response header layout mismatch");

typedef struct virtio_i2c_req{
	virtio_i2c_out_hdr out;
	virtio_i2c_in_hdr in;
	uint32_t used_length;
	bool done;
}virtio_i2c_req;

typedef struct virtio_i2c{
	virtio_device*vdev;
	virtio_queue*vq;
	i2c_adapter adapter;
	completion complete;
	virtio_i2c_req*active;
	size_t active_count;
	size_t completed;
}virtio_i2c;

static void vi2c_release_adapter(i2c_adapter*adapter){
	free(container_of(adapter,virtio_i2c,adapter));
}

static int vi2c_validate(virtio_i2c*vi,i2c_msg*msgs,int num,size_t*descriptors){
	size_t need=0;
	int i;
	if(unlikely(!vi||!vi->vdev||!vi->vq||!msgs||num<=0||!descriptors))return EINVAL;
	if(unlikely((size_t)num>SIZE_MAX/sizeof(virtio_i2c_req)))return EOVERFLOW;
	for(i=0;i<num;i++){
		if(unlikely(msgs[i].flags&~VIRTIO_I2C_SUPPORTED_FLAGS))return ENOTSUP;
		if(unlikely(msgs[i].addr>0x7f||(msgs[i].len&&!msgs[i].buf)))return EINVAL;
		if(unlikely(!msgs[i].len&&
			!(vi->vdev->features&BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST))))return ENOTSUP;
		if(unlikely(need>SIZE_MAX-(msgs[i].len?3U:2U)))return EOVERFLOW;
		need+=msgs[i].len?3U:2U;
	}
	*descriptors=need;
	return need>virtio_queue_num_free(vi->vq)?ENOSPC:0;
}

static void vi2c_prepare_req(virtio_i2c_req*req,const i2c_msg*msg,bool last){
	uint32_t flags=0;
	memzero(req,sizeof(*req));
	if(!last)flags|=VIRTIO_I2C_FLAGS_FAIL_NEXT;
	if(msg->flags&I2C_M_RD)flags|=VIRTIO_I2C_FLAGS_M_RD;
	req->out.addr=virtio_cpu_to_le16((uint16_t)(msg->addr<<1));
	req->out.flags=virtio_cpu_to_le32(flags);
	req->in.status=0xff;
}

static int vi2c_add_req(virtio_i2c*vi,virtio_i2c_req*req,i2c_msg*msg){
	virtio_sg sg[3];
	size_t count=0;
	sg[count++]=(virtio_sg){.addr=&req->out,.length=sizeof(req->out)};
	if(msg->len)sg[count++]=(virtio_sg){
		.addr=msg->buf,
		.length=msg->len,
		.device_writes=!!(msg->flags&I2C_M_RD),
	};
	sg[count++]=(virtio_sg){
		.addr=&req->in,
		.length=sizeof(req->in),
		.device_writes=true,
	};
	return virtio_queue_add(vi->vq,sg,count,req);
}

static bool vi2c_irq(virtio_queue*vq){
	virtio_i2c*vi=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_i2c_req*req;
	uint32_t used;
	bool handled=false;
	if(unlikely(!vi))return false;
	while((req=virtio_queue_get_buf(vq,&used))!=NULL){
		handled=true;
		if(vi->active&&req>=vi->active&&req<vi->active+vi->active_count&&!req->done){
			req->used_length=used;
			req->done=true;
			vi->completed++;
		}
	}
	if(vi->active&&vi->completed==vi->active_count)complete(&vi->complete);
	return handled;
}

static int vi2c_wait(virtio_i2c*vi){
	int r;
	do r=wait_for_completion(&vi->complete);while(r==EINTR);
	return r;
}

static int vi2c_master_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	virtio_i2c*vi=adapter?adapter->algo_data:NULL;
	virtio_i2c_req*reqs;
	size_t descriptors,queued=0;
	int completed=0,i,r;
	if(unlikely(!done))return EINVAL;
	if(unlikely((r=vi2c_validate(vi,msgs,num,&descriptors))!=0))return r;
	(void)descriptors;
	if(unlikely(!(reqs=zalloc(sizeof(*reqs)*(size_t)num))))return ENOMEM;
	vi->active=reqs;
	vi->active_count=0;
	vi->completed=0;
	completion_reinit(&vi->complete);
	for(i=0;i<num;i++){
		vi2c_prepare_req(&reqs[i],&msgs[i],i==num-1);
		if(unlikely(vi2c_add_req(vi,&reqs[i],&msgs[i])!=0))break;
		queued++;
		vi->active_count=queued;
	}
	if(queued){
		virtio_queue_kick(vi->vq);
		if(unlikely((r=vi2c_wait(vi))!=0))goto out;
	}
	for(i=0;i<(int)queued;i++){
		size_t expected=sizeof(reqs[i].in)+
			((msgs[i].flags&I2C_M_RD)?msgs[i].len:0);
		if(unlikely(!reqs[i].done||reqs[i].used_length<expected||
			reqs[i].in.status!=VIRTIO_I2C_MSG_OK))break;
		completed++;
	}
	r=0;
	out:
	vi->active=NULL;
	vi->active_count=vi->completed=0;
	free(reqs);
	*done=completed;
	return r;
}

static uint32_t vi2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_QUICK|I2C_FUNC_SMBUS_BYTE|
		I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA|
		I2C_FUNC_SMBUS_PROC_CALL|I2C_FUNC_SMBUS_I2C_BLOCK;
}

i2c_adapter*virtio_i2c_get_adapter(virtio_device*vdev){
	virtio_i2c*vi=vdev?vdev->driver_data:NULL;
	if(!vi||vi->vdev!=vdev||vdev->device_id!=VIRTIO_ID_I2C_ADAPTER)return NULL;
	return &vi->adapter;
}

static const i2c_algorithm vi2c_algorithm={
	.master_xfer=vi2c_master_xfer,
	.functionality=vi2c_functionality,
};

static int vi2c_probe(virtio_device*vdev){
	virtio_i2c*vi;
	uint16_t qsize;
	int r;
	if(unlikely(!vdev||!vdev->dev||vdev->device_id!=VIRTIO_ID_I2C_ADAPTER))return EINVAL;
	if(unlikely(!(vi=zalloc(sizeof(*vi)))))return ENOMEM;
	vi->vdev=vdev;
	vdev->driver_data=vi;
	if(unlikely((r=virtio_negotiate_features(vdev,
		BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST)))!=0))goto fail;
	if(unlikely(!(vdev->features&BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST)))){
		r=EINVAL;
		goto fail;
	}
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(qsize<2)){r=ENOSPC;goto fail;}
	if(unlikely(!(vi->vq=virtio_queue_create(vdev,0,qsize)))){r=errno?:ENOMEM;goto fail;}
	completion_init(&vi->complete,"virtio-i2c");
	virtio_queue_set_callback(vi->vq,vi2c_irq);
	strlcpy(vi->adapter.name,"virtio-i2c",sizeof(vi->adapter.name));
	vi->adapter.nr=-1;
	vi->adapter.algo=&vi2c_algorithm;
	vi->adapter.algo_data=vi;
	vi->adapter.release=vi2c_release_adapter;
	vi->adapter.dev=vdev->dev;
	vi->adapter.of_node=&vdev->dev->of;
	if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0))
		goto fail_queue;
	if(unlikely((r=i2c_add_adapter(&vi->adapter))!=0))goto fail_queue;
	dev_info(vdev->dev,"registered VirtIO I2C adapter %d",vi->adapter.nr);
	return 0;
fail_queue:
	if(vi->adapter.registered)i2c_del_adapter(&vi->adapter);
	virtio_reset_device(vdev);
	virtio_queue_delete(vi->vq);
	vi->vq=NULL;
fail:
	vdev->driver_data=NULL;
	free(vi);
	return r;
}

static void vi2c_remove(virtio_device*vdev){
	virtio_i2c*vi=vdev?vdev->driver_data:NULL;
	int r;
	if(!vi)return;
	if(vi->adapter.registered){
		r=i2c_del_adapter(&vi->adapter);
		if(r==EBUSY){
			if(unlikely((r=i2c_shutdown_adapter(&vi->adapter))!=0)){
				dev_warn(vdev->dev,
					"failed to shut down VirtIO I2C adapter: %s",strerror(r));
				return;
			}
			if(vi->vq)virtio_queue_delete(vi->vq),vi->vq=NULL;
			vdev->driver_data=NULL;
			if(unlikely((r=i2c_finalize_adapter(&vi->adapter))!=0))
				dev_warn(vdev->dev,
					"failed to finalize VirtIO I2C adapter: %s",strerror(r));
			return;
		}
		if(unlikely(r!=0&&vi->adapter.registered)){
			dev_warn(vdev->dev,
				"failed to remove VirtIO I2C adapter: %s",strerror(r));
			return;
		}
		if(unlikely(r!=0))dev_warn(vdev->dev,
			"VirtIO I2C device node removal reported: %s",strerror(r));
	}
	if(vi->vq)virtio_queue_delete(vi->vq);
	vdev->driver_data=NULL;
	free(vi);
}

static const virtio_device_id vi2c_ids[]={
	{VIRTIO_ID_I2C_ADAPTER,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vi2c_driver={
	.name="virtio-i2c",
	.ids=vi2c_ids,
	.features=BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST),
	.probe=vi2c_probe,
	.remove=vi2c_remove,
};

static void vi2c_register(void){
	int r=virtio_register_driver(&vi2c_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-i2c: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vi2c_register);
