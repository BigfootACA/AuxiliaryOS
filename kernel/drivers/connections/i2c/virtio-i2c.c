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
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>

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
	spinlock state_lock;
	delayed_work remove_work;
	virtio_i2c_req*active;
	size_t active_count;
	size_t completed;
	bool submit_done;
}virtio_i2c;

#ifdef CONFIG_FULL_SELFTEST
static bool(*vi2c_submit_test_hook)(virtio_device*vdev,size_t queued);
static completion*vi2c_remove_test_done;

void virtio_i2c_test_set_submit_hook(bool(*hook)(virtio_device*vdev,size_t queued)){
	vi2c_submit_test_hook=hook;
}

void virtio_i2c_test_set_remove_done(completion*done){
	vi2c_remove_test_done=done;
}
#endif

static bool vi2c_irq(virtio_queue*vq);

static void vi2c_release_adapter(i2c_adapter*adapter){
	free(container_of(adapter,virtio_i2c,adapter));
}

static void vi2c_stop_device(virtio_i2c*vi){
	virtio_queue*vq;
	if(!vi||!vi->vdev)return;
	vq=vi->vq;
	if(vq)virtio_queue_set_callback(vq,NULL);
	virtio_reset_device(vi->vdev);
	virtio_synchronize_interrupts(vi->vdev);
	if(vq)virtio_queue_delete(vq);
	vi->vq=NULL;
}

static void vi2c_remove_retry(work_struct*work){
	virtio_i2c*vi=container_of(to_delayed_work(work),virtio_i2c,remove_work);
	int r;
#ifdef CONFIG_FULL_SELFTEST
	completion*done=vi2c_remove_test_done;
#endif
	if(!vi->adapter.registered)goto finalize;
	if((r=i2c_shutdown_adapter(&vi->adapter))!=0){
		(void)schedule_delayed_work(&vi->remove_work,1);
		return;
	}
finalize:
	if(vi->vdev)vi->vdev->driver_data=NULL;
	vi->vdev=NULL;
	if(vi->adapter.release_pending){
		if((r=i2c_finalize_adapter(&vi->adapter))!=0){
			(void)schedule_delayed_work(&vi->remove_work,1);
			return;
		}
	}else{
#ifdef CONFIG_FULL_SELFTEST
		if(done)complete(done);
#endif
		free(vi);
		return;
	}
#ifdef CONFIG_FULL_SELFTEST
	if(done)complete(done);
#endif
}

static int vi2c_start_device(virtio_i2c*vi){
	virtio_device*vdev;
	uint16_t qsize;
	int r;
	if(unlikely(!vi||!(vdev=vi->vdev)||!vdev->ops||!vdev->ops->get_queue_size))return EINVAL;
	if(!(vdev->status&VIRTIO_STATUS_ACKNOWLEDGE))
		if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_ACKNOWLEDGE))!=0))return r;
	if(!(vdev->status&VIRTIO_STATUS_DRIVER))
		if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER))!=0))return r;
	r=virtio_negotiate_features(vdev,BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST));
	if(unlikely(r!=0))goto fail;
	if(unlikely(!(vdev->features&BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST)))){
		r=EINVAL;
		goto fail;
	}
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(qsize<3)){
		r=ENOSPC;
		goto fail;
	}
	vi->vq=virtio_queue_create(vdev,0,qsize);
	if(unlikely(!vi->vq)){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(vi->vq,vi2c_irq);
	if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0))goto fail;
	return 0;
fail:
	vi2c_stop_device(vi);
	return r;
}

static int vi2c_validate(virtio_i2c*vi,i2c_msg*msgs,int num,size_t*descriptors){
	size_t need=0;
	int i;
	if(unlikely(!vi||!msgs||num<=0||!descriptors))return EINVAL;
	if(unlikely(!vi->vdev||!vi->vq||vi->vdev->removing))return ENODEV;
	if(unlikely((size_t)num>SIZE_MAX/sizeof(virtio_i2c_req)))return EOVERFLOW;
	for(i=0;i<num;i++){
		if(unlikely(msgs[i].flags&~VIRTIO_I2C_SUPPORTED_FLAGS))return ENOTSUP;
		if(unlikely(msgs[i].addr>0x7f||(msgs[i].len&&!msgs[i].buf)))return EINVAL;
		if(unlikely(!msgs[i].len&&!(vi->vdev->features&BIT(VIRTIO_I2C_F_ZERO_LENGTH_REQUEST))))return ENOTSUP;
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
	uintn_t flags;
	bool complete_now=false,handled=false;
	if(unlikely(!vi))return false;
	while((req=virtio_queue_get_buf(vq,&used))!=NULL){
		handled=true;
		flags=spinlock_lock_irqsave(&vi->state_lock);
		if(vi->active&&req>=vi->active&&req<vi->active+vi->active_count&&!req->done){
			req->used_length=used;
			req->done=true;
			vi->completed++;
			complete_now=vi->submit_done&&vi->completed==vi->active_count;
		}
		spinlock_unlock_irqrestore(&vi->state_lock,flags);
	}
	if(complete_now)complete(&vi->complete);
	if(virtio_queue_is_broken(vq))complete_all(&vi->complete);
	return handled;
}

static int vi2c_wait(virtio_i2c*vi,unsigned timeout_ms){
	int r;
	do{
		r=wait_for_completion_timeout(&vi->complete,timeout_ms?:1000);
	}while(r==EINTR);
	if(!r&&virtio_queue_is_broken(vi->vq))return EIO;
	return r;
}

static int vi2c_recover(virtio_i2c*vi){
	vi2c_stop_device(vi);
	if(!vi->vdev||vi->vdev->removing)return ENODEV;
	return vi2c_start_device(vi);
}

static int vi2c_master_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	virtio_i2c*vi=adapter?adapter->algo_data:NULL;
	virtio_i2c_req*reqs;
	size_t descriptors,queued=0;
	uintn_t flags;
	int add_error=0,completed=0,i,r;
	if(unlikely(!done))return EINVAL;
	if(unlikely((r=vi2c_validate(vi,msgs,num,&descriptors))!=0))return r;
	(void)descriptors;
	if(unlikely(!(reqs=zalloc(sizeof(*reqs)*(size_t)num))))return ENOMEM;
	flags=spinlock_lock_irqsave(&vi->state_lock);
	vi->active=reqs;
	vi->active_count=0;
	vi->completed=0;
	vi->submit_done=false;
	spinlock_unlock_irqrestore(&vi->state_lock,flags);
	completion_reinit(&vi->complete);
	for(i=0;i<num;i++){
		vi2c_prepare_req(&reqs[i],&msgs[i],i==num-1);
		flags=spinlock_lock_irqsave(&vi->state_lock);
		vi->active_count=queued+1;
		spinlock_unlock_irqrestore(&vi->state_lock,flags);
		if(unlikely((add_error=vi2c_add_req(vi,&reqs[i],&msgs[i]))!=0)){
			flags=spinlock_lock_irqsave(&vi->state_lock);
			vi->active_count=queued;
			spinlock_unlock_irqrestore(&vi->state_lock,flags);
			break;
		}
		queued++;
#ifdef CONFIG_FULL_SELFTEST
		if(vi2c_submit_test_hook&&vi2c_submit_test_hook(vi->vdev,queued))
			virtio_queue_kick(vi->vq);
#endif
	}
	if(queued){
		flags=spinlock_lock_irqsave(&vi->state_lock);
		vi->active_count=queued;
		vi->submit_done=true;
		bool complete_now=vi->completed==vi->active_count;
		spinlock_unlock_irqrestore(&vi->state_lock,flags);
		if(complete_now)complete(&vi->complete);
		virtio_queue_kick(vi->vq);
		if(unlikely((r=vi2c_wait(vi,adapter->timeout_ms))!=0)){
			int recover=vi2c_recover(vi);
			if(recover&&recover!=ENODEV)
				dev_warn(vi->vdev?vi->vdev->dev:NULL,"failed to recover VirtIO I2C queue: %s",strerror(recover));
			goto out;
		}
	}else r=add_error;
	if(unlikely(r!=0))goto out;
	for(i=0;i<(int)queued;i++){
		size_t expected=sizeof(reqs[i].in)+((msgs[i].flags&I2C_M_RD)?msgs[i].len:0);
		if(unlikely(!reqs[i].done||reqs[i].used_length!=expected||reqs[i].in.status!=VIRTIO_I2C_MSG_OK))break;
		completed++;
	}
	r=0;
	out:
	flags=spinlock_lock_irqsave(&vi->state_lock);
	vi->active=NULL;
	vi->active_count=vi->completed=0;
	vi->submit_done=false;
	spinlock_unlock_irqrestore(&vi->state_lock,flags);
	free(reqs);
	*done=completed;
	return r;
}

static uint32_t vi2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL;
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
	int rollback,r;
	if(unlikely(!vdev||!vdev->dev||vdev->device_id!=VIRTIO_ID_I2C_ADAPTER))return EINVAL;
	if(unlikely(!(vi=zalloc(sizeof(*vi)))))return ENOMEM;
	vi->vdev=vdev;
	vdev->driver_data=vi;
	completion_init(&vi->complete,"virtio-i2c");
	spinlock_init(&vi->state_lock);
	delayed_work_init(&vi->remove_work,vi2c_remove_retry);
	if(unlikely((r=vi2c_start_device(vi))!=0))goto fail;
	strlcpy(vi->adapter.name,"virtio-i2c",sizeof(vi->adapter.name));
	vi->adapter.nr=-1;
	vi->adapter.algo=&vi2c_algorithm;
	vi->adapter.algo_data=vi;
	vi->adapter.release=vi2c_release_adapter;
	vi->adapter.dev=vdev->dev;
	vi->adapter.of_node=&vdev->dev->of;
	if(unlikely((r=i2c_add_adapter(&vi->adapter))!=0)){
		if(!vi->adapter.registered)goto fail;
		rollback=i2c_shutdown_adapter(&vi->adapter);
		if(unlikely(rollback!=0)){
			dev_warn(vdev->dev,"I2C enumeration failed (%s), rollback failed (%s); keeping adapter registered",strerror(r),strerror(rollback));
			return 0;
		}
		vi2c_stop_device(vi);
		vdev->driver_data=NULL;
		vi->vdev=NULL;
		if(unlikely((rollback=i2c_finalize_adapter(&vi->adapter))!=0))
			dev_warn(vdev->dev,"failed to finalize VirtIO I2C probe rollback: %s",strerror(rollback));
		return r;
	}
	dev_info(vdev->dev,"registered VirtIO I2C adapter %d",vi->adapter.nr);
	return 0;
fail:
	vi2c_stop_device(vi);
	vdev->driver_data=NULL;
	free(vi);
	return r;
}

static void vi2c_remove(virtio_device*vdev){
	virtio_i2c*vi=vdev?vdev->driver_data:NULL;
	int r;
	if(!vi)return;
	if(vi->adapter.registered){
		if(unlikely((r=i2c_shutdown_adapter(&vi->adapter))!=0)){
			dev_warn(vdev->dev,"failed to shut down VirtIO I2C adapter: %s",strerror(r));
			vi2c_stop_device(vi);
			/* Keep the adapter owner until a later retry can finish teardown. */
			(void)schedule_delayed_work(&vi->remove_work,1);
			return;
		}
	}
	vi2c_stop_device(vi);
	vdev->driver_data=NULL;
	vi->vdev=NULL;
	if(vi->adapter.release_pending){
		if(unlikely((r=i2c_finalize_adapter(&vi->adapter))!=0))
			dev_warn(vdev->dev,"failed to finalize VirtIO I2C adapter: %s",strerror(r));
	}else free(vi);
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
