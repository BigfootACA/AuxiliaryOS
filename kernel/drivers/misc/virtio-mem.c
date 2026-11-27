/* SPDX-License-Identifier: BSD-3-Clause */
/* VirtIO memory hotplug, based on Linux drivers/virtio/virtio_mem.c. */

#define TAG "virtio-mem"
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
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/hotplug.h>
#include<kernel/mm/memory.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-mem.h>
#include<kernel/task/workqueue.h>
#include<platform.h>

#define VIRTIO_MEM_QUEUE 0U
#define VIRTIO_MEM_REQUEST_TIMEOUT_MS 1000U
#define VIRTIO_MEM_WORK_MS 100U

typedef struct virtio_mem_block virtio_mem_block;
typedef struct virtio_mem virtio_mem;

struct virtio_mem_block{
	list node;
	mm_page_hotplug*range;
	uint64_t addr;
	uintn_t mapped;
	bool online;
	bool quarantined;
};

struct virtio_mem{
	virtio_device*vdev;
	virtio_queue*vq;
	completion response_done;
	mutex request_lock;
	mutex state_lock;
	// the plugged size brought to the requested one, every VIRTIO_MEM_WORK_MS and when the config changes
	delayed_work work;
	virtio_mem_req request;
	virtio_mem_resp response;
	list_queue blocks;
	uint64_t block_size;
	uint64_t addr;
	uint64_t region_size;
	uint64_t usable_region_size;
	uint64_t plugged_size;
	uint64_t requested_size;
	bool unplug_all_required;
	bool stopping;
};

static uint16_t virtio_mem_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint64_t virtio_mem_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static int virtio_mem_refresh_config(virtio_mem*m,uint64_t*plugged_out){
	virtio_mem_config config;
	uint64_t block,addr,region,usable,plugged,requested;
	int r;
	if(unlikely(!m||!m->vdev||!m->vdev->ops->read_config))RET(ENOTSUP);
	if((r=m->vdev->ops->read_config(
		m->vdev,0,&config,sizeof(config)
	))!=0)return r;
	block=virtio_mem_le64(config.block_size);
	addr=virtio_mem_le64(config.addr);
	region=virtio_mem_le64(config.region_size);
	usable=virtio_mem_le64(config.usable_region_size);
	plugged=virtio_mem_le64(config.plugged_size);
	requested=virtio_mem_le64(config.requested_size);
	if(unlikely(!block||block%PAGE_SIZE||(block&(block-1))!=0||
		addr%block||region%block||usable%block||requested%block||
		plugged%block||!region||region<block||plugged>usable||
		usable>region||requested>usable||addr>VIRT_MEMORY_SIZE||
		region>VIRT_MEMORY_SIZE-addr||block>SIZE_MAX))RET(EINVAL);
	if(unlikely(m->block_size&&(
		m->block_size!=block||m->addr!=addr||m->region_size!=region
	)))RET(EPROTO);
	m->block_size=block;
	m->addr=addr;
	m->region_size=region;
	m->usable_region_size=usable;
	m->requested_size=requested;
	if(plugged_out)*plugged_out=plugged;
	return 0;
}

static bool virtio_mem_queue_irq(virtio_queue*vq){
	virtio_mem*m=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!m))return false;
	if(virtio_queue_is_broken(vq))complete_all(&m->response_done);
	else complete(&m->response_done);
	return true;
}

static int virtio_mem_wait_response(virtio_mem*m){
	void*cookie;
	uint32_t used=0;
	int r;
	if(!sched_is_enabled()){
		while(!(cookie=virtio_queue_get_buf(m->vq,&used))){
			if(virtio_queue_is_broken(m->vq))RET(EIO);
			cpu_relax();
		}
	}else{
		do r=wait_for_completion_timeout(&m->response_done,VIRTIO_MEM_REQUEST_TIMEOUT_MS);
		while(r==EINTR);
		if(r)return r;
		cookie=virtio_queue_get_buf(m->vq,&used);
		if(!cookie&&virtio_queue_is_broken(m->vq))RET(EIO);
	}
	if(unlikely(cookie!=m||used<sizeof(m->response)))RET(EPROTO);
	return 0;
}

static int virtio_mem_send_request(
	virtio_mem*m,uint16_t type,uint64_t addr,uint16_t blocks,
	uint16_t*state_out
){
	virtio_sg sg[2];
	uint16_t response;
	int r;
	if(unlikely(
		!m||!m->vq||(!blocks&&type!=VIRTIO_MEM_REQ_UNPLUG_ALL)||
		(blocks&&type==VIRTIO_MEM_REQ_UNPLUG_ALL)
	))RET(EINVAL);
	if((r=mutex_lock(&m->request_lock))!=0)return r;
	memzero(&m->request,sizeof(m->request));
	memzero(&m->response,sizeof(m->response));
	m->request.type=virtio_mem_le16(type);
	m->request.u.plug.addr=virtio_mem_le64(addr);
	m->request.u.plug.nb_blocks=virtio_mem_le16(blocks);
	completion_reinit(&m->response_done);
	sg[0]=(virtio_sg){.addr=&m->request,.length=sizeof(m->request)};
	sg[1]=(virtio_sg){.addr=&m->response,.length=sizeof(m->response),.device_writes=true};
	if((r=virtio_queue_add(m->vq,sg,ARRAY_SIZE(sg),m))!=0)goto out;
	(void)virtio_queue_kick(m->vq);
	if((r=virtio_mem_wait_response(m))!=0)goto out;
	response=virtio_mem_le16(m->response.type);
	switch(response){
		case VIRTIO_MEM_RESP_ACK:r=0;break;
		case VIRTIO_MEM_RESP_BUSY:r=EBUSY;break;
		case VIRTIO_MEM_RESP_NACK:r=EAGAIN;break;
		case VIRTIO_MEM_RESP_ERROR:r=EIO;break;
		default:r=EPROTO;break;
	}
	if(!r&&state_out){
		if(type!=VIRTIO_MEM_REQ_STATE)r=EPROTO;
		else *state_out=virtio_mem_le16(m->response.u.state.state);
	}
out:
	mutex_unlock(&m->request_lock);
	return r;
}

static int virtio_mem_send(
	virtio_mem*m,uint16_t type,uint64_t addr,uint16_t blocks
){
	return virtio_mem_send_request(m,type,addr,blocks,NULL);
}

static int virtio_mem_query_state(
	virtio_mem*m,uint64_t addr,uint16_t blocks,uint16_t*state
){
	if(unlikely(!state))RET(EINVAL);
	return virtio_mem_send_request(m,VIRTIO_MEM_REQ_STATE,addr,blocks,state);
}

static virtio_mem_block*virtio_mem_last_block(virtio_mem*m){
	list*l=m?m->blocks.tail:NULL;
	return l?container_of(l,virtio_mem_block,node):NULL;
}

static bool virtio_mem_block_at(virtio_mem*m,uint64_t addr){
	list*l;
	if((l=list_first(m->blocks.head)))do{
		virtio_mem_block*block=container_of(l,virtio_mem_block,node);
		if(block->addr==addr)return true;
	}while((l=list_next(l)));
	return false;
}

static uint64_t virtio_mem_find_free(virtio_mem*m){
	uint64_t end=m->addr+m->usable_region_size;
	uint64_t addr;
	for(addr=m->addr;addr<end;addr+=m->block_size)
		if(!virtio_mem_block_at(m,addr))return addr;
	return UINT64_MAX;
}

static int virtio_mem_map_block(virtio_mem_block*block,virtio_mem*m){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uintn_t mapped=mm_map_kernel_phy_block(
		(uintn_t)block->addr,(size_t)m->block_size,MEM_HEAP,flags
	);
	if(unlikely(!mapped)){
		if(errno)(void)mm_unmap_virt(
			(uintn_t)VIRT_MEMORY_START+(uintn_t)block->addr,
			(size_t)m->block_size
		);
		return errno?:ERANGE;
	}
	block->mapped=mapped;
	return 0;
}

static int virtio_mem_unmap_block(virtio_mem_block*block,virtio_mem*m){
	int r;
	if(!block->mapped||block->mapped==block->addr)return 0;
	r=mm_unmap_virt(block->mapped,(size_t)m->block_size);
	if(!r)block->mapped=0;
	return r;
}

static int virtio_mem_restore_block(virtio_mem_block*block,virtio_mem*m){
	uint16_t state;
	int r;
	if((r=virtio_mem_query_state(m,block->addr,1,&state))!=0)return r;
	if(state==VIRTIO_MEM_STATE_UNPLUGGED){
		if((r=virtio_mem_send(m,VIRTIO_MEM_REQ_PLUG,block->addr,1))!=0)return r;
		state=VIRTIO_MEM_STATE_PLUGGED;
	}
	if(state!=VIRTIO_MEM_STATE_PLUGGED)return EPROTO;
	if(!block->mapped&&(r=virtio_mem_map_block(block,m))!=0)return r;
	if(!block->online&&(r=mm_page_hotplug_online(block->range))!=0)return r;
	block->online=true;
	block->quarantined=false;
	return 0;
}

static int virtio_mem_plug_one(virtio_mem*m){
	virtio_mem_block*block;
	uint64_t addr;
	uint16_t state;
	int r;
	if(unlikely(m->plugged_size>=m->requested_size))return 0;
	if(unlikely(!(block=zalloc(sizeof(*block)))))return ENOMEM;
	if((addr=virtio_mem_find_free(m))==UINT64_MAX){
		free(block);
		return ENOSPC;
	}
	block->addr=addr;
	block->range=mm_page_hotplug_register((uintn_t)addr,(size_t)m->block_size);
	if(unlikely(!block->range)){r=errno?:ENOMEM;goto fail;}
	if((r=virtio_mem_map_block(block,m))!=0)goto fail_range;
	if((r=virtio_mem_send(m,VIRTIO_MEM_REQ_PLUG,addr,1))!=0)goto fail_map;
	if((r=virtio_mem_query_state(m,addr,1,&state))!=0||state!=VIRTIO_MEM_STATE_PLUGGED){
		int rollback=virtio_mem_send(m,VIRTIO_MEM_REQ_UNPLUG,addr,1);
		if(!r)r=EPROTO;
		if(!rollback)goto fail_map;
		block->quarantined=true;
		list_queue_push(&m->blocks,&block->node);
		m->plugged_size+=m->block_size;
		return r;
	}
	if((r=mm_page_hotplug_online(block->range))!=0){
		int rollback=virtio_mem_send(m,VIRTIO_MEM_REQ_UNPLUG,addr,1);
		if(!rollback)goto fail_map;
		block->quarantined=true;
		list_queue_push(&m->blocks,&block->node);
		m->plugged_size+=m->block_size;
		return r;
	}
	block->online=true;
	list_queue_push(&m->blocks,&block->node);
	m->plugged_size+=m->block_size;
	return 0;
fail_map:
	(void)virtio_mem_unmap_block(block,m);
fail_range:
	(void)mm_page_hotplug_unregister(block->range);
fail:
	free(block);
	return r;
}

static int virtio_mem_unplug_one(virtio_mem*m){
	virtio_mem_block*block=virtio_mem_last_block(m);
	uint16_t state;
	int r;
	if(!block)return ENOENT;
	if(block->quarantined)return virtio_mem_restore_block(block,m);
	if((r=virtio_mem_query_state(m,block->addr,1,&state))!=0)return r;
	if(state!=VIRTIO_MEM_STATE_PLUGGED)return EPROTO;
	if((r=mm_page_hotplug_offline(block->range))!=0)return r;
	block->online=false;
	if((r=virtio_mem_unmap_block(block,m))!=0){
		block->quarantined=true;
		(void)virtio_mem_restore_block(block,m);
		return r;
	}
	block->mapped=0;
	if((r=virtio_mem_send(m,VIRTIO_MEM_REQ_UNPLUG,block->addr,1))!=0){
		block->quarantined=true;
		(void)virtio_mem_restore_block(block,m);
		return r;
	}
	if((r=virtio_mem_query_state(m,block->addr,1,&state))!=0||state!=VIRTIO_MEM_STATE_UNPLUGGED){
		block->quarantined=true;
		if(!r)r=EPROTO;
		return r;
	}
	list_queue_remove(&m->blocks,&block->node);
	if(m->plugged_size>=m->block_size)m->plugged_size-=m->block_size;
	(void)mm_page_hotplug_unregister(block->range);
	free(block);
	return 0;
}

static int virtio_mem_update(virtio_mem*m){
	int r;
	if(m->unplug_all_required){
		r=virtio_mem_send(m,VIRTIO_MEM_REQ_UNPLUG_ALL,0,0);
		if(r)return r;
		m->unplug_all_required=false;
		m->plugged_size=0;
	}
	{
		uint64_t plugged;
		if((r=virtio_mem_refresh_config(m,&plugged))!=0)return r;
		if(unlikely(plugged!=m->plugged_size))return EPROTO;
	}
	for(list*l=list_first(m->blocks.head);l;l=list_next(l)){
		virtio_mem_block*block=container_of(l,virtio_mem_block,node);
		if(block->quarantined&&(r=virtio_mem_restore_block(block,m))!=0)return r;
	}
	while(m->plugged_size<m->requested_size){
		if((r=virtio_mem_plug_one(m))!=0)return r;
	}
	while(m->plugged_size>m->requested_size){
		if((r=virtio_mem_unplug_one(m))!=0)return r;
	}
	return 0;
}

static void virtio_mem_work(work_struct*work){
	virtio_mem*m=container_of(to_delayed_work(work),virtio_mem,work);
	int r;
	if(__atomic_load_n(&m->stopping,__ATOMIC_ACQUIRE))return;
	if((r=mutex_lock(&m->state_lock))==0){
		r=virtio_mem_update(m);
		mutex_unlock(&m->state_lock);
		if(r&&r!=EBUSY&&r!=EAGAIN)log_warn("VirtIO memory update failed: %s",strerror(r));
	}
	if(!__atomic_load_n(&m->stopping,__ATOMIC_ACQUIRE))
		(void)schedule_delayed_work(&m->work,VIRTIO_MEM_WORK_MS);
}

static int virtio_mem_start_worker(virtio_mem*m){
	if(unlikely(!m))return EINVAL;
	__atomic_store_n(&m->stopping,false,__ATOMIC_RELEASE);
	(void)schedule_delayed_work(&m->work,VIRTIO_MEM_WORK_MS);
	return 0;
}

static void virtio_mem_stop_worker(virtio_mem*m){
	__atomic_store_n(&m->stopping,true,__ATOMIC_RELEASE);
	(void)cancel_delayed_work_sync(&m->work);
}

static void virtio_mem_config_changed(virtio_device*vdev){
	virtio_mem*m=vdev?vdev->driver_data:NULL;
	// at once, rather than at its next turn
	if(m&&!__atomic_load_n(&m->stopping,__ATOMIC_ACQUIRE))(void)mod_delayed_work(system_wq,&m->work,0);
}

static int virtio_mem_prepare_remove(virtio_device*vdev){
	virtio_mem*m=vdev?vdev->driver_data:NULL;
	if(!m)return 0;
	virtio_mem_stop_worker(m);
	if(mutex_lock(&m->state_lock)!=0){
		(void)virtio_mem_start_worker(m);
		return EBUSY;
	}
	while(m->blocks.head){
		int r=virtio_mem_unplug_one(m);
		if(r){
			mutex_unlock(&m->state_lock);
			(void)virtio_mem_start_worker(m);
			return EBUSY;
		}
	}
	mutex_unlock(&m->state_lock);
	return 0;
}

static void virtio_mem_cancel_remove(virtio_device*vdev){
	virtio_mem*m=vdev?vdev->driver_data:NULL;
	int r;
	if(!m)return;
	if((r=virtio_mem_start_worker(m))!=0)
		log_error("virtio-mem: failed to resume worker after cancelled remove: %s",strerror(r));
}

static int virtio_mem_probe(virtio_device*vdev){
	virtio_mem*m;
	uint64_t plugged;
	uint16_t qsize;
	int r;
	uint64_t wanted=BIT(VIRTIO_MEM_F_UNPLUGGED_INACCESSIBLE);
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_MEM))RET(EINVAL);
	if(unlikely(!(m=zalloc(sizeof(*m)))))RET(ENOMEM);
	m->vdev=vdev;
	m->blocks=list_queue_initiator;
	mutex_init(&m->request_lock,"virtio-mem-request");
	mutex_init(&m->state_lock,"virtio-mem-state");
	INIT_DELAYED_WORK(&m->work,virtio_mem_work);
	completion_init(&m->response_done,"virtio-mem-response");
	vdev->driver_data=m;
	if((r=virtio_negotiate_features(vdev,wanted))!=0)goto fail;
	if((r=virtio_mem_refresh_config(m,&plugged))!=0)goto fail;
	m->plugged_size=plugged;
	m->unplug_all_required=plugged!=0;
	qsize=vdev->ops->get_queue_size(vdev,VIRTIO_MEM_QUEUE);
	if(!qsize){
		r=ENOSPC;
		goto fail;
	}
	if(!(m->vq=virtio_queue_create(vdev,VIRTIO_MEM_QUEUE,qsize))){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(m->vq,virtio_mem_queue_irq);
	vdev->config_changed=virtio_mem_config_changed;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail;
	if((r=virtio_mem_start_worker(m))!=0)goto fail;
	log_debug("virtio-mem: region 0x%"FMT_H64" size 0x%"FMT_H64" block 0x%"FMT_H64,
		m->addr,m->region_size,m->block_size);
	return 0;
fail:
	virtio_mem_stop_worker(m);
	if(m->vq)virtio_queue_delete(m->vq);
	virtio_reset_device(vdev);
	vdev->driver_data=NULL;
	free(m);
	return r;
}

static void virtio_mem_remove(virtio_device*vdev){
	virtio_mem*m=vdev?vdev->driver_data:NULL;
	if(!m)return;
	vdev->config_changed=NULL;
	// stopped by prepare_remove already, as a rule; nothing of it may run once m is gone
	virtio_mem_stop_worker(m);
	virtio_reset_device(vdev);
	if(m->vq){
		virtio_queue_delete(m->vq);
		m->vq=NULL;
	}
	// once more with the device quiet, after a config change that looked at stopping before it was set
	(void)cancel_delayed_work_sync(&m->work);
	vdev->driver_data=NULL;
	free(m);
}

static const virtio_device_id virtio_mem_ids[]={
	{VIRTIO_ID_MEM,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver virtio_mem_driver={
	.name="virtio-mem",
	.ids=virtio_mem_ids,
	.features=BIT(VIRTIO_MEM_F_UNPLUGGED_INACCESSIBLE),
	.probe=virtio_mem_probe,
	.prepare_remove=virtio_mem_prepare_remove,
	.cancel_remove=virtio_mem_cancel_remove,
	.remove=virtio_mem_remove,
};

static void virtio_mem_register(void){
	int r=virtio_register_driver(&virtio_mem_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-mem: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(virtio_mem_register);
