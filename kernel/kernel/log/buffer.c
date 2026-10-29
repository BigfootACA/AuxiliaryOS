/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel logger/printk buffer support
 *
 */

#define TAG "logger"
#include<defines.h>
#include<assert.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<stdlib.h>
#include<stdio.h>
#include<limits.h>
#include<time.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/log.h>
#include<value.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/debugging.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/task/poll.h>
#include<platform.h>
#include "log-private.h"

#define LOG_ITEM_MAGIC 0xea0a334e

/*
 * One line in the ring.
 *
 * The buffer used to be a linked list of heap allocated items, which meant
 * four allocations and a walk of every buffered line for each line printed:
 * an O(N) tail append to add it, then an O(N) scan taking the lock twice per
 * element to decide that everything except the new one had already been
 * flushed. The cost of a line grew with how many were already buffered.
 *
 * A bounded FIFO with eviction from the front is a ring buffer, so this is
 * one: records are laid end to end in a fixed byte array, and the head, tail
 * and flush positions are monotonically increasing byte offsets masked when
 * they are used to index. Monotonic offsets keep the comparisons trivial --
 * tail <= flushed <= head always -- where wrapped indices would not.
 *
 * A record never straddles the end of the buffer. When one will not fit in
 * the tail of the array a padding record fills the gap and the real one
 * starts from the front, so every record is contiguous and can be used in
 * place.
 */
typedef struct log_rec{
	uint32_t magic;
	// whole record including this header, padded to keep the next aligned
	uint32_t size;
	uint32_t level;
	uint32_t pad;
	timespec time;
	char string[];
}log_rec;

// records are 8 byte aligned so the header of the next one is too
#define LOG_REC_ALIGN 8

typedef struct log_backend{
	char name[111];
	uint8_t level;
	log_flush_cb cb;
	void*data;
}log_backend;

static char log_ring[LOG_MAX_USAGE] cdecl_attr(aligned(LOG_REC_ALIGN));
static wait_queue log_wait=wait_queue_initiator("kernel-log");
/*
 * Byte offsets into an imaginary infinite log. tail is the oldest record
 * still held, head is where the next one goes, and everything below flushed
 * has already been handed to the backends.
 */
static uint64_t log_head=0,log_tail=0,log_flushed=0;
// lines thrown away to make room before anything could flush them
static uint64_t log_dropped=0;
static spinlock log_lock=spinlock_initiator;
static spinlock flush_lock=spinlock_initiator;
static spinlock emit_lock=spinlock_initiator;
static uintn_t emit_owner=UINTN_MAX;
static list_ext*flush_cb=NULL;
static log_level min_level=LOG_INFO;
#if CONFIG_FULL_SELFTEST
static void(*test_irq_hook)(void*);
static void*test_irq_data;
static uintn_t test_irq_cpu;
static unsigned test_irq_stage;

void log_test_set_irq_hook(unsigned stage,void(*hook)(void*),void*data){
	test_irq_stage=stage,test_irq_data=data,test_irq_cpu=cpu_get_number();
	test_irq_hook=hook;
}

static void log_test_irq_window(unsigned stage){
	void(*hook)(void*)=test_irq_hook;
	if(!hook||stage!=test_irq_stage||test_irq_cpu!=cpu_get_number())return;
	test_irq_hook=NULL;
	hook(test_irq_data);
}
#else
static void log_test_irq_window(unsigned stage){(void)stage;}
#endif

static void log_flush_acquire(void){
	uintn_t flags;
	for(;;){
		flags=irq_save();
		if(!spinlock_trylock(&flush_lock))break;
		irq_restore(flags);
		cpu_relax();
	}
	log_test_irq_window(LOG_TEST_FLUSH);
	/* Publish before allowing a local IRQ to append another record. */
	__atomic_store_n(&emit_owner,cpu_get_number(),__ATOMIC_RELEASE);
	irq_restore(flags);
	log_test_irq_window(LOG_TEST_OWNER);
}

static void log_flush_release(void){
	uintn_t flags=irq_save();
	__atomic_store_n(&emit_owner,UINTN_MAX,__ATOMIC_RELEASE);
	spinlock_unlock(&flush_lock);
	irq_restore(flags);
}
static uint64_t features=\
	LOG_FEATURE_SHOW_TIME|\
	LOG_FEATURE_SHOW_LEVEL|\
	LOG_FEATURE_REFLUSH;
#define LOG_RING_OFF(_p) ((size_t)((_p)%(LOG_MAX_USAGE)))
#define LOG_RING_AT(_p)  ((log_rec*)(log_ring+LOG_RING_OFF(_p)))
static_assert(
	LOG_RING_OFF(LOG_MAX_USAGE-1)==LOG_MAX_USAGE-1,
	"log ring offsets must span the whole buffer"
);
static_assert(
	LOG_RING_OFF(LOG_MAX_USAGE)==0,
	"log ring offsets must wrap at the buffer boundary"
);

REGISTER_EARLY_CMDLINE(loglevel){
	.key="loglevel=",
	.type=cmd_cb_unsigned,
	.target.ptr=&min_level,
	.val_len=sizeof(min_level),
	.min.uint32=LOG_EMERG,
	.max.uint32=LOG_VERBOSE,
};
REGISTER_EARLY_CMDLINE(debug){
	.key="debug",
	.type=cmd_cb_bool,
	.target.ptr=&min_level,
	.val_len=sizeof(min_level),
	.real_true_value.c=LOG_DEBUG,
	.have_real_true_value=true,
};
REGISTER_EARLY_CMDLINE(verbose){
	.key="verbose",
	.type=cmd_cb_bool,
	.target.ptr=&min_level,
	.val_len=sizeof(min_level),
	.real_true_value.c=LOG_VERBOSE,
	.have_real_true_value=true,
};

const char*log_level_to_string(log_level level,const char*def){
	switch(level){
		case LOG_VERBOSE:  return "  VERB";
		case LOG_DEBUG:    return " DEBUG";
		case LOG_INFO:     return "  INFO";
		case LOG_NOTICE:   return "NOTICE";
		case LOG_WARNING:  return "  WARN";
		case LOG_ERROR:    return " ERROR";
		case LOG_CRITICAL: return "  CRIT";
		case LOG_ALERT:    return " ALERT";
		case LOG_EMERG:    return " EMERG";
		default:return def;
	}
}

static bool log_check_item(log_rec*item){
	if(unlikely(!item))return false;
	if(unlikely(item->magic!=LOG_ITEM_MAGIC))return false;
	if(unlikely(!log_level_to_string(item->level,NULL)))return false;
	if(unlikely(item->size<sizeof(log_rec)))return false;
	return true;
}

static bool log_record_size_valid(uint64_t pos,const log_rec*record){
	size_t offset=LOG_RING_OFF(pos);
	uint32_t size;
	if(unlikely(!record||!(size=record->size)||size>LOG_MAX_USAGE||(size&(LOG_REC_ALIGN-1))))return false;
	if(record->magic==LOG_ITEM_MAGIC)return size>=sizeof(log_rec);
	/* A padding record is only the aligned fragment up to the ring end. */
	return offset+size==LOG_MAX_USAGE;
}

/*
 * Format one record into a caller supplied buffer. This used to allocate,
 * which meant the logger called the slab allocator once per line on top of
 * everything else it was already doing.
 */
static size_t log_gen_string(log_rec*item,char*buff,size_t len,bool*whole){
	size_t size;
	if(whole)*whole=false;
	if(unlikely(!buff||len<2))return 0;
	buff[0]=0;
	if(unlikely(!log_check_item(item)))return 0;
	if(has_flag(features,LOG_FEATURE_SHOW_TIME))snlprintf(
		buff,len-1,"[%5"FMT_64".%06"FMT_64"] ",
		item->time.tv_sec,item->time.tv_nsec/1000
	);
	if(has_flag(features,LOG_FEATURE_SHOW_LEVEL))snlprintf(
		buff,len-1,"%s: ",
		log_level_to_string(item->level,"UNKNOWN")
	);
	strlcat(buff,item->string,len-1);
	strlcat(buff,"\r\n",len-1);
	size=strnlen(buff,len);
	if(size>=2&&buff[size-2]=='\r'&&buff[size-1]=='\n'){
		if(whole)*whole=true;
	}else if(size>=2)buff[size-2]='\r',buff[size-1]='\n';
	return size;
}

static bool log_flush_cb_name_cmp(list*l,void*d){
	LIST_DATA_DECLARE(c,l,log_backend*);
	return c&&d&&strcasecmp(c->name,d)==0;
}

/*
 * Hand one record to the backends. log_lock must NOT be held: a backend is
 * free to take locks of its own, and a console backend may well end up
 * logging. The formatting buffer is static and guarded by a lock of its own
 * rather than living on the stack, because a line can be a kilobyte and the
 * log path is reached from everywhere.
 */
static void log_emit(log_rec*item,log_backend*only){
	list_ext*l;
	size_t len;
	uintn_t irq_flags;
	static char line[LOG_RECORD_MAX];
	if(unlikely(!log_check_item(item)))return;
	irq_flags=spinlock_lock_irqsave(&emit_lock);
	log_test_irq_window(LOG_TEST_RECORD_BEGIN);
	if(unlikely(!(len=log_gen_string(item,line,sizeof(line),NULL))))goto out;
	if(only){
		if(only->level==LOG_ALL||item->level<=only->level)
			only->cb(item->level,line,len,only->data);
		goto out;
	}
	if(likely((l=list_first_ext(flush_cb))))do{
		LIST_DATA_DECLARE(info,l,log_backend*);
		if(unlikely(!info||!info->name[0]||!info->cb))continue;
		if(info->level!=LOG_ALL&&item->level>info->level)continue;
		info->cb(item->level,line,len,info->data);
	}while((l=list_next_ext(l)));
out:
	log_test_irq_window(LOG_TEST_RECORD_END);
	spinlock_unlock_irqrestore(&emit_lock,irq_flags);
	log_test_irq_window(LOG_TEST_RECORD_GAP);
}

/*
 * Walk the records between two positions and emit each one. The positions
 * are snapshots taken under the lock; records below log_tail may have been
 * evicted since, which the bounds checks catch. Copy text records before
 * dropping log_lock because a slow backend can otherwise let producers wrap
 * the ring and overwrite the record while it is being formatted.
 */
static void log_emit_range(uint64_t from,uint64_t to,log_backend*only){
	static uint64_t snapshot_words[LOG_RECORD_MAX/sizeof(uint64_t)];
	log_rec*snapshot=(log_rec*)snapshot_words;
	log_rec*r;
	uint64_t pos=from;
	uint32_t size;
	bool text;
	uintn_t flags;
	while(pos<to){
		flags=spinlock_lock_irqsave(&log_lock);
		// anything the ring has already dropped is simply gone
		if(pos<log_tail)pos=log_tail;
		if(pos>=to||pos>=log_head){
			spinlock_unlock_irqrestore(&log_lock,flags);
			return;
		}
		r=LOG_RING_AT(pos);
		size=r->size;
		if(unlikely(!log_record_size_valid(pos,r))){
			spinlock_unlock_irqrestore(&log_lock,flags);
			return;
		}
		text=r->magic==LOG_ITEM_MAGIC;
		if(text){
			if(unlikely(size>sizeof(snapshot_words))){
				spinlock_unlock_irqrestore(&log_lock,flags);
				return;
			}
			memcpy(snapshot,r,size);
		}
		spinlock_unlock_irqrestore(&log_lock,flags);
		// a padding record has no text, it only fills a gap
		if(text)log_emit(snapshot,only);
		pos+=size;
	}
}

static void log_backend_reflush_locked(log_backend*backend){
	uint64_t from,to;
	uintn_t flags=spinlock_lock_irqsave(&log_lock);
	from=log_tail,to=log_flushed;
	spinlock_unlock_irqrestore(&log_lock,flags);
	// replay only records already sent globally; pending records use normal flush
	log_emit_range(from,to,backend);
}

void log_backend_reflush(log_backend*backend){
	if(unlikely(!backend))return;
	log_flush_acquire();
	log_backend_reflush_locked(backend);
	log_flush_release();
	log_flush_all();
}

static log_backend*log_register_flush_cb_flags(
	const char*name,log_level level,log_flush_cb cb,void*data,bool replay
){
	log_backend info,*backend;
	int r;
	if(unlikely(!name||!*name||!cb))EPRET(EINVAL);
	if(unlikely(strlen(name)>=sizeof(info.name)))EPRET(EINVAL);
	strncpy(info.name,name,sizeof(info.name)-1);
	info.level=level,info.cb=cb,info.data=data;
	if(!(backend=memdup(&info,sizeof(info))))EPRET(ENOMEM);
	log_flush_acquire();
	spinlock_lock(&emit_lock);
	if(unlikely((list_ext*)list_search_one(
		(list*)flush_cb,
		log_flush_cb_name_cmp,
		(void*)name
	))){
		r=EEXIST;
		goto fail;
	}
	if(list_obj_add_new(&flush_cb,backend)!=0){
		r=errno?:ENOMEM;
		goto fail;
	}
	spinlock_unlock(&emit_lock);
	if(replay&&has_flag(features,LOG_FEATURE_REFLUSH))
		log_backend_reflush_locked(backend);
	log_flush_release();
	log_flush_all();
	log_printf(LOG_DEBUG,"logger: register backend %s",name);
	return backend;
	fail:
	spinlock_unlock(&emit_lock);
	log_flush_release();
	free(backend);
	log_flush_all();
	errno=r;
	return NULL;
}

log_backend*log_register_flush_cb(const char*name,log_level level,log_flush_cb cb,void*data){
	return log_register_flush_cb_flags(name,level,cb,data,true);
}

log_backend*log_register_flush_cb_no_replay(const char*name,log_level level,log_flush_cb cb,void*data){
	return log_register_flush_cb_flags(name,level,cb,data,false);
}

int log_unregister_flush_cb(log_backend*info){
	char name[128];
	int r=0;
	if(unlikely(!info))RET(EINVAL);
	log_flush_sync();
	log_flush_acquire();
	spinlock_lock(&emit_lock);
	if(!list_search_one((list*)flush_cb,list_pointer_comparator,info))r=ENOENT;
	else{
		strncpy(name,info->name,MIN(sizeof(name),sizeof(info->name))-1);
		name[sizeof(name)-1]=0;
		if(list_obj_del_data(&flush_cb,info,list_default_free)!=0)r=EBUSY;
	}
	spinlock_unlock(&emit_lock);
	log_flush_release();
	log_flush_all();
	if(r)return r;
	log_printf(LOG_DEBUG,"logger: unregister backend %s",name);
	RET(0);
}

int log_unregister_flush_cb_by_name(const char*name){
	list_ext*l;
	log_backend*backend;
	if(unlikely(!name))RET(EINVAL);
	log_flush_sync();
	log_flush_acquire();
	spinlock_lock(&emit_lock);
	l=(list_ext*)list_search_one(
		(list*)flush_cb,
		log_flush_cb_name_cmp,
		(void*)name
	);
	if(unlikely(!l)){
		spinlock_unlock(&emit_lock);
		log_flush_release();
		log_flush_all();
		RET(ENOENT);
	}
	backend=LIST_DATA(l,log_backend*);
	if(list_obj_del_data(&flush_cb,backend,list_default_free)!=0){
		spinlock_unlock(&emit_lock);
		log_flush_release();
		log_flush_all();
		RET(EBUSY);
	}
	spinlock_unlock(&emit_lock);
	log_flush_release();
	log_flush_all();
	log_printf(LOG_DEBUG,"logger: unregister backend %s",name);
	RET(0);
}

/*
 * Flush everything that has not been flushed yet.
 *
 * This is the call that used to dominate the cost of a log line: it walked
 * every buffered record, taking and releasing log_lock once per element, to
 * re-check an already set flushed bit on all but one of them. Records are
 * appended in order, so a single watermark says where the unflushed ones
 * begin, and the usual case walks exactly one.
 */
static void log_flush(void){
	uint64_t from,to;
	uintn_t flags;
	if(__atomic_load_n(&emit_owner,__ATOMIC_ACQUIRE)==cpu_get_number())return;
	log_flush_acquire();
	for(;;){
		flags=spinlock_lock_irqsave(&log_lock);
		from=log_flushed,to=log_head;
		if(from>=to){
			/*
			 * Keep log_lock while handing off flush_lock.  A producer that
			 * races this final snapshot can then claim flush_lock and wait
			 * for log_lock, rather than observing both locks free and losing
			 * the wake-up opportunity.
			 */
			__atomic_store_n(&emit_owner,UINTN_MAX,__ATOMIC_RELEASE);
			spinlock_unlock(&flush_lock);
			spinlock_unlock_irqrestore(&log_lock,flags);
			return;
		}
		/* Reserve this range before calling an arbitrary backend. */
		log_flushed=to;
		spinlock_unlock_irqrestore(&log_lock,flags);
		log_emit_range(from,to,NULL);
		/* Backends may have allowed more records to arrive while emitting. */
	}
}

void log_flush_all(void){
	log_flush();
}

void log_flush_sync(void){
	log_flush();
}

// kernel/kernel/log.c: throw the buffer away, for the uefi loader
void log_reset(void){
	list_ext*backends;
	uintn_t flags;
	log_flush_acquire();
	spinlock_lock(&emit_lock);
	backends=flush_cb;
	flush_cb=NULL;
	flags=spinlock_lock_irqsave(&log_lock);
	log_head=log_tail=log_flushed=0;
	log_dropped=0;
	spinlock_unlock_irqrestore(&log_lock,flags);
	spinlock_unlock(&emit_lock);
	log_flush_release();
	if(backends)list_free_all((list*)backends,list_default_free);
}

void log_clear(void){
	uintn_t flags=spinlock_lock_irqsave(&log_lock);
	log_tail=log_flushed=log_head;
	log_dropped=0;
	spinlock_unlock_irqrestore(&log_lock,flags);
}

uint64_t log_dropped_count(void){
	return log_dropped;
}

uint64_t log_stored_bytes(void){
	return log_head;
}

static int log_read_at(uint64_t*cursor,char*buff,size_t len,size_t*reads,bool record){
	log_rec*r;
	size_t got;
	uint32_t size;
	uint64_t pos;
	bool whole;
	uintn_t flags;
	if(unlikely(!cursor||!buff||len==0||!reads))RET(EINVAL);
 *reads=0;
	flags=spinlock_lock_irqsave(&log_lock);
	pos=*cursor;
	if(pos<log_tail)pos=log_tail;
	while(pos<log_head){
		r=LOG_RING_AT(pos);
		size=r->size;
		if(unlikely(!log_record_size_valid(pos,r))){
			spinlock_unlock_irqrestore(&log_lock,flags);
			RET(EIO);
		}
		pos+=size;
		// padding only carries the distance to the start of the ring
		if(r->magic!=LOG_ITEM_MAGIC)continue;
		got=log_gen_string(r,buff,len,&whole);
		if(record&&!whole){
			*cursor=pos-size;
			spinlock_unlock_irqrestore(&log_lock,flags);
			RET(EINVAL);
		}
	 *cursor=pos;
	 *reads=got;
		spinlock_unlock_irqrestore(&log_lock,flags);
		return 0;
	}
 *cursor=pos;
	spinlock_unlock_irqrestore(&log_lock,flags);
	RET(EAGAIN);
}

int log_read(uint64_t*cursor,char*buff,size_t len,size_t*reads){
	return log_read_at(cursor,buff,len,reads,false);
}

int log_read_record(uint64_t*cursor,char*buff,size_t len,size_t*reads){
	return log_read_at(cursor,buff,len,reads,true);
}

uint32_t log_poll(struct file*fo,uint64_t cursor,poll_table*table){
	uint32_t ready;
	uintn_t flags;
	poll_wait(fo,&log_wait,table);
	flags=spinlock_lock_irqsave(&log_lock);
	ready=cursor<log_head?POLLIN:0;
	spinlock_unlock_irqrestore(&log_lock,flags);
	return ready;
}

void log_feature_enable(uint64_t feature){
	features|=feature;
}

void log_feature_disable(uint64_t feature){
	features&=~feature;
}

/*
 * Reserve room for one record, evicting the oldest until it fits. log_lock
 * must be held. Returns the record, already stamped, or NULL if the line is
 * simply too long for the buffer to ever hold.
 */
static log_rec*log_reserve_locked(size_t text){
	log_rec*r;
	size_t need=round_up(sizeof(log_rec)+text+1,LOG_REC_ALIGN);
	size_t gap;
	if(unlikely(need>LOG_MAX_USAGE/2))return NULL;
	/*
	 * A record is never split across the end of the array, so if it will
	 * not fit in what is left there, a padding record covers the gap and
	 * the real one starts from the front. Padding carries no magic, which
	 * is how the walk knows to skip it.
	 */
	gap=LOG_MAX_USAGE-LOG_RING_OFF(log_head);
	if(gap<need){
		while(log_head+gap-log_tail>LOG_MAX_USAGE){
			log_rec*old=LOG_RING_AT(log_tail);
			if(log_tail>=log_flushed)log_dropped++;
			log_tail+=old->size;
		}
		r=LOG_RING_AT(log_head);
		r->magic=0;
		r->size=(uint32_t)gap;
		log_head+=gap;
	}
	// evict from the front until the new record fits
	while(log_head+need-log_tail>LOG_MAX_USAGE){
		log_rec*old=LOG_RING_AT(log_tail);
		if(log_tail>=log_flushed)log_dropped++;
		log_tail+=old->size;
	}
	if(log_flushed<log_tail)log_flushed=log_tail;
	r=LOG_RING_AT(log_head);
	memzero(r,sizeof(log_rec));
	r->magic=LOG_ITEM_MAGIC;
	r->size=(uint32_t)need;
	log_head+=need;
	return r;
}

bool log_buffer_write(log_level level,const char*str,size_t len){
	log_rec*r;
	uintn_t flags=spinlock_lock_irqsave(&log_lock);
	log_test_irq_window(LOG_TEST_BUFFER);
	if(unlikely(!(r=log_reserve_locked(len)))){
		spinlock_unlock_irqrestore(&log_lock,flags);
		return false;
	}
	r->level=level;
	timer_read_timespec(&r->time);
	memcpy(r->string,str,len);
	r->string[len]=0;
	spinlock_unlock_irqrestore(&log_lock,flags);
	if(sched_is_enabled())wait_queue_wake_all_context(&log_wait);
	return true;
}

bool log_level_enabled(log_level level){
	return level<=min_level;
}

bool log_feature_enabled(uint64_t feature){
	return has_flag(features,feature);
}
