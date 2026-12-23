/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LOGD_H
#define LOGD_H
#include<aux-log.h>
#include<signal.h>
#include<sys/socket.h>

#define LOGD_RECORDS 1024
#define LOGD_BUCKETS 256
#define LOGD_SOURCE_RECORDS 128
/* Sources that are no system unit: of one user but root, and of all of them. */
#define LOGD_UID_SOURCES 64
#define LOGD_SOURCES 1024
#define LOGD_BURST 32
#define LOGD_RATE 8
#define LOGD_PAGE 16
#define LOGD_FILE_SIZE (1024U*1024U)
#define LOGD_MAX_AGE (7ULL*24*60*60*1000000)

typedef struct logd_source{
	struct logd_source*next;
	pid_t pid;
	uid_t uid;
	char kind[16],unit[AUX_LOG_UNIT_MAX];
	unsigned tokens,records;
	uint64_t refill,seen,suppressed,summary;
	/* The most severe record the rate limit dropped, for its summary. */
	int suppressed_level;
	aux_log_record last;
}logd_source;

typedef struct logd_slot{
	aux_log_record record;
	logd_source*source;
	uint64_t stored;
}logd_slot;

typedef struct logd_writer{
	struct logd_writer*next,*hash_next;
	aux_log_record partial;
	size_t length;
}logd_writer;

typedef struct logd_pipe{
	struct logd_pipe*next;
	int fd,level;
	char unit[AUX_LOG_UNIT_MAX],stream[8];
	logd_writer*writers[64],*head,*tail;
}logd_pipe;

typedef struct logd{
	logd_slot ring[LOGD_RECORDS];
	logd_source*sources[LOGD_BUCKETS];
	logd_pipe*pipes,*tail;
	uint64_t next,epoch,suppressed,notified,console_time,file_retry,maintenance;
	uint64_t cleared;
	uint64_t security_seq,security_due;
	dev_t security_device;
	uint64_t max_age;
	int bus,writes,channel,size_prop,level,console_level,console,kmsg,file,syslog;
	int security_sub,security_file;
	size_t file_size,max_size;
	size_t security_size;
	const char*file_path;
	const char*security_path;
	char boot[33];
	bool dirty, security_pending, security_dirty;
}logd;

extern uint64_t logd_now(void);
extern void logd_init(logd*d);
extern void logd_free(logd*d);
extern int logd_boot(logd*d);
extern logd_source*logd_source_get(logd*d,const aux_log_record*r);
extern int logd_push(logd*d,aux_log_record*r);
extern void logd_summaries(logd*d);
extern void logd_clear(logd*d);
extern void logd_kernel(logd*d,const char*line);
extern void logd_identity(aux_log_record*r,pid_t pid,pid_t tid,uid_t uid,gid_t gid);
extern bool logd_exited(pid_t pid);
extern int logd_syslog(logd*d,const char*line,const struct ucred*who);
extern int logd_open(logd*d);
extern int logd_run(logd*d,volatile sig_atomic_t*stop);
extern void logd_close(logd*d);
extern void logd_put_int(ipcbus_writer*w,const char*key,int64_t value);
extern void logd_put_string(ipcbus_writer*w,const char*key,const char*value);
extern int logd_security_event(logd*d,ipcbus_view value,uint64_t lost);
extern bool logd_security_storage(logd*d);
extern int logd_security_sync(logd *d);
extern void logd_security_close(logd*d);
#endif
