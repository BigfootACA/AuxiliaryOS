/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "writeback"
#include<defines.h>
#include<errno.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/writeback.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<string.h>

static mutex settings_lock=mutex_initiator("mm-writeback-settings");
static mutex queue_lock=mutex_initiator("mm-writeback-queue");
static mutex global_lock=mutex_initiator("mm-writeback-global");
static mutex domains_lock=mutex_initiator("mm-writeback-domains");
static workqueue*writeback_queue;
static list*domains;
static writeback_domain global_domain;
static bool global_ready;
static unsigned expire_msecs=WRITEBACK_DEFAULT_EXPIRE_MSECS;
static unsigned interval_msecs=WRITEBACK_DEFAULT_INTERVAL_MSECS;
static unsigned limit_pages=WRITEBACK_DEFAULT_LIMIT_PAGES;
static ipcbus_kproperty*expire_property,*interval_property,*limit_property;
static void writeback_rearm(writeback_domain*wb);

static void writeback_rearm_all(void){
	mutex_lock_uninterruptible(&domains_lock);
	for(list*node=list_first(domains);node;node=list_next(node)){
		writeback_domain*wb=container_of(node,writeback_domain,registry);
		writeback_rearm(wb);
	}
	mutex_unlock(&domains_lock);
}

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
	if(!ipcbus_view_int(value,&number)||number<0||number>600000)return -EINVAL;
	__atomic_store_n((unsigned*)private,(unsigned)number,__ATOMIC_RELEASE);
	writeback_rearm_all();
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

typedef bool(*writeback_match_fn)(writeback_entry*entry,void*private);

static bool writeback_match_all(writeback_entry*entry,void*private){
	(void)entry;(void)private;
	return true;
}

static bool writeback_match_scope(writeback_entry*entry,void*private){
	return entry->scope==private;
}

static int writeback_mark_dirty_scope(writeback_domain*wb,
	writeback_entry*entry,unsigned pages,writeback_fn write,void*private,
	void*scope);
static int writeback_sync_match(writeback_domain*wb,writeback_match_fn match,
	void*private);

static uint64_t next_delay_locked(writeback_domain*wb,uint64_t now);

static uint64_t scope_generation_locked(writeback_domain*wb,
	writeback_match_fn match,void*private){
	uint64_t generation=0;
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*entry=container_of(node,writeback_entry,node);
		if(entry->queued&&match(entry,private))
			generation=MAX(generation,entry->generation);
	}
	return generation;
}

static bool has_pending_locked(writeback_domain*wb,writeback_match_fn match,
	void*private){
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*entry=container_of(node,writeback_entry,node);
		if(entry->queued&&!entry->writing&&!entry->terminal&&match(entry,private))return true;
	}
	return false;
}

static void writeback_rearm_locked(writeback_domain*wb,uint64_t generation){
	uint64_t delay;
	bool pending;
	/*
	 * A work callback can finish while a new mark is being admitted.  Keep
	 * the generation check and the arm under the domain lock so its stale
	 * retry delay cannot overwrite the mark's earlier expiry.
	 */
	if(generation!=wb->generation&&wb->armed_generation==wb->generation)
		return;
	generation=wb->generation;
	if(!dirty_writeback_msecs()){
		cancel_delayed_work(&wb->work);
		wb->armed_generation=generation;
		return;
	}
	delay=next_delay_locked(wb,timer_read_milliseconds());
	pending=has_pending_locked(wb,writeback_match_all,NULL);
	if(pending&&delay!=UINT64_MAX)mod_delayed_work(wb->queue,&wb->work,delay);
	wb->armed_generation=generation;
}

static void writeback_rearm(writeback_domain*wb){
	mutex_lock_uninterruptible(&wb->lock);
	writeback_rearm_locked(wb,wb->generation);
	mutex_unlock(&wb->lock);
}

static bool entry_due(writeback_entry*entry,uint64_t now,bool force){
	return entry->queued&&!entry->writing&&!entry->terminal&&
		(force||!writeback_delay(now,entry));
}

static writeback_entry*pick_entry_locked(writeback_domain*wb,uint64_t now,bool force,
	writeback_match_fn match,void*private){
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*entry=container_of(node,writeback_entry,node);
		if(entry_due(entry,now,force)&&match(entry,private))return entry;
	}
	return NULL;
}

static uint64_t next_delay_locked(writeback_domain*wb,uint64_t now){
	if(!dirty_writeback_msecs())return UINT64_MAX;
	uint64_t delay=UINT64_MAX;
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*entry=container_of(node,writeback_entry,node);
		if(entry->queued&&!entry->writing&&!entry->terminal)
			delay=MIN(delay,writeback_delay(now,entry));
	}
	return delay==UINT64_MAX?0:delay;
}

static writeback_release_fn finish_entry_locked(writeback_domain*wb,
	writeback_entry*entry,int error,uint64_t now,void**release_private,
	bool*terminal){
	*release_private=NULL;
	*terminal=false;
	entry->writing=false;
	if(error){
		entry->writing_pages=0;
		entry->last_error=error;
		entry->attempts++;
		wb->last_error=error;
		wb->error_seq++;
		if(entry->attempts>=WRITEBACK_MAX_RETRIES){
			/* Drop terminal data so a failed entry cannot pin its owner forever. */
			list_queue_remove(&wb->dirty,&entry->node);
			entry->queued=false;
			wb->dirty_pages-=entry->pages;
			entry->retry_at=0;
			entry->attempts=0;
			entry->terminal=false;
			*terminal=true;
			writeback_release_fn release=entry->release;
			*release_private=entry->private;
			entry->pages=0;
			entry->writing_pages=0;
			return release;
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
		return NULL;
	}
	if(entry->redirtied){
		unsigned written=MIN(entry->writing_pages,entry->pages);
		wb->dirty_pages-=written;
		entry->pages-=written;
		entry->writing_pages=0;
		entry->redirtied=false;
		entry->attempts=0;
		entry->last_error=0;
		entry->terminal=false;
		entry->retry_at=0;
		return NULL;
	}
	entry->writing_pages=0;
	list_queue_remove(&wb->dirty,&entry->node);
	entry->queued=false;
	wb->dirty_pages-=entry->pages;
	entry->retry_at=0;
	entry->attempts=0;
	entry->last_error=0;
	entry->terminal=false;
	writeback_release_fn release=entry->release;
	*release_private=entry->private;
	entry->pages=0;
	entry->writing_pages=0;
	return release;
}

static int writeback_one(writeback_domain*wb,writeback_entry*entry,bool*terminal){
	int error=entry->write?entry->write(entry->private):EINVAL;
	uint64_t now=timer_read_milliseconds();
	void*release_private=NULL;
	writeback_release_fn release;
	*terminal=false;
	if(error)log_warn("writeback callback failed: %s",strerror(error));
	mutex_lock_uninterruptible(&wb->lock);
	release=entry->queued?finish_entry_locked(wb,entry,error,now,&release_private,
		terminal):NULL;
	mutex_unlock(&wb->lock);
	if(release)release(release_private);
	return error;
}

static void writeback_work(work_struct*work){
	writeback_domain*wb=container_of(to_delayed_work(work),writeback_domain,work);
	uint64_t generation;
	mutex_lock_uninterruptible(&wb->lock);
	generation=wb->generation;
	mutex_unlock(&wb->lock);
	for(;;){
		uint64_t now=timer_read_milliseconds();
		mutex_lock_uninterruptible(&wb->lock);
		writeback_entry*entry=pick_entry_locked(wb,now,false,
			writeback_match_all,NULL);
		if(entry){
			entry->writing=true;
			entry->writing_pages=entry->pages;
		}
		mutex_unlock(&wb->lock);
		if(!entry)break;
		/* A failed entry is backed off independently; do not strand peers. */
		bool terminal=false;
		(void)writeback_one(wb,entry,&terminal);
	}
	mutex_lock_uninterruptible(&wb->lock);
	writeback_rearm_locked(wb,generation);
	mutex_unlock(&wb->lock);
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
	if(!dirty_limit_pages())return EINVAL;
	if(ensure_queue())return ENOMEM;
	*wb=(writeback_domain){.lock=mutex_initiator("writeback-domain"),
		.dirty=list_queue_initiator,.queue=writeback_queue,
		.sync_lock=mutex_initiator("writeback-sync")};
	INIT_DELAYED_WORK(&wb->work,writeback_work);
	mutex_lock_uninterruptible(&domains_lock);
	list_obj_add(&domains,&wb->registry);
	wb->registered=true;
	mutex_unlock(&domains_lock);
	return 0;
}

static int writeback_global_ensure(void){
	int r=0;
	mutex_lock_uninterruptible(&global_lock);
	if(!global_ready){
		r=writeback_init(&global_domain);
		if(!r)global_ready=true;
	}
	mutex_unlock(&global_lock);
	return r;
}

int writeback_global_mark_dirty_scope(writeback_entry*entry,unsigned pages,
	writeback_fn write,void*private,void*scope){
	int r=writeback_global_ensure();
	if(r)return r;
	return writeback_mark_dirty_scope(&global_domain,entry,pages,write,private,scope);
}

int writeback_global_mark_dirty(writeback_entry*entry,unsigned pages,
	writeback_fn write,void*private){
	return writeback_global_mark_dirty_scope(entry,pages,write,private,NULL);
}

unsigned writeback_global_dirty_pages(void){
	if(writeback_global_ensure())return 0;
	return writeback_dirty_pages(&global_domain);
}

int writeback_global_sync(void){
	if(writeback_global_ensure())return ENOMEM;
	return writeback_sync_match(&global_domain,writeback_match_all,NULL);
}

int writeback_global_sync_scope(void*scope){
	if(writeback_global_ensure())return ENOMEM;
	return writeback_sync_match(&global_domain,writeback_match_scope,scope);
}

int writeback_global_clean(writeback_entry*entry){
	if(writeback_global_ensure())return ENOMEM;
	return writeback_clean(&global_domain,entry);
}

int writeback_global_retry(writeback_entry*entry){
	if(writeback_global_ensure())return ENOMEM;
	return writeback_retry(&global_domain,entry);
}

int writeback_destroy(writeback_domain*wb){
	if(!wb||!wb->queue)return EINVAL;
	mutex_lock_uninterruptible(&domains_lock);
	mutex_lock_uninterruptible(&wb->lock);
	bool busy=!list_queue_empty(&wb->dirty);
	mutex_unlock(&wb->lock);
	if(busy){
		mutex_unlock(&domains_lock);
		return EBUSY;
	}
	cancel_delayed_work_sync(&wb->work);
	if(wb->registered){
		list_obj_strip(&domains,&wb->registry);
		wb->registered=false;
	}
	mutex_unlock(&domains_lock);
	return 0;
}

static int writeback_mark_dirty_scope(writeback_domain*wb,writeback_entry*entry,unsigned pages,
	writeback_fn write,void*private,void*scope){
	bool rearm=false;
	if(!wb||!entry||!pages||!write)return EINVAL;
	mutex_lock_uninterruptible(&wb->lock);
	if(entry->queued){
		bool writing=entry->writing;
		if(writing){
			unsigned limit=dirty_limit_pages();
			if(pages>limit||wb->dirty_pages>limit-pages){
				mutex_unlock(&wb->lock);
				return EAGAIN;
			}
			wb->dirty_pages+=pages;
			entry->pages+=pages;
			entry->write=write;
			entry->private=private;
			entry->scope=scope;
			entry->redirtied=true;
		}else{
			unsigned limit=dirty_limit_pages();
			if(pages>limit||wb->dirty_pages>limit-pages){
				mutex_unlock(&wb->lock);
				return EAGAIN;
			}
			wb->dirty_pages+=pages;
			entry->pages+=pages;
			entry->write=write;
			entry->private=private;
			entry->scope=scope;
			/* A second dirtying must not postpone expiry or hide an I/O error. */
			entry->retry_at=0;
			entry->attempts=0;
			entry->terminal=false;
			rearm=true;
		}
		wb->generation++;
		entry->generation=wb->generation;
		mutex_unlock(&wb->lock);
		if(rearm)writeback_rearm(wb);
		return 0;
	}
	unsigned limit=dirty_limit_pages();
	if(pages>limit||wb->dirty_pages>limit-pages){
		mutex_unlock(&wb->lock);
		return EAGAIN;
	}
	writeback_release_fn release=entry->release;
	*entry=(writeback_entry){.write=write,.private=private,.scope=scope,
		.generation=wb->generation+1,.pages=pages,
		.dirtied_at=timer_read_milliseconds(),.queued=true,.release=release};
	list_queue_push(&wb->dirty,&entry->node);
	wb->dirty_pages+=pages;
	wb->generation++;
	mutex_unlock(&wb->lock);
	writeback_rearm(wb);
	return 0;
}

int writeback_mark_dirty(writeback_domain*wb,writeback_entry*entry,unsigned pages,
	writeback_fn write,void*private){
	return writeback_mark_dirty_scope(wb,entry,pages,write,private,NULL);
}

int writeback_clean(writeback_domain*wb,writeback_entry*entry){
	writeback_release_fn release;
	void*release_private;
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
	release=entry->release;
	release_private=entry->private;
	entry->pages=0;
	mutex_unlock(&wb->lock);
	if(release)release(release_private);
	return 0;
}

static int writeback_sync_match(writeback_domain*wb,writeback_match_fn match,void*private){
	int first=0;
	if(!wb||!wb->queue)return EINVAL;
	mutex_lock_uninterruptible(&wb->sync_lock);
	mutex_lock_uninterruptible(&wb->lock);
	wb->syncing=true;
	/* An explicit sync is also the production recovery point for terminal I/O. */
	uint64_t retry_now=timer_read_milliseconds();
	for(list*node=wb->dirty.head;node;node=node->next){
		writeback_entry*item=container_of(node,writeback_entry,node);
		if(!item->queued||!item->terminal||!match(item,private))continue;
		item->terminal=false;
		item->attempts=0;
		item->retry_at=0;
		item->dirtied_at=retry_now;
		wb->generation++;
		item->generation=wb->generation;
	}
	uint64_t scope_generation=scope_generation_locked(wb,match,private);
	mutex_unlock(&wb->lock);
	for(;;){
		bool pending;
		for(;;){
			bool writing=false;
			int terminal=0;
			mutex_lock_uninterruptible(&wb->lock);
			for(list*node=wb->dirty.head;node;node=node->next){
				writeback_entry*item=container_of(node,writeback_entry,node);
				if(!item->queued)continue;
				if(match(item,private)&&item->writing)writing=true;
				else if(match(item,private)&&item->terminal&&!terminal)
					terminal=item->last_error;
				else if(match(item,private)&&item->last_error&&!first)
					first=item->last_error;
			}
			writeback_entry*entry=!writing?pick_entry_locked(
				wb,timer_read_milliseconds(),true,match,private):NULL;
			if(entry){
				entry->writing=true;
				entry->writing_pages=entry->pages;
			}
			mutex_unlock(&wb->lock);
			if(terminal&&!first)first=terminal;
			if(entry){
				bool terminal_error=false;
				int error=writeback_one(wb,entry,&terminal_error);
				if(error&&!first)first=error;
				if(terminal_error&&!first)first=error;
				continue;
			}
			if(writing){
				task_msleep(1);
				continue;
			}
			break;
		}
		mutex_lock_uninterruptible(&wb->lock);
		pending=false;
		for(list*node=wb->dirty.head;node;node=node->next){
			writeback_entry*item=container_of(node,writeback_entry,node);
			if(item->queued&&!item->terminal&&match(item,private)){
				pending=true;
				break;
			}
		}
		if(pending){
			scope_generation=scope_generation_locked(wb,match,private);
			mutex_unlock(&wb->lock);
			continue;
		}
		bool changed=false;
		for(list*node=wb->dirty.head;node;node=node->next){
			writeback_entry*item=container_of(node,writeback_entry,node);
			if(item->queued&&match(item,private)&&
				item->generation>scope_generation){
				changed=true;
				break;
			}
		}
		if(changed){
			scope_generation=scope_generation_locked(wb,match,private);
			mutex_unlock(&wb->lock);
			continue;
		}
		/* No dirty or in-flight entry was added during this barrier. */
		wb->syncing=false;
		mutex_unlock(&wb->lock);
		break;
	}
	mutex_unlock(&wb->sync_lock);
	return first;
}

int writeback_sync(writeback_domain*wb){
	if(!wb||!wb->queue)return EINVAL;
	return writeback_sync_match(wb,writeback_match_all,NULL);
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
	wb->generation++;
	entry->generation=wb->generation;
	mutex_unlock(&wb->lock);
	writeback_rearm(wb);
	return 0;
}
