/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VirtIO balloon page management, based on Linux virtio_balloon.c. */

#define TAG "virtio-balloon"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/page.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/task/workqueue.h>
#include<platform.h>

#define VIRTIO_ID_BALLOON               5U
#define VIRTIO_BALLOON_F_MUST_TELL_HOST 0U
#define VIRTIO_BALLOON_F_STATS_VQ       1U
#define VIRTIO_BALLOON_F_DEFLATE_ON_OOM 2U
#define VIRTIO_BALLOON_PFN_SHIFT        12U
#define VIRTIO_BALLOON_VQ_INFLATE       0U
#define VIRTIO_BALLOON_VQ_DEFLATE       1U
#define VIRTIO_BALLOON_VQ_STATS         2U
#define VIRTIO_BALLOON_PFNS_MAX         256U
#define VIRTIO_BALLOON_POLL_MS          100U
#define VIRTIO_BALLOON_RECLAIM_SNAPSHOT 64U
#define VIRTIO_BALLOON_S_MEMFREE         4U
#define VIRTIO_BALLOON_S_MEMTOT          5U
#define VIRTIO_BALLOON_S_AVAIL           6U
#define VIRTIO_BALLOON_STATS_COUNT       3U

#if PAGE_SIZE_BITS<VIRTIO_BALLOON_PFN_SHIFT
#error "VirtIO balloon requires a page size of at least 4 KiB"
#endif

#define VIRTIO_BALLOON_PFNS_PER_PAGE \
	(1U<<(PAGE_SIZE_BITS-VIRTIO_BALLOON_PFN_SHIFT))

typedef struct virtio_balloon virtio_balloon;
typedef struct virtio_balloon_stat virtio_balloon_stat;

struct virtio_balloon_stat{
	uint16_t tag;
	uint64_t value;
}cdecl_attr(packed);
static_assert(sizeof(virtio_balloon_stat)==10,"VirtIO balloon statistic ABI mismatch");

struct virtio_balloon{
	virtio_device*vdev;
	virtio_queue*inflate;
	virtio_queue*deflate;
	virtio_queue*stats_queue;
	completion completion;
	completion reclaim_idle;
	mutex state_lock;
	// the balloon brought to its target and the statistics sent, every VIRTIO_BALLOON_POLL_MS and when kicked
	delayed_work work;
	list reclaim_node;
	list_queue pages;
	uint32_t pfns[VIRTIO_BALLOON_PFNS_MAX];
	virtio_balloon_stat stats[VIRTIO_BALLOON_STATS_COUNT];
	uint32_t actual;
	unsigned reclaim_users;
	bool pending;
	bool stats_pending;
	bool stopping;
	bool preparing_remove;
	bool reclaim_attached;
	bool reclaim_removing;
};

static spinlock vballoon_reclaim_lock=spinlock_initiator;
static list*vballoon_reclaimers;
static bool vballoon_reclaim_ready;

static uint16_t vballoon_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint32_t vballoon_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint64_t vballoon_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static int vballoon_read_config(virtio_balloon*b,unsigned offset,uint32_t*value){
	if(unlikely(!b||!value||!b->vdev->ops->read_config))RET(ENOTSUP);
	CHKRET(b->vdev->ops->read_config(b->vdev,offset,value,sizeof(*value)));
	*value=vballoon_le32(*value);
	return 0;
}

static int vballoon_write_actual(virtio_balloon*b){
	uint32_t value=vballoon_le32(b->actual);
	if(unlikely(!b->vdev->ops->write_config))RET(ENOTSUP);
	return b->vdev->ops->write_config(b->vdev,4,&value,sizeof(value));
}

static bool vballoon_queue_irq(virtio_queue*vq){
	virtio_balloon*b=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!b||!__atomic_load_n(&b->pending,__ATOMIC_ACQUIRE)))return false;
	if(virtio_queue_is_broken(vq))complete_all(&b->completion);
	else complete(&b->completion);
	return true;
}

static void vballoon_set_stat(virtio_balloon*b,size_t index,uint16_t tag,uint64_t value){
	b->stats[index].tag=vballoon_le16(tag);
	b->stats[index].value=vballoon_le64(value);
}

static void vballoon_fill_stats(virtio_balloon*b){
	uint64_t free_bytes=(uint64_t)mm_page_free_count()*PAGE_SIZE;
	uint64_t total_bytes=(uint64_t)mm_page_total_count()*PAGE_SIZE;
	vballoon_set_stat(b,0,VIRTIO_BALLOON_S_MEMFREE,free_bytes);
	vballoon_set_stat(b,1,VIRTIO_BALLOON_S_MEMTOT,total_bytes);
	vballoon_set_stat(b,2,VIRTIO_BALLOON_S_AVAIL,free_bytes);
}

static int vballoon_queue_stats(virtio_balloon*b){
	virtio_sg sg;
	vballoon_fill_stats(b);
	sg=(virtio_sg){
		.addr=b->stats,
		.length=sizeof(b->stats),
		.device_writes=false,
	};
	CHKRET(virtio_queue_add(b->stats_queue,&sg,1,b));
	virtio_queue_kick(b->stats_queue);
	return 0;
}

// its work run at once, rather than at its next turn; from an interrupt handler too
static void vballoon_kick(virtio_balloon*b){
	if(!__atomic_load_n(&b->stopping,__ATOMIC_ACQUIRE))(void)mod_delayed_work(system_wq,&b->work,0);
}

static bool vballoon_stats_irq(virtio_queue*vq){
	virtio_balloon*b=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!b))return false;
	__atomic_store_n(&b->stats_pending,true,__ATOMIC_RELEASE);
	vballoon_kick(b);
	return true;
}

static int vballoon_refresh_stats(virtio_balloon*b){
	uint32_t used=0;
	void*cookie;
	if(unlikely(!(cookie=virtio_queue_get_buf(b->stats_queue,&used))))RET(EAGAIN);
	if(unlikely(cookie!=b))RET(EPROTO);
	(void)used;
	return vballoon_queue_stats(b);
}

static int vballoon_wait(virtio_balloon*b,virtio_queue*queue,size_t length){
	void*cookie;
	uint32_t used=0;
	int r;
	if(!sched_is_enabled()){
		while(!(cookie=virtio_queue_get_buf(queue,&used))){
			if(virtio_queue_is_broken(queue))RET(EIO);
			cpu_relax();
		}
	}else{
		while(!(cookie=virtio_queue_get_buf(queue,&used))){
			if(virtio_queue_is_broken(queue))RET(EIO);
			r=wait_for_completion(&b->completion);
			if(r&&r!=EINTR)return r;
			if(r==EINTR)task_yield();
		}
	}
	__atomic_store_n(&b->pending,false,__ATOMIC_RELEASE);
	(void)used;
	(void)length;
	if(unlikely(cookie!=b))RET(EIO);
	return 0;
}

static int vballoon_send_pfns(
	virtio_balloon*b,virtio_queue*queue,page**pages,size_t count
){
	virtio_sg sg;
	size_t pfn_count=0;
	int r;
	if(unlikely(!count||count>VIRTIO_BALLOON_PFNS_MAX/VIRTIO_BALLOON_PFNS_PER_PAGE))RET(EINVAL);
	for(size_t i=0;i<count;i++){
		uintn_t pfn=page_to_phys(pages[i])>>VIRTIO_BALLOON_PFN_SHIFT;
		for(unsigned j=0;j<VIRTIO_BALLOON_PFNS_PER_PAGE;j++){
			if(pfn>UINT32_MAX-j)RET(ERANGE);
			b->pfns[pfn_count++]=vballoon_le32((uint32_t)(pfn+j));
		}
	}
	sg=(virtio_sg){
		.addr=b->pfns,
		.length=pfn_count*sizeof(*b->pfns),
		.device_writes=false,
	};
	completion_reinit(&b->completion);
	__atomic_store_n(&b->pending,true,__ATOMIC_RELEASE);
	if((r=virtio_queue_add(queue,&sg,1,b))!=0){
		__atomic_store_n(&b->pending,false,__ATOMIC_RELEASE);
		return r;
	}
	virtio_queue_kick(queue);
	return vballoon_wait(b,queue,sg.length);
}

static int vballoon_inflate_locked(virtio_balloon*b,uint32_t target){
	page*pages[VIRTIO_BALLOON_PFNS_MAX/VIRTIO_BALLOON_PFNS_PER_PAGE];
	uint32_t remaining=target-b->actual;
	while(remaining>=VIRTIO_BALLOON_PFNS_PER_PAGE){
		size_t count=MIN(
			(size_t)(remaining/VIRTIO_BALLOON_PFNS_PER_PAGE),
			ARRAY_SIZE(pages)
		);
		size_t allocated=0;
		int r;
		for(;allocated<count;allocated++){
			if(!(pages[allocated]=alloc_pages_flags(0,MM_ALLOC_RECLAIM)))break;
			list_queue_push(&b->pages,&pages[allocated]->node);
		}
		if(!allocated)RET(ENOMEM);
		if((r=vballoon_send_pfns(b,b->inflate,pages,allocated))!=0){
			for(size_t i=0;i<allocated;i++){
				list_queue_remove(&b->pages,&pages[i]->node);
				free_page(pages[i]);
			}
			return r;
		}
		b->actual+=(uint32_t)(allocated*VIRTIO_BALLOON_PFNS_PER_PAGE);
		remaining=target-b->actual;
		if(allocated<count)RET(ENOMEM);
	}
	return vballoon_write_actual(b);
}

static int vballoon_deflate_locked(virtio_balloon*b,uint32_t target){
	page*pages[VIRTIO_BALLOON_PFNS_MAX/VIRTIO_BALLOON_PFNS_PER_PAGE];
	uint32_t excess=b->actual-target;
	while(excess>=VIRTIO_BALLOON_PFNS_PER_PAGE&&!list_queue_empty(&b->pages)){
		size_t count=MIN(
			(size_t)(excess/VIRTIO_BALLOON_PFNS_PER_PAGE),
			ARRAY_SIZE(pages)
		);
		int r;
		for(size_t i=0;i<count;i++){
			list*node=list_queue_pop(&b->pages);
			if(!node){
				count=i;
				break;
			}
			pages[i]=container_of(node,page,node);
		}
		if(!count)break;
		if((r=vballoon_send_pfns(b,b->deflate,pages,count))!=0){
			for(size_t i=0;i<count;i++)list_queue_push(&b->pages,&pages[i]->node);
			return r;
		}
		for(size_t i=0;i<count;i++)free_page(pages[i]);
		b->actual-=(uint32_t)(count*VIRTIO_BALLOON_PFNS_PER_PAGE);
		excess=b->actual-target;
	}
	return vballoon_write_actual(b);
}

static void vballoon_reclaim_attach(virtio_balloon*b){
	if(unlikely(!b||b->reclaim_attached))return;
	completion_reinit(&b->reclaim_idle);
	spinlock_lock(&vballoon_reclaim_lock);
	if(!b->reclaim_attached){
		b->reclaim_removing=false;
		b->reclaim_node.prev=b->reclaim_node.next=NULL;
		list_obj_insert(&vballoon_reclaimers,&b->reclaim_node);
		b->reclaim_attached=true;
	}
	spinlock_unlock(&vballoon_reclaim_lock);
}

static void vballoon_reclaim_detach(virtio_balloon*b){
	bool wait;
	if(unlikely(!b))return;
	spinlock_lock(&vballoon_reclaim_lock);
	if(b->reclaim_attached){
		list_obj_strip(&vballoon_reclaimers,&b->reclaim_node);
		b->reclaim_attached=false;
	}
	b->reclaim_removing=true;
	wait=b->reclaim_users!=0;
	spinlock_unlock(&vballoon_reclaim_lock);
	while(wait){
		if(wait_for_completion(&b->reclaim_idle)!=0)task_yield();
		spinlock_lock(&vballoon_reclaim_lock);
		wait=b->reclaim_users!=0;
		spinlock_unlock(&vballoon_reclaim_lock);
	}
}

static void vballoon_reclaim_put(virtio_balloon*b){
	bool idle=false;
	spinlock_lock(&vballoon_reclaim_lock);
	if(b->reclaim_users)b->reclaim_users--;
	if(b->reclaim_removing&&!b->reclaim_users)idle=true;
	spinlock_unlock(&vballoon_reclaim_lock);
	if(idle)complete_all(&b->reclaim_idle);
}

static size_t vballoon_reclaim_snapshot(virtio_balloon**snapshot,size_t capacity){
	size_t count=0;
	list*node;
	if(unlikely(!snapshot||!capacity))return 0;
	spinlock_lock(&vballoon_reclaim_lock);
	if((node=list_first(vballoon_reclaimers)))do{
		container_val(b,node,virtio_balloon,reclaim_node);
		if(b->reclaim_removing)continue;
		b->reclaim_users++;
		snapshot[count++]=b;
	}while(count<capacity&&(node=list_next(node)));
	spinlock_unlock(&vballoon_reclaim_lock);
	return count;
}

static size_t vballoon_reclaim_count(void*private){
	virtio_balloon*snapshot[VIRTIO_BALLOON_RECLAIM_SNAPSHOT];
	size_t count=0;
	size_t devices;
	(void)private;
	devices=vballoon_reclaim_snapshot(snapshot,ARRAY_SIZE(snapshot));
	for(size_t index=0;index<devices;index++){
		virtio_balloon*b=snapshot[index];
		size_t available;
		if(mutex_trylock(&b->state_lock)==0){
			available=b->actual/VIRTIO_BALLOON_PFNS_PER_PAGE;
			mutex_unlock(&b->state_lock);
			count=SIZE_MAX-count<available?SIZE_MAX:count+available;
		}
		vballoon_reclaim_put(b);
	}
	return count;
}

static size_t vballoon_reclaim_scan(void*private,size_t target){
	virtio_balloon*snapshot[VIRTIO_BALLOON_RECLAIM_SNAPSHOT];
	size_t count,reclaimed=0;
	(void)private;
	if(unlikely(!target))return 0;
	count=vballoon_reclaim_snapshot(snapshot,ARRAY_SIZE(snapshot));
	for(size_t index=0;index<count;index++){
		virtio_balloon*b=snapshot[index];
		if(reclaimed<target&&mutex_trylock(&b->state_lock)==0){
			size_t available=b->actual/VIRTIO_BALLOON_PFNS_PER_PAGE;
			size_t release=MIN(target-reclaimed,available);
			uint32_t before=b->actual;
			uint32_t new_target=before-(uint32_t)(release*VIRTIO_BALLOON_PFNS_PER_PAGE);
			if(release)(void)vballoon_deflate_locked(b,new_target);
			reclaimed+=(before-b->actual)/VIRTIO_BALLOON_PFNS_PER_PAGE;
			mutex_unlock(&b->state_lock);
		}
		vballoon_reclaim_put(b);
	}
	return reclaimed;
}

static mm_shrinker vballoon_shrinker={
	.name="virtio-balloon",
	.count=vballoon_reclaim_count,
	.scan=vballoon_reclaim_scan,
};

static int vballoon_update(virtio_balloon*b){
	uint64_t aligned;
	uint32_t target;
	int r;
	if((r=vballoon_read_config(b,0,&target))!=0)return r;
	aligned=((uint64_t)target+VIRTIO_BALLOON_PFNS_PER_PAGE-1U)&
		~((uint64_t)VIRTIO_BALLOON_PFNS_PER_PAGE-1U);
	if(aligned>UINT32_MAX)
		aligned=UINT32_MAX&~((uint32_t)VIRTIO_BALLOON_PFNS_PER_PAGE-1U);
	target=(uint32_t)aligned;
	mutex_lock_uninterruptible(&b->state_lock);
	if(__atomic_load_n(&b->preparing_remove,__ATOMIC_ACQUIRE)){
		mutex_unlock(&b->state_lock);
		return 0;
	}
	if(target==b->actual)r=0;
	else if(target>b->actual)r=vballoon_inflate_locked(b,target);
	else r=vballoon_deflate_locked(b,target);
	mutex_unlock(&b->state_lock);
	return r;
}

static void vballoon_config_changed(virtio_device*vdev){
	virtio_balloon*b=vdev?vdev->driver_data:NULL;
	if(b)vballoon_kick(b);
}

static void vballoon_work(work_struct*work){
	virtio_balloon*b=container_of(to_delayed_work(work),virtio_balloon,work);
	int r;
	if(__atomic_load_n(&b->stopping,__ATOMIC_ACQUIRE))return;
	r=vballoon_update(b);
	if(r&&r!=ENOMEM)log_warn("VirtIO balloon update failed: %s",strerror(r));
	if(b->stats_queue&&__atomic_exchange_n(&b->stats_pending,false,__ATOMIC_ACQ_REL)){
		r=vballoon_refresh_stats(b);
		if(r==EAGAIN)__atomic_store_n(&b->stats_pending,true,__ATOMIC_RELEASE);
		else if(r)log_warn("VirtIO balloon statistics update failed: %s",strerror(r));
	}
	if(!__atomic_load_n(&b->stopping,__ATOMIC_ACQUIRE))
		(void)schedule_delayed_work(&b->work,VIRTIO_BALLOON_POLL_MS);
}

static void vballoon_stop_work(virtio_balloon*b){
	__atomic_store_n(&b->stopping,true,__ATOMIC_RELEASE);
	(void)cancel_delayed_work_sync(&b->work);
}

static int vballoon_probe(virtio_device*vdev){
	virtio_balloon*b;
	uint16_t inflate_size,deflate_size,stats_size=0;
	int r;
	uint64_t wanted=BIT(VIRTIO_BALLOON_F_MUST_TELL_HOST)|BIT(VIRTIO_BALLOON_F_STATS_VQ);
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_BALLOON))RET(EINVAL);
	if(vballoon_reclaim_ready)wanted|=BIT(VIRTIO_BALLOON_F_DEFLATE_ON_OOM);
	if(unlikely(!(b=zalloc(sizeof(*b)))))RET(ENOMEM);
	b->vdev=vdev;
	b->pages=list_queue_initiator;
	mutex_init(&b->state_lock,"virtio-balloon-state");
	completion_init(&b->reclaim_idle,"virtio-balloon-reclaim");
	INIT_DELAYED_WORK(&b->work,vballoon_work);
	vdev->driver_data=b;
	vdev->config_changed=vballoon_config_changed;
	if((r=virtio_negotiate_features(vdev,wanted))!=0)goto fail;
	b->actual=0;
	if((r=vballoon_write_actual(b))!=0)goto fail;
	inflate_size=vdev->ops->get_queue_size(vdev,VIRTIO_BALLOON_VQ_INFLATE);
	deflate_size=vdev->ops->get_queue_size(vdev,VIRTIO_BALLOON_VQ_DEFLATE);
	if(vdev->features&BIT(VIRTIO_BALLOON_F_STATS_VQ))
		stats_size=vdev->ops->get_queue_size(vdev,VIRTIO_BALLOON_VQ_STATS);
	if(!inflate_size||!deflate_size){
		r=ENOSPC;
		goto fail;
	}
	if(!(b->inflate=virtio_queue_create(vdev,VIRTIO_BALLOON_VQ_INFLATE,inflate_size))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(!(b->deflate=virtio_queue_create(vdev,VIRTIO_BALLOON_VQ_DEFLATE,deflate_size))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((vdev->features&BIT(VIRTIO_BALLOON_F_STATS_VQ))&&!stats_size){
		r=ENOSPC;
		goto fail;
	}
	if(stats_size&&!(b->stats_queue=virtio_queue_create(vdev,VIRTIO_BALLOON_VQ_STATS,stats_size))){
		r=errno?:ENOMEM;
		goto fail;
	}
	completion_init(&b->completion,"virtio-balloon");
	virtio_queue_set_callback(b->inflate,vballoon_queue_irq);
	virtio_queue_set_callback(b->deflate,vballoon_queue_irq);
	if(b->stats_queue){
		virtio_queue_set_callback(b->stats_queue,vballoon_stats_irq);
		if((r=vballoon_queue_stats(b))!=0)goto fail;
	}
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)
		goto fail;
	(void)schedule_delayed_work(&b->work,0);
	if(vdev->features&BIT(VIRTIO_BALLOON_F_DEFLATE_ON_OOM))
		vballoon_reclaim_attach(b);
	log_debug("VirtIO balloon: %"FMT_U32" pages currently assigned",b->actual);
	return 0;
fail:
	__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
	vdev->config_changed=NULL;
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	vballoon_stop_work(b);
	mutex_lock_uninterruptible(&b->state_lock);
	while(!list_queue_empty(&b->pages)){
		list*node=list_queue_pop(&b->pages);
		if(node)free_page(container_of(node,page,node));
	}
	mutex_unlock(&b->state_lock);
	if(b->stats_queue)virtio_queue_delete(b->stats_queue);
	if(b->deflate)virtio_queue_delete(b->deflate);
	if(b->inflate)virtio_queue_delete(b->inflate);
	vdev->driver_data=NULL;
	__atomic_store_n(&vdev->removing,false,__ATOMIC_RELEASE);
	free(b);
	return r;
}

static int vballoon_prepare_remove(virtio_device*vdev){
	virtio_balloon*b=vdev?vdev->driver_data:NULL;
	bool reclaim;
	int r=0;
	if(!b)return 0;
	reclaim=!!(vdev->features&BIT(VIRTIO_BALLOON_F_DEFLATE_ON_OOM));
	__atomic_store_n(&b->preparing_remove,true,__ATOMIC_RELEASE);
	vballoon_kick(b);
	if(reclaim)vballoon_reclaim_detach(b);
	mutex_lock_uninterruptible(&b->state_lock);
	if(b->actual)r=vballoon_deflate_locked(b,0);
	if(!r&&(b->actual||!list_queue_empty(&b->pages)))r=EIO;
	mutex_unlock(&b->state_lock);
	if(!r)return 0;
	__atomic_store_n(&b->preparing_remove,false,__ATOMIC_RELEASE);
	if(reclaim)vballoon_reclaim_attach(b);
	vballoon_kick(b);
	return r;
}

static void vballoon_cancel_remove(virtio_device*vdev){
	virtio_balloon*b=vdev?vdev->driver_data:NULL;
	if(!b)return;
	__atomic_store_n(&b->preparing_remove,false,__ATOMIC_RELEASE);
	if(vdev->features&BIT(VIRTIO_BALLOON_F_DEFLATE_ON_OOM))vballoon_reclaim_attach(b);
	vballoon_kick(b);
}

static void vballoon_remove(virtio_device*vdev){
	virtio_balloon*b=vdev?vdev->driver_data:NULL;
	if(!b)return;
	vdev->config_changed=NULL;
	vballoon_stop_work(b);
	mutex_lock_uninterruptible(&b->state_lock);
	while(!list_queue_empty(&b->pages)){
		list*node=list_queue_pop(&b->pages);
		if(node)free_page(container_of(node,page,node));
	}
	mutex_unlock(&b->state_lock);
	virtio_reset_device(vdev);
	if(b->stats_queue)virtio_queue_delete(b->stats_queue);
	if(b->deflate)virtio_queue_delete(b->deflate);
	if(b->inflate)virtio_queue_delete(b->inflate);
	/*
	 * Once more with the device quiet: an interrupt that looked at stopping
	 * before it was set may have queued it after the first cancel.
	 */
	(void)cancel_delayed_work_sync(&b->work);
	vdev->driver_data=NULL;
	free(b);
}

static const virtio_device_id vballoon_ids[]={
	{VIRTIO_ID_BALLOON,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vballoon_driver={
	.name="virtio-balloon",
	.ids=vballoon_ids,
	.features=BIT(VIRTIO_BALLOON_F_MUST_TELL_HOST)|BIT(VIRTIO_BALLOON_F_STATS_VQ),
	.probe=vballoon_probe,
	.prepare_remove=vballoon_prepare_remove,
	.cancel_remove=vballoon_cancel_remove,
	.remove=vballoon_remove,
};

static void vballoon_register(void){
	int r=mm_shrinker_register(&vballoon_shrinker);
	if(!r||r==EALREADY){
		vballoon_reclaim_ready=true;
		vballoon_driver.features|=BIT(VIRTIO_BALLOON_F_DEFLATE_ON_OOM);
	}else log_warn("failed to register VirtIO balloon shrinker: %s",strerror(r));
	r=virtio_register_driver(&vballoon_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-balloon: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vballoon_register);
