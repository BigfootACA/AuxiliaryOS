/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_LOG_H
#define _AUX_LOG_H
#include<ipcbus.h>
#include<stdarg.h>

#define AUX_LOG_PATH "/system/log"
#define AUX_LOG_TAG_MAX 64
#define AUX_LOG_TEXT_MAX 512
#define AUX_LOG_UNIT_MAX 256
#define AUX_LOG_FIELDS_MAX 512
#define AUX_LOG_EMERG 0
#define AUX_LOG_ALERT 1
#define AUX_LOG_CRIT 2
#define AUX_LOG_ERR 3
#define AUX_LOG_WARN 4
#define AUX_LOG_NOTICE 5
#define AUX_LOG_INFO 6
#define AUX_LOG_DEBUG 7
#define AUX_LOG_VERBOSE 8

typedef struct aux_log_record{
	uint64_t seq,time,realtime,received;
	pid_t pid,tid;
	uid_t uid;
	gid_t gid;
	int level,facility;
	char boot[33],comm[64],unit[AUX_LOG_UNIT_MAX],stream[8],buffer[8];
	char fields[AUX_LOG_FIELDS_MAX];
	char tag[AUX_LOG_TAG_MAX],source[16],message[AUX_LOG_TEXT_MAX];
}aux_log_record;

typedef struct aux_log_query{
	uint64_t cursor,epoch,since,until;
	int level;
	pid_t pid;
	const char*tag,*source,*unit,*boot,*buffer;
	/* Out: how many clears have removed records; a change voids what was read before. */
	uint64_t cleared;
	/* Out: the oldest record still kept; those before it have been overwritten. */
	uint64_t oldest;
	/* In: how long one read may wait for its reply; 0 for a second. */
	int timeout_ms;
}aux_log_query;

typedef void(*aux_log_read_fn)(const aux_log_record*record,void*opaque);

extern int aux_log(int level,const char*tag,const char*fmt,...) __attribute__((format(printf,3,4)));
extern int aux_vlog(int level,const char*tag,const char*fmt,va_list ap);
/* Advances cursor even when filters match nothing; lost counts overwritten records. */
extern int aux_log_read(int bus,aux_log_query*query,aux_log_read_fn fn,void*opaque,uint64_t*lost);
extern int aux_log_format(const aux_log_record*record,char*text,size_t size);
extern const char*aux_log_level_name(int level);
extern int aux_log_json(const aux_log_record*record,char*text,size_t size);
#endif
