#ifndef KERNEL_KERNEL_LOG_LOG_PRIVATE_H
#define KERNEL_KERNEL_LOG_LOG_PRIVATE_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>

#define LOG_RECORD_MAX LOG_LINE_MAX

extern const char*log_level_to_string(log_level level,const char*def);
extern bool log_buffer_write(log_level level,const char*str,size_t len);
extern bool log_level_enabled(log_level level);
extern bool log_feature_enabled(uint64_t feature);

#endif
