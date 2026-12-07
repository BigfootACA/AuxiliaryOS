/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "writeback"
#include<defines.h>
#include<errno.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/writeback.h>
#include<kernel/time/timer.h>
#include<string.h>

static mutex settings_lock=mutex_initiator("mm-writeback-settings");
static mutex queue_lock=mutex_initiator("mm-writeback-queue");
static workqueue*writeback_queue;
static unsigned expire_msecs=WRITEBACK_DEFAULT_EXPIRE_MSECS;
static unsigned interval_msecs=WRITEBACK_DEFAULT_INTERVAL_MSECS;
static unsigned limit_pages=WRITEBACK_DEFAULT_LIMIT_PAGES;
static ipcbus_kproperty*expire_property,*interval_property,*limit_property;

unsigned dirty_expire_msecs(void){
	return __atomic_load_n(&expire_msecs,__ATOMIC_RELAXED);
}

unsigned dirty_writeback_msecs(void){
	return __atomic_load_n(&interval_msecs,__ATOMIC_RELAXED);
}

unsigned dirty_limit_pages(void){
	return __atomic_load_n(&limit_pages,__ATOMIC_RELAXED);
}

static int setting_read(ipcbus_writer*writer,const ipcbus_kread*read,void*private){
	(void)read;
	ipcbus_write_int(writer,__atomic_load_n((unsigned*)private,__ATOMIC_ACQUIRE));
	return writer->error;
}

static int setting_write(ipcbus_kproperty*property,ipcbus_view value,const ipcbus_sender*sender,void*private){
	int64_t number;
	(void)property;(void)sender;
	if(!ipcbus_view_int(value,&number)||number<1||number>600000)return -EINVAL;
	__atomic_store_n((unsigned*)private,(unsigned)number,__ATOMIC_RELEASE);
	return 0;
}

static int limit_write(ipcbus_kproperty*property,ipcbus_view value,const ipcbus_sender*sender,void*private){
	int64_t number;
	(void)property;(void)sender;(void)private;
	if(!ipcbus_view_int(value,&number)||number<1||number>UINT32_MAX)return -EINVAL;
	__atomic_store_n(&limit_pages,(unsigned)number,__ATOMIC_RELEASE);
	return 0;
}

static int writeback_settings_init(void){
	int r=0;
	mutex_lock_uninterruptible(&settings_lock);
	if(!expire_property)r=ipcbus_kproperty_create_lazy("/kernel/mm","DirtyExpireMillis",
		IPCBUS_PROP_REVIEW,0644,setting_write,setting_read,&expire_msecs,&expire_property);
	if(!r&&!interval_property)r=ipcbus_kproperty_create_lazy("/kernel/mm","DirtyWritebackMillis",
		IPCBUS_PROP_REVIEW,0644,setting_write,setting_read,&interval_msecs,&interval_property);
	if(!r&&!limit_property)r=ipcbus_kproperty_create_lazy("/kernel/mm","DirtyLimitPages",
		IPCBUS_PROP_REVIEW,0644,limit_write,setting_read,&limit_pages,&limit_property);
	mutex_unlock(&settings_lock);
	return r;
}
REGISTER_IPCBUS_NAMESPACE(mm_writeback,"/kernel/mm",writeback_settings_init);

static uint64_t writeback_delay(uint64_t now,writeback_entry*entry){
	uint64_t expire=dirty_expire_msecs(),interval=dirty_writeback_msecs();
	uint64_t due=entry->retry_at?:entry->dirtied_at+expire;
	if(now>=due)return 0;
	return MIN(due-now,interval);
}

static bool entry_due(writeback_entry*entry,uint64_t now,bool force){
	return entry->queued&&!entry->writing&&!entry->terminal&&
		(force||!writeback_delay(now,entry));
}

static writeback_entry*pick_entry_locked(writeback_domain*wb,uint64_t now,bool force){
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*entry=container_of(node,writeback_entry,node);
		if(entry_due(entry,now,force))return entry;
	}
	return NULL;
}

static uint64_t next_delay_locked(writeback_domain*wb,uint64_t now){
	uint64_t delay=UINT64_MAX;
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*entry=container_of(node,writeback_entry,node);
		if(entry->queued&&!entry->writing&&!entry->terminal)
			delay=MIN(delay,writeback_delay(now,entry));
	}
	return delay==UINT64_MAX?0:delay;
}

static void finish_entry_locked(writeback_domain*wb,writeback_entry*entry,int error,uint64_t now){
	entry->writing=false;
	if(error){
		entry->last_error=error;
		entry->attempts++;
		wb->last_error=error;
		wb->error_seq++;
		if(entry->attempts>=WRITEBACK_MAX_RETRIES){
			/* Keep the dirty entry for explicit recovery, but stop retrying. */
			entry->terminal=true;
			entry->retry_at=UINT64_MAX;
			return;
		}
		uint64_t delay=dirty_expire_msecs();
		for(unsigned attempt=1;attempt<entry->attempts;attempt++){
			if(delay>=WRITEBACK_MAX_BACKOFF_MSECS/2){
				delay=WRITEBACK_MAX_BACKOFF_MSECS;
				break;
			}
			delay=MIN(delay*2,(uint64_t)WRITEBACK_MAX_BACKOFF_MSECS);
		}
		entry->retry_at=now+delay;
		return;
	}
	if(entry->redirtied){
		entry->redirtied=false;
		entry->attempts=0;
		entry->last_error=0;
		entry->terminal=false;
		entry->retry_at=0;
		entry->dirtied_at=now;
		return;
	}
	list_queue_remove(&wb->dirty,&entry->node);
	entry->queued=false;
	wb->dirty_pages-=entry->pages;
	entry->retry_at=0;
	entry->attempts=0;
	entry->last_error=0;
	entry->terminal=false;
	entry->pages=0;
}

static int writeback_one(writeback_domain*wb,writeback_entry*entry){
	int error=entry->write?entry->write(entry->private):EINVAL;
	uint64_t now=timer_read_milliseconds();
	if(error)log_warn("writeback callback failed: %s",strerror(error));
	mutex_lock_uninterruptible(&wb->lock);
	if(entry->queued)finish_entry_locked(wb,entry,error,now);
	mutex_unlock(&wb->lock);
	return error;
}

static void writeback_work(work_struct*work){
	writeback_domain*wb=container_of(to_delayed_work(work),writeback_domain,work);
	for(;;){
		uint64_t now=timer_read_milliseconds();
		mutex_lock_uninterruptible(&wb->lock);
		writeback_entry*entry=pick_entry_locked(wb,now,false);
		if(entry)entry->writing=true;
		mutex_unlock(&wb->lock);
		if(!entry)break;
		/* A failed entry is backed off independently; do not strand peers. */
		(void)writeback_one(wb,entry);
	}
	mutex_lock_uninterruptible(&wb->lock);
	uint64_t delay=next_delay_locked(wb,timer_read_milliseconds());
	bool again=delay||!list_queue_empty(&wb->dirty);
	mutex_unlock(&wb->lock);
	if(again&&delay)mod_delayed_work(wb->queue,&wb->work,delay);
}

static int ensure_queue(void){
	int r=0;
	mutex_lock_uninterruptible(&queue_lock);
	if(!writeback_queue)writeback_queue=alloc_ordered_workqueue("writeback",0);
	if(!writeback_queue)r=ENOMEM;
	mutex_unlock(&queue_lock);
	return r;
}

int writeback_init(writeback_domain*wb){
	if(!wb)return EINVAL;
	if(!dirty_expire_msecs()||!dirty_writeback_msecs()||!dirty_limit_pages())return EINVAL;
	if(ensure_queue())return ENOMEM;
	*wb=(writeback_domain){.lock=mutex_initiator("writeback-domain"),
		.dirty=list_queue_initiator,.queue=writeback_queue};
	INIT_DELAYED_WORK(&wb->work,writeback_work);
	return 0;
}

int writeback_destroy(writeback_domain*wb){
	if(!wb||!wb->queue)return EINVAL;
	cancel_delayed_work_sync(&wb->work);
	mutex_lock_uninterruptible(&wb->lock);
	bool busy=!list_queue_empty(&wb->dirty);
	mutex_unlock(&wb->lock);
	return busy?EBUSY:0;
}

int writeback_mark_dirty(writeback_domain*wb,writeback_entry*entry,unsigned pages,
	writeback_fn write,void*private){
	if(!wb||!entry||!pages||!write)return EINVAL;
	mutex_lock_uninterruptible(&wb->lock);
	if(entry->queued){
		bool writing=entry->writing;
		if(pages!=entry->pages){
			mutex_unlock(&wb->lock);
			return EINVAL;
		}
		if(writing){
			entry->redirtied=true;
		}else{
			entry->write=write;
			entry->private=private;
			entry->dirtied_at=timer_read_milliseconds();
			entry->retry_at=0;
			entry->attempts=0;
			entry->last_error=0;
			entry->terminal=false;
		}
		mutex_unlock(&wb->lock);
		if(!writing)
			mod_delayed_work(wb->queue,&wb->work,
				MIN(dirty_expire_msecs(),dirty_writeback_msecs()));
		return 0;
	}
	unsigned limit=dirty_limit_pages();
	if(pages>limit||wb->dirty_pages>limit-pages){
		mutex_unlock(&wb->lock);
		return EAGAIN;
	}
	*entry=(writeback_entry){.write=write,.private=private,.pages=pages,
		.dirtied_at=timer_read_milliseconds(),.queued=true};
	list_queue_push(&wb->dirty,&entry->node);
	wb->dirty_pages+=pages;
	mutex_unlock(&wb->lock);
	queue_delayed_work(wb->queue,&wb->work,MIN(dirty_expire_msecs(),dirty_writeback_msecs()));
	return 0;
}

int writeback_clean(writeback_domain*wb,writeback_entry*entry){
	if(!wb||!entry)return EINVAL;
	mutex_lock_uninterruptible(&wb->lock);
	if(!entry->queued){
		mutex_unlock(&wb->lock);
		return 0;
	}
	if(entry->writing){
		mutex_unlock(&wb->lock);
		return EBUSY;
	}
	list_queue_remove(&wb->dirty,&entry->node);
	entry->queued=false;
	wb->dirty_pages-=entry->pages;
	entry->retry_at=0;
	entry->attempts=0;
	entry->last_error=0;
	entry->terminal=false;
	entry->pages=0;
	mutex_unlock(&wb->lock);
	return 0;
}

int writeback_sync(writeback_domain*wb){
	if(!wb||!wb->queue)return EINVAL;
	(void)flush_delayed_work(&wb->work);
	int first=0;
	for(;;){
		mutex_lock_uninterruptible(&wb->lock);
		writeback_entry*entry=pick_entry_locked(wb,timer_read_milliseconds(),true);
		if(entry)entry->writing=true;
		mutex_unlock(&wb->lock);
		if(!entry)break;
		int error=writeback_one(wb,entry);
		if(error&&!first)first=error;
	}
	return first;
}

unsigned writeback_dirty_pages(writeback_domain*wb){
	if(!wb)return 0;
	mutex_lock_uninterruptible(&wb->lock);
	unsigned pages=wb->dirty_pages;
	mutex_unlock(&wb->lock);
	return pages;
}

bool writeback_has_dirty(writeback_domain*wb){
	return writeback_dirty_pages(wb)!=0;
}

uint64_t writeback_error_sequence(writeback_domain*wb){
	if(!wb)return 0;
	mutex_lock_uninterruptible(&wb->lock);
	uint64_t sequence=wb->error_seq;
	mutex_unlock(&wb->lock);
	return sequence;
}

int writeback_last_error(writeback_domain*wb){
	if(!wb)return EINVAL;
	mutex_lock_uninterruptible(&wb->lock);
	int error=wb->last_error;
	mutex_unlock(&wb->lock);
	return error;
}

int writeback_retry(writeback_domain*wb,writeback_entry*entry){
	if(!wb||!entry)return EINVAL;
	mutex_lock_uninterruptible(&wb->lock);
	if(!entry->queued){
		mutex_unlock(&wb->lock);
		return ENOENT;
	}
	if(entry->writing){
		mutex_unlock(&wb->lock);
		return EBUSY;
	}
	entry->terminal=false;
	entry->redirtied=false;
	entry->attempts=0;
	entry->last_error=0;
	entry->retry_at=0;
	entry->dirtied_at=timer_read_milliseconds();
	mutex_unlock(&wb->lock);
	mod_delayed_work(wb->queue,&wb->work,0);
	return 0;
}
