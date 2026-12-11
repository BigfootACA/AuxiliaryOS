/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<kernel/dma/buffer-access.h>
#include<kernel/media/buffers.h>
#include<kernel/task/sync.h>

typedef struct media_buffer_slot{
	dma_buf*buf;
	dma_buf_attachment*attach;
	uint64_t cookie;
	bool retiring;
}media_buffer_slot;

struct media_buffers{
	mutex lock;
	dma_buf_import_ops ops;
	void*device;
	uint64_t cookie;
	media_buffer_slot slots[MEDIA_BUFFER_SLOTS];
};

media_buffers*media_buffers_new(const dma_buf_import_ops*ops,void*device){
	if(!ops||!ops->get||!ops->put)return NULL;
	media_buffers*t=zalloc(sizeof(*t));
	if(!t)return NULL;
	mutex_init(&t->lock,"media-buffers");
	t->ops=*ops;
	t->device=device;
	t->ops.get(t->device);
	return t;
}

static void slot_release(media_buffer_slot*s){
	dma_buf_detach(s->attach);
	dma_buf_put(s->buf);
	*s=(media_buffer_slot){0};
}

void media_buffers_free(media_buffers*t){
	if(!t)return;
	for(unsigned i=0;i<MEDIA_BUFFER_SLOTS;i++){
		if(t->slots[i].attach)dma_buf_access_owner_dead(t->slots[i].attach);
		slot_release(&t->slots[i]);
	}
	t->ops.put(t->device);
	free(t);
}

static void reap_slots(media_buffers*t){
	for(unsigned i=0;i<MEDIA_BUFFER_SLOTS;i++){
		media_buffer_slot*s=&t->slots[i];
		if(s->retiring&&!dma_buf_attachment_busy(s->attach))slot_release(s);
	}
}

int media_buffers_register(media_buffers*t,const media_buffer_item*items,
	unsigned count,uint64_t*cookies){
	if(!t||!items||!cookies||!count||count>MEDIA_BUFFER_BATCH)return EINVAL;
	media_buffer_slot staged[MEDIA_BUFFER_BATCH]={0};
	uint64_t indexes=0;
	int r=0;
	mutex_lock_uninterruptible(&t->lock);
	reap_slots(t);
	if(t->cookie>UINT64_MAX-count){r=EOVERFLOW;goto out;}
	for(unsigned i=0;i<count;i++){
		const media_buffer_item*item=&items[i];
		media_buffer_slot*s=&staged[i];
		if(item->index>=MEDIA_BUFFER_SLOTS){r=EINVAL;goto out;}
		uint64_t bit=UINT64_C(1)<<item->index;
		if((indexes&bit)||t->slots[item->index].buf){r=EBUSY;goto out;}
		indexes|=bit;
		if((r=dma_buf_get(item->fd,true,&s->buf)))goto out;
		r=aux_media_layout_validate_extents(&item->layout,item->lengths,dma_buf_size(s->buf));
		if(r)goto out;
		/* One writable binding per backing store in this table. */
		for(unsigned j=0;j<MEDIA_BUFFER_SLOTS;j++)
			if(t->slots[j].buf==s->buf){r=EBUSY;goto out;}
		for(unsigned j=0;j<i;j++)if(staged[j].buf==s->buf){r=EBUSY;goto out;}
		r=dma_buf_attach(s->buf,&t->ops,t->device,DMA_FROM_DEVICE,&s->attach);
		if(r)goto out;
	}
	for(unsigned i=0;i<count;i++){
		staged[i].cookie=++t->cookie;
		t->slots[items[i].index]=staged[i];
		cookies[i]=staged[i].cookie;
	}
out:
	if(r)while(count)slot_release(&staged[--count]);
	mutex_unlock(&t->lock);
	return r;
}

int media_buffers_unregister(media_buffers*t,unsigned index,uint64_t cookie,bool*pending){
	if(!t||index>=MEDIA_BUFFER_SLOTS||!pending)return EINVAL;
	mutex_lock_uninterruptible(&t->lock);
	reap_slots(t);
	media_buffer_slot*s=&t->slots[index];
	int r=!cookie||s->cookie!=cookie||s->retiring?ESTALE:0;
	if(!r){
		*pending=dma_buf_attachment_busy(s->attach);
		if(*pending)s->retiring=true;
		else slot_release(s);
	}
	mutex_unlock(&t->lock);
	return r;
}

int media_buffers_get(media_buffers*t,unsigned index,uint64_t cookie,dma_buf_attachment**out){
	if(!t||index>=MEDIA_BUFFER_SLOTS||!out)return EINVAL;
	mutex_lock_uninterruptible(&t->lock);
	reap_slots(t);
	media_buffer_slot*s=&t->slots[index];
	int r=!cookie||s->cookie!=cookie||s->retiring?ESTALE:0;
	if(!r)*out=dma_buf_attachment_get(s->attach);
	mutex_unlock(&t->lock);
	return r;
}
