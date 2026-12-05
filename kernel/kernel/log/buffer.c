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
#include<kernel/task/task.h>
#include<kernel/core/system-state.h>
#include<kernel/tty/serial.h>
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
	uint32_t facility;
	uint64_t sequence;
	uint32_t uid;
	uint32_t pid;
	uint32_t flags;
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

static log_rec*log_reserve_locked(size_t text);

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
static uint64_t log_next_sequence=1;
static spinlock log_lock=spinlock_initiator;
static spinlock flush_lock=spinlock_initiator;
static spinlock emit_lock=spinlock_initiator;
static uintn_t emit_owner=UINTN_MAX;
static void*flush_site;
static log_flush_cb active_callback;
static void*active_data;
static bool flush_noted;
static list_ext*flush_cb=NULL;
static log_level min_level=LOG_INFO;
static void(*state_observer)(void*);
static void*state_observer_priv;
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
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

void log_test_fill_records(size_t count,size_t bytes){
	uintn_t flags=spinlock_lock_irqsave(&log_lock);
	for(size_t i=0;i<count&&bytes<LOG_MAX_USAGE-256;i++){
		log_rec*r=log_reserve_locked(bytes);
		if(!r)break;
		r->level=LOG_VERBOSE;
		memset(r->string,'L',bytes);
		r->string[bytes]=0;
	}
	// Synthetic records are for cursor and eviction tests, not the console.
	log_flushed=log_head;
	spinlock_unlock_irqrestore(&log_lock,flags);
}
#else
static void log_test_irq_window(unsigned stage){(void)stage;}
#endif

static bool log_flush_claim(bool wait){
	uintn_t flags;
	bool noted=false;
	for(;;){
		flags=irq_save();
		if(!spinlock_trylock(&flush_lock))break;
		irq_restore(flags);
		if(!noted&&!__atomic_exchange_n(&flush_noted,true,__ATOMIC_ACQ_REL)){
			char line[224];
			noted=true;
			int length=snprintf(line,sizeof(line),
				"log-flush busy cpu=%u site=%p owner=%u acquire=%p callback=%p data=%p\n",
				(unsigned)cpu_get_number(),__builtin_return_address(0),
				(unsigned)__atomic_load_n(&emit_owner,__ATOMIC_ACQUIRE),
				__atomic_load_n(&flush_site,__ATOMIC_RELAXED),
				(void*)__atomic_load_n(&active_callback,__ATOMIC_ACQUIRE),
				__atomic_load_n(&active_data,__ATOMIC_RELAXED));
			if(length>0&&!ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U)))
				__atomic_store_n(&flush_noted,false,__ATOMIC_RELEASE);
		}
		if(!wait)return false;
		cpu_relax();
	}
	log_test_irq_window(LOG_TEST_FLUSH);
	/* Publish before allowing a local IRQ to append another record. */
	__atomic_store_n(&flush_site,__builtin_return_address(0),__ATOMIC_RELAXED);
	__atomic_store_n(&emit_owner,cpu_get_number(),__ATOMIC_RELEASE);
	__atomic_store_n(&flush_noted,false,__ATOMIC_RELEASE);
	irq_restore(flags);
	log_test_irq_window(LOG_TEST_OWNER);
	return true;
}

static void log_flush_acquire(void){
	(void)log_flush_claim(true);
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

static void log_notify_state(void){
	void(*observer)(void*)=__atomic_load_n(&state_observer,__ATOMIC_ACQUIRE);
	if(observer&&sched_is_enabled())observer(state_observer_priv);
}

void log_state_observer(void(*observer)(void*),void*priv){
	state_observer_priv=priv;
	__atomic_store_n(&state_observer,observer,__ATOMIC_RELEASE);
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
static void log_emit_backend(log_backend*backend,log_level level,const char*line,size_t len){
	__atomic_store_n(&active_data,backend->data,__ATOMIC_RELAXED);
	__atomic_store_n(&active_callback,backend->cb,__ATOMIC_RELEASE);
	backend->cb(level,line,len,backend->data);
	__atomic_store_n(&active_callback,NULL,__ATOMIC_RELEASE);
}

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
			log_emit_backend(only,item->level,line,len);
		goto out;
	}
	if(likely((l=list_first_ext(flush_cb))))do{
		LIST_DATA_DECLARE(info,l,log_backend*);
		if(unlikely(!info||!info->name[0]||!info->cb))continue;
		if(info->level!=LOG_ALL&&item->level>info->level)continue;
		log_emit_backend(info,item->level,line,len);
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
static void log_flush(bool wait){
	uint64_t from,to;
	uintn_t flags;
	if(__atomic_load_n(&emit_owner,__ATOMIC_ACQUIRE)==cpu_get_number())return;
	if(!log_flush_claim(wait))return;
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
	log_flush(true);
}

void log_flush_sync(void){
	log_flush(true);
}

void log_flush_try(void){
	log_flush(false);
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
	r->sequence=log_next_sequence++;
	log_head+=need;
	return r;
}

static bool log_buffer_write_record(log_level level,uint32_t facility,
	const char*str,size_t len,uid_t uid,pid_t pid,uint32_t extra_flags,
	uint64_t*sequence
){
	log_rec*r;
	uintn_t flags=spinlock_lock_irqsave(&log_lock);
	log_test_irq_window(LOG_TEST_BUFFER);
	if(unlikely(!(r=log_reserve_locked(len)))){
		spinlock_unlock_irqrestore(&log_lock,flags);
		return false;
	}
	r->level=level;
	r->facility=facility;
	r->uid=uid;
	r->pid=pid;
	r->flags=extra_flags;
	if(sequence)*sequence=r->sequence;
	timer_read_timespec(&r->time);
	memcpy(r->string,str,len);
	r->string[len]=0;
	spinlock_unlock_irqrestore(&log_lock,flags);
	if(sched_is_enabled())wait_queue_wake_all_context(&log_wait);
	log_notify_state();
	return true;
}

bool log_buffer_write(log_level level,const char*str,size_t len){
	return log_buffer_write_record(level,0,str,len,0,0,0,NULL);
}

#ifdef CONFIG_FULL_SELFTEST
bool log_test_write(log_level level,const char*str,size_t len){
	bool result=log_buffer_write(level,str,len);
	if(result)log_flush_try();
	return result;
}
#endif

bool log_level_enabled(log_level level){
	return level<=min_level;
}

bool log_feature_enabled(uint64_t feature){
	return has_flag(features,feature);
}

log_level log_level_get(void){
	return min_level;
}

int log_level_set(log_level level){
	if(level>LOG_VERBOSE)RET(EINVAL);
	min_level=level;
	return 0;
}

static uint64_t log_oldest_sequence_locked(void){
	uint64_t pos=log_tail;
	while(pos<log_head){
		log_rec*r=LOG_RING_AT(pos);
		if(unlikely(!log_record_size_valid(pos,r)))return log_next_sequence;
		if(r->magic==LOG_ITEM_MAGIC)return r->sequence;
		pos+=r->size;
	}
	return log_next_sequence;
}

static size_t log_retained_locked(void){
	size_t count=0;
	uint64_t pos=log_tail;
	while(pos<log_head){
		log_rec*r=LOG_RING_AT(pos);
		if(unlikely(!log_record_size_valid(pos,r)))break;
		if(r->magic==LOG_ITEM_MAGIC)count++;
		pos+=r->size;
	}
	return count;
}

void log_state_get(log_state*state){
	uintn_t flags;
	size_t retained;
	if(!state)return;
	flags=spinlock_lock_irqsave(&log_lock);
	state->oldest_sequence=log_oldest_sequence_locked();
	state->next_sequence=log_next_sequence;
	retained=log_retained_locked();
	state->dropped_records=log_next_sequence>retained+1?
		log_next_sequence-retained-1:0;
	state->capacity_bytes=LOG_MAX_USAGE;
	spinlock_unlock_irqrestore(&log_lock,flags);
}

int log_cursor_after_sequence(uint64_t after,bool have_after,uint64_t*cursor){
	uint64_t pos,oldest;
	uintn_t flags;
	if(!cursor)RET(EINVAL);
	flags=spinlock_lock_irqsave(&log_lock);
	oldest=log_oldest_sequence_locked();
	if(!have_after||after>=log_next_sequence){
		*cursor=log_head;
		spinlock_unlock_irqrestore(&log_lock,flags);
		return 0;
	}
	if(after+1<oldest){
		spinlock_unlock_irqrestore(&log_lock,flags);
		RET(EOVERFLOW);
	}
	for(pos=log_tail;pos<log_head;){
		log_rec*r=LOG_RING_AT(pos);
		if(unlikely(!log_record_size_valid(pos,r))){
			spinlock_unlock_irqrestore(&log_lock,flags);
			RET(EIO);
		}
		if(r->magic==LOG_ITEM_MAGIC&&r->sequence>after){
			*cursor=pos;
			spinlock_unlock_irqrestore(&log_lock,flags);
			return 0;
		}
		pos+=r->size;
	}
	*cursor=log_head;
	spinlock_unlock_irqrestore(&log_lock,flags);
	return 0;
}

int log_records_after(uint64_t after,bool have_after,size_t limit,
	log_record_cb callback,void*priv,size_t*count,size_t*lost,log_state*state
){
	log_state snapshot;
	log_rec*copy;
	uint64_t target;
	size_t written=0,skipped=0;
	int err=0;
	if(!count||!limit||!callback)RET(EINVAL);
	*count=0;
	if(lost)*lost=0;
	log_state_get(&snapshot);
	if(state)*state=snapshot;
	if(!have_after)target=snapshot.oldest_sequence;
	else{
		if(after>=snapshot.next_sequence)return 0;
		if(after+1<snapshot.oldest_sequence){
			skipped=snapshot.oldest_sequence-after-1;
			if(lost)*lost=skipped;
			RET(EOVERFLOW);
		}
		target=after+1;
	}
	if(!(copy=malloc(LOG_RECORD_MAX)))RET(ENOMEM);
	while(written<limit&&target<snapshot.next_sequence){
		log_record_info info;
		uint64_t pos,oldest;
		bool found=false;
		uintn_t flags=spinlock_lock_irqsave(&log_lock);
		oldest=log_oldest_sequence_locked();
		if(target<oldest){
			skipped+=oldest-target;
			err=EOVERFLOW;
			spinlock_unlock_irqrestore(&log_lock,flags);
			break;
		}
		for(pos=log_tail;pos<log_head;){
			log_rec*record=LOG_RING_AT(pos);
			if(unlikely(!log_record_size_valid(pos,record))){err=EIO;break;}
			if(record->magic==LOG_ITEM_MAGIC&&record->sequence>=target){
				memcpy(copy,record,record->size);
				found=true;
				break;
			}
			pos+=record->size;
		}
		spinlock_unlock_irqrestore(&log_lock,flags);
		if(err||!found)break;
		info=(log_record_info){
			.sequence=copy->sequence,
			.monotonic_ns=(uint64_t)copy->time.tv_sec*1000000000ULL+
				(uint64_t)copy->time.tv_nsec,
			.facility=copy->facility,
			.level=copy->level,
			.flags=copy->flags,
			.uid=copy->uid,
			.pid=copy->pid,
			.message=copy->string,
			.length=strnlen(copy->string,LOG_RECORD_MAX-sizeof(log_rec)),
		};
		written++;
		target=info.sequence+1;
		if((err=callback(&info,priv))){
			if(err==1){err=0;written--;}
			break;
		}
	}
	free(copy);
	*count=written;
	if(lost)*lost=skipped;
	return err;
}

#define LOG_WRITE_BURST 128
#define LOG_WRITE_RATE 256
#define LOG_WRITE_BUCKETS 8

typedef struct log_write_bucket{
	uid_t uid;
	uint64_t tokens;
	uint64_t last_ms;
}log_write_bucket;

static log_write_bucket log_write_buckets[LOG_WRITE_BUCKETS];
static spinlock log_write_lock=spinlock_initiator;

static bool log_write_allowed(uid_t uid){
	log_write_bucket*bucket=&log_write_buckets[uid%ARRAY_SIZE(log_write_buckets)];
	uint64_t now=timer_read_milliseconds(),elapsed,add;
	bool allowed;
	uintn_t flags=spinlock_lock_irqsave(&log_write_lock);
	if(bucket->uid!=uid||!bucket->last_ms)
		*bucket=(log_write_bucket){.uid=uid,.tokens=LOG_WRITE_BURST,.last_ms=now};
	else{
		elapsed=now-bucket->last_ms;
		add=elapsed*LOG_WRITE_RATE/1000;
		if(add){
			bucket->tokens=MIN(bucket->tokens+add,(uint64_t)LOG_WRITE_BURST);
			bucket->last_ms=now;
		}
	}
	allowed=bucket->tokens>0;
	if(allowed)bucket->tokens--;
	spinlock_unlock_irqrestore(&log_write_lock,flags);
	return allowed;
}

int log_write_record(uint32_t facility,log_level level,
	const char*message,size_t length,uint32_t uid,int32_t pid,uint64_t*sequence
){
	if(!message||length>LOG_RECORD_MAX-129U||level>LOG_VERBOSE||facility>23)RET(EINVAL);
	if(memchr(message,0,length))RET(EINVAL);
	if(!log_write_allowed(uid))RET(EAGAIN);
	if(!log_buffer_write_record(level,facility,message,length,uid,pid,
		LOG_RECORD_FLAG_AUTHENTICATED,sequence))RET(EMSGSIZE);
	return 0;
}

bool log_access_root(void){
	task*t=task_current();
	return !t||t->euid==0;
}
