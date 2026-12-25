#ifndef _KERNEL_LOG_H
#define _KERNEL_LOG_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct log_backend log_backend;
typedef enum log_level{
	LOG_EMERG    = 0x00,
	LOG_ALERT    = 0x01,
	LOG_CRITICAL = 0x02,
	LOG_ERROR    = 0x03,
	LOG_WARNING  = 0x04,
	LOG_NOTICE   = 0x05,
	LOG_INFO     = 0x06,
	LOG_DEBUG    = 0x07,
	LOG_VERBOSE  = 0x08,
	LOG_ALL      = 0xFF,
}log_level;
#define HAVE_log_level
#define LOG_FEATURE_SHOW_TIME  0x00000001 // show time on log line
#define LOG_FEATURE_SHOW_LEVEL 0x00000002 // show log level on log line
#define LOG_FEATURE_SHOW_STACK 0x00000004 // show stack backtrace every log line
#define LOG_FEATURE_FAST_FLUSH 0x00000008 // flush output every line
#define LOG_FEATURE_REFLUSH    0x00000010 // write old log to new backend
#define LOG_MAX_USAGE (128U*1024U)

// the longest single line the buffer will hold, including the header it grows
#define LOG_LINE_MAX (16U*1024U)
#if defined(HAVE_log_level)&&defined(HAVE_bool)&&defined(HAVE_size_t)
typedef bool(*log_flush_cb)(log_level level,const char*str,size_t len,void*data);
#define HAVE_log_flush_cb
extern log_backend*log_register_flush_cb(const char*name,log_level level,log_flush_cb cb,void*data);
/*
 * Register a backend for records produced from now on.  Unlike
 * log_register_flush_cb() this does not replay the retained history, which
 * matters for consoles whose output latency is proportional to its length.
 */
extern log_backend*log_register_flush_cb_no_replay(const char*name,log_level level,log_flush_cb cb,void*data);
/*
 * Publish a worker cursor in slot. The slot must outlive unregister/reset.
 * Acquisition and removal share the registry lock; teardown clears the slot
 * and waits for acquired readers, including callbacks. Never copy its pointer
 * into a replay call. Concurrent replay calls on a slot return -EBUSY.
 */
extern log_backend*log_register_flush_cb_async(const char*name,log_level level,
	log_flush_cb cb,void(*wake)(void*),void*data,log_backend**slot);
/* Panic replay is limited to callbacks that guarantee non-sleeping output. */
extern log_backend*log_register_flush_cb_panic_safe(
	const char*name,log_level level,log_flush_cb cb,void*data
);
extern log_backend*log_register_flush_cb_no_replay_panic_safe(
	const char*name,log_level level,log_flush_cb cb,void*data
);
extern bool log_panic_write(const char*str,size_t len);
extern bool log_panic_ramoops_write(const char*str,size_t len);
/*
 * Panic only: visit every retained line the backend in slot would print, oldest
 * first and without waiting. Returns false when a stopped CPU kept the log lock.
 */
extern bool log_panic_walk(log_backend**slot,void(*visit)(const char*line,size_t len,void*arg),void*arg);
extern uint64_t log_panic_backend_failures(void);
#endif
#if defined(HAVE_uint64_t)
extern void log_feature_disable(uint64_t feature);
extern void log_feature_enable(uint64_t feature);
#endif
extern void log_backend_reflush(log_backend*backend);
/* Return 1 when advanced, 0 when caught up, or a negative errno. */
extern int log_backend_replay_one(log_backend**slot);
#if defined(HAVE_bool)
extern bool log_backend_replay_pending(log_backend**slot);
#endif
/* Sleepable cursor drain, bounded per backend; atomic/panic callers only queue. */
extern int log_backend_drain(log_backend**slot);
/* Teardown may sleep; do not call it from a backend callback or under locks. */
extern int log_unregister_flush_cb(log_backend*backend);
extern int log_unregister_flush_cb_by_name(const char*name);
extern void log_flush_all(void);
/* The same, unless another CPU is at it: then that one writes them out, and this returns at once. */
extern void log_flush_try(void);
/*
 * Deliver currently buffered records to synchronous backends and, when
 * sleepable, wait for asynchronous cursors (log_drain_timeout_ms per backend,
 * default 1000 ms). A stalled console produces a rate-limited synchronous WARN.
 * Atomic/panic callers only guarantee queueing for asynchronous backends.
 * Call without locks when waiting for asynchronous delivery is required.
 */
extern void log_flush_sync(void);
// kernel/kernel/log.c: discard the whole buffer
extern void log_reset(void);
// discard buffered records without resetting the monotonic reader sequence
extern void log_clear(void);
#if defined(HAVE_uint64_t)
/*
 * kernel/kernel/log.c: how many lines the ring threw away to make room
 * before anything had flushed them. Non zero means the buffer wrapped.
 */
extern uint64_t log_dropped_count(void);
// kernel/kernel/log.c: total bytes ever written to the ring
extern uint64_t log_stored_bytes(void);
// copy the next formatted record at cursor, advancing it on success; a long one is cut, still ending its line
extern int log_read(uint64_t*cursor,char*buff,size_t len,size_t*reads);
// as log_read, but EINVAL with the cursor kept when the whole record does not fit, as Linux /dev/kmsg
extern int log_read_record(uint64_t*cursor,char*buff,size_t len,size_t*reads);
/* Read a record and report sequence gaps evicted before this reader caught up. */
extern int log_read_record_sequence(
	uint64_t*cursor,char*buff,size_t len,size_t*reads,
	uint64_t*sequence,uint64_t*lost
);
struct file;
typedef struct log_state{
	uint64_t oldest_sequence;
	uint64_t next_sequence;
	uint64_t dropped_records;
	uint64_t capacity_bytes;
}log_state;
typedef struct log_record_info{
	uint64_t sequence;
	uint64_t monotonic_ns;
	uint32_t facility;
	uint32_t level;
	uint32_t flags;
	uint32_t uid;
	int32_t pid;
	const char*message;
	size_t length;
}log_record_info;
typedef int(*log_record_cb)(const log_record_info*record,void*priv);
enum{
	LOG_RECORD_FLAG_AUTHENTICATED=1U<<0,
};
extern log_level log_level_get(void);
extern int log_level_set(log_level level);
extern void log_state_get(log_state*state);
extern int log_records_after(uint64_t after,bool have_after,size_t limit,
	log_record_cb callback,void*priv,size_t*count,size_t*lost,log_state*state);
extern int log_cursor_after_sequence(uint64_t after,bool have_after,uint64_t*cursor);
extern int log_write_record(uint32_t facility,log_level level,
	const char*message,size_t length,uint32_t uid,int32_t pid,uint64_t*sequence);
extern bool log_access_root(void);
extern void log_state_observer(void(*observer)(void*),void*priv);
// for sched_lock_release(): the notification of a line logged while it was held
extern void log_state_run_deferred(void);
#ifdef CONFIG_SELFTEST
// runs fn as an interrupt arriving while the subscribers of State are locked would
extern void log_test_state_locked(void(*fn)(void));
#endif
extern struct file*log_follow_file_new(uint64_t after,bool have_after,uint32_t uid);
struct poll_table;
extern uint32_t log_poll(struct file*fo,uint64_t cursor,struct poll_table*table);
#endif
#if defined(HAVE_log_level)&&defined(HAVE_bool)
// whether a record at level is kept, to skip formatting one that is not
extern bool log_level_enabled(log_level level);
#endif
#include <kernel/core/dyndbg.h>
#if defined(HAVE_log_level)
extern void log_print(log_level level,const char*str);
#define r_log_print(r,level,str) do{\
	log_printf(level,str);\
	return r;\
}while(0)
#define e_log_print(r,level,str) do{\
	log_printf(level,str);\
	RET(r);\
}while(0)
#if defined(cdecl_attr_printf)
extern void log_printf(log_level level,const char*fmt,...) cdecl_attr_printf(2,3);
/* Bypass backend flush only while deliberately exercising ring eviction. */
extern void log_printf_buffered_for_test(log_level level,const char*fmt,...) cdecl_attr_printf(2,3);
#define r_log_printf(r,level,fmt...) do{\
	log_printf(level,fmt);\
	return r;\
}while(0)
#define e_log_printf(r,level,fmt...) do{\
	log_printf(level,fmt);\
	RET(r);\
}while(0)
#endif
#if defined(HAVE_va_list)
extern void log_vprintf(log_level level,const char*fmt,va_list va);
extern void log_vprintf_dynamic(log_level level,const char*fmt,va_list va);
extern void log_printf_dynamic(log_level level,const char*fmt,...)
	cdecl_attr_printf(2,3);
extern void log_vprintf_locked(log_level level,const char*fmt,va_list va);
#endif
#ifndef LOG_PREFIX
#ifdef TAG
#define LOG_PREFIX TAG": "
#else
#define LOG_PREFIX
#endif
#endif
#ifndef LOG_MODULE
#ifdef TAG
#define LOG_MODULE TAG
#else
#define LOG_MODULE "kernel"
#endif
#endif
#define __DYNDBG_NAME(_prefix,_id) CONCATENATE(_prefix,_id)
#define __DYNDBG_LOG(_id,_fmt,...) ({\
	static dyndbg_site __DYNDBG_NAME(__dyndbg_log_,_id) cdecl_attr(section(".dyndbg"),used,aligned(sizeof(void*)))={\
		.module=LOG_MODULE,.file=__FILE__,.function=__func__,.line=__LINE__,\
		.format=__builtin_constant_p(_fmt)?LOG_PREFIX _fmt:"<dynamic>",.flags=0};\
	if(dyndbg_site_enabled(&__DYNDBG_NAME(__dyndbg_log_,_id)))\
		dyndbg_log_printf(&__DYNDBG_NAME(__dyndbg_log_,_id),LOG_PREFIX _fmt,##__VA_ARGS__);\
})
#define __DYNDBG_LOG_CALL(_id,_fmt,...) __DYNDBG_LOG(_id,_fmt,##__VA_ARGS__)
#define __DYNDBG_RAW_LOG(_id,_fmt,...) do{\
	static dyndbg_site __DYNDBG_NAME(__dyndbg_raw_,_id) cdecl_attr(section(".dyndbg"),used,aligned(sizeof(void*)))={\
		.module=LOG_MODULE,.file=__FILE__,.function=__func__,.line=__LINE__,\
		.format=__builtin_constant_p(_fmt)?_fmt:"<dynamic>",.flags=0};\
	if(dyndbg_site_enabled(&__DYNDBG_NAME(__dyndbg_raw_,_id)))\
		dyndbg_log_printf(&__DYNDBG_NAME(__dyndbg_raw_,_id),_fmt,##__VA_ARGS__);\
}while(0)
#define __DYNDBG_PRINTF(_id,_fmt,...) ({\
	__DYNDBG_RAW_LOG(_id,_fmt,##__VA_ARGS__);\
})
#define __DYNDBG_PRINT(_id,_text) ({\
	static dyndbg_site __DYNDBG_NAME(__dyndbg_print_,_id) cdecl_attr(section(".dyndbg"),used,aligned(sizeof(void*)))={\
		.module=LOG_MODULE,.file=__FILE__,.function=__func__,.line=__LINE__,\
		.format=__builtin_constant_p(_text)?_text:"<dynamic>",.flags=0};\
	if(dyndbg_site_enabled(&__DYNDBG_NAME(__dyndbg_print_,_id)))\
		dyndbg_log_printf(&__DYNDBG_NAME(__dyndbg_print_,_id),"%s",_text);\
})
#define log_printf(_level,_fmt,...) (\
	__builtin_constant_p(_level)&&((_level)==LOG_DEBUG) ?\
	__DYNDBG_PRINTF(__COUNTER__,_fmt,##__VA_ARGS__) :\
	log_printf(_level,_fmt,##__VA_ARGS__))
#define log_print(_level,_text) (\
	__builtin_constant_p(_level)&&((_level)==LOG_DEBUG) ?\
	__DYNDBG_PRINT(__COUNTER__,_text) :\
	log_print(_level,_text))
#define log_verb(fmt...)             log_printf(LOG_VERBOSE,LOG_PREFIX fmt)
#define log_verbose(fmt...)          log_printf(LOG_VERBOSE,LOG_PREFIX fmt)
#define log_dbg(fmt,...)             __DYNDBG_LOG_CALL(__COUNTER__,fmt,##__VA_ARGS__)
#define log_debug(fmt,...)           __DYNDBG_LOG_CALL(__COUNTER__,fmt,##__VA_ARGS__)
#define log_info(fmt...)           log_printf(LOG_INFO,LOG_PREFIX fmt)
#define log_notice(fmt...)         log_printf(LOG_NOTICE,LOG_PREFIX fmt)
#define log_warn(fmt...)           log_printf(LOG_WARNING,LOG_PREFIX fmt)
#define log_warning(fmt...)        log_printf(LOG_WARNING,LOG_PREFIX fmt)
#define log_err(fmt...)            log_printf(LOG_ERROR,LOG_PREFIX fmt)
#define log_error(fmt...)          log_printf(LOG_ERROR,LOG_PREFIX fmt)
#define log_crit(fmt...)           log_printf(LOG_CRITICAL,LOG_PREFIX fmt)
#define log_critical(fmt...)       log_printf(LOG_CRITICAL,LOG_PREFIX fmt)
#define log_alert(fmt...)          log_printf(LOG_ALERT,LOG_PREFIX fmt)
#define log_emerg(fmt...)          log_printf(LOG_EMERG,LOG_PREFIX fmt)
#define log_emergency(fmt...)      log_printf(LOG_EMERG,LOG_PREFIX fmt)
#define r_log_verb(r,fmt...) do{\
	log_verb(fmt);\
	return r;\
}while(0)
#define r_log_verbose(r,fmt...) do{\
	log_verbose(fmt);\
	return r;\
}while(0)
#define r_log_dbg(r,fmt...) do{\
	log_dbg(fmt);\
	return r;\
}while(0)
#define r_log_debug(r,fmt...) do{\
	log_debug(fmt);\
	return r;\
}while(0)
#define r_log_info(r,fmt...) do{\
	log_info(fmt);\
	return r;\
}while(0)
#define r_log_notice(r,fmt...) do{\
	log_notice(fmt);\
	return r;\
}while(0)
#define r_log_warn(r,fmt...) do{\
	log_warn(fmt);\
	return r;\
}while(0)
#define r_log_warning(r,fmt...) do{\
	log_warning(fmt);\
	return r;\
}while(0)
#define r_log_err(r,fmt...) do{\
	log_err(fmt);\
	return r;\
}while(0)
#define r_log_error(r,fmt...) do{\
	log_error(fmt);\
	return r;\
}while(0)
#define r_log_crit(r,fmt...) do{\
	log_crit(fmt);\
	return r;\
}while(0)
#define r_log_critical(r,fmt...) do{\
	log_critical(fmt);\
	return r;\
}while(0)
#define r_log_alert(r,fmt...) do{\
	log_alert(fmt);\
	return r;\
}while(0)
#define r_log_emerg(r,fmt...) do{\
	log_emerg(fmt);\
	return r;\
}while(0)
#define r_log_emergency(r,fmt...) do{\
	log_emergency(fmt);\
	return r;\
}while(0)
#define e_log_verb(r,fmt...) do{\
	log_verb(fmt);\
	RET(r);\
}while(0)
#define e_log_verbose(r,fmt...) do{\
	log_verbose(fmt);\
	RET(r);\
}while(0)
#define e_log_dbg(r,fmt...) do{\
	log_dbg(fmt);\
	RET(r);\
}while(0)
#define e_log_debug(r,fmt...) do{\
	log_debug(fmt);\
	RET(r);\
}while(0)
#define e_log_info(r,fmt...) do{\
	log_info(fmt);\
	RET(r);\
}while(0)
#define e_log_notice(r,fmt...) do{\
	log_notice(fmt);\
	RET(r);\
}while(0)
#define e_log_warn(r,fmt...) do{\
	log_warn(fmt);\
	RET(r);\
}while(0)
#define e_log_warning(r,fmt...) do{\
	log_warning(fmt);\
	RET(r);\
}while(0)
#define e_log_err(r,fmt...) do{\
	log_err(fmt);\
	RET(r);\
}while(0)
#define e_log_error(r,fmt...) do{\
	log_error(fmt);\
	RET(r);\
}while(0)
#define e_log_crit(r,fmt...) do{\
	log_crit(fmt);\
	RET(r);\
}while(0)
#define e_log_critical(r,fmt...) do{\
	log_critical(fmt);\
	RET(r);\
}while(0)
#define e_log_alert(r,fmt...) do{\
	log_alert(fmt);\
	RET(r);\
}while(0)
#define e_log_emerg(r,fmt...) do{\
	log_emerg(fmt);\
	RET(r);\
}while(0)
#define e_log_emergency(r,fmt...) do{\
	log_emergency(fmt);\
	RET(r);\
}while(0)
#endif
#ifdef __cplusplus
}
#endif
#endif
