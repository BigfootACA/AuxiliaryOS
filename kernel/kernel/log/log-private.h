#ifndef KERNEL_KERNEL_LOG_LOG_PRIVATE_H
#define KERNEL_KERNEL_LOG_LOG_PRIVATE_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>

#define LOG_RECORD_MAX LOG_LINE_MAX

struct file;

extern const char*log_level_to_string(log_level level,const char*def);
extern bool log_buffer_write(log_level level,const char*str,size_t len);
extern bool log_feature_enabled(uint64_t feature);
extern void log_flush_try(void);
enum log_panic_flush_result{
	LOG_PANIC_FLUSH_DELIVERED,
	LOG_PANIC_FLUSH_DEFERRED,
	LOG_PANIC_FLUSH_RAW,
};
extern enum log_panic_flush_result log_panic_flush(void);
enum log_test_irq_stage{
	LOG_TEST_BUFFER,LOG_TEST_FLUSH,LOG_TEST_OWNER,
	LOG_TEST_RECORD_BEGIN,LOG_TEST_RECORD_END,LOG_TEST_RECORD_GAP,
};
extern void log_test_set_irq_hook(unsigned stage,void(*hook)(void*),void*data);
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
extern void log_test_fill_records(size_t count,size_t bytes);
extern bool log_test_write(log_level level,const char*str,size_t len);
enum log_test_replay_stage{
	LOG_TEST_REPLAY_GET,LOG_TEST_REPLAY_CALLBACK,LOG_TEST_REPLAY_RESULT,
	LOG_TEST_REPLAY_DETACHED,LOG_TEST_REPLAY_TIMEOUT,
	LOG_TEST_REPLAY_WAIT,
};
extern void log_test_set_replay_hook(log_backend**slot,
	void(*hook)(unsigned,const char*,int,void*),void*data);
extern void log_test_replay_window(log_backend**slot,unsigned stage,const char*line,int result);
extern void log_test_replay_padding(const char*before,const char*after);
extern void log_test_evict_padding(void);
extern int log_test_reset_replay(log_backend**slot);
extern void log_test_panic_skip_serial(bool skip);
#endif

#endif
