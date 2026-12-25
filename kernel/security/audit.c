#define TAG "audit"
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <context.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/ns/capable.h>
#include <kernel/security/audit.h>
#include <kernel/task/sync.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/task/workqueue.h>
#include <kernel/time/timer.h>

#define AUDIT_RING_BYTES (256U * 1024U)
#define AUDIT_REPLAY_MAX 64U
#define AUDIT_RATE_DOMAINS 256U
#define AUDIT_RATE_NS 1000000000ULL
#define AUDIT_RATE_BURST 5U
#define AUDIT_RECORD_BURST 5U
#define AUDIT_STALL_MS 200U

struct audit_rate {
	uint64_t start;
	uint32_t uid, count, sid;
	char domain[64];
	bool used;
};

struct audit_record_rate {
	uint64_t start, count, first, last;
	uint32_t uid, admitted;
	bool used;
};

#define AUDIT_SLOTS (AUDIT_RING_BYTES / sizeof(struct security_audit_record))

static struct security_audit_record audit_ring[AUDIT_SLOTS];
static uint64_t audit_seq, audit_delivery, audit_dropped, audit_unreported;
static uint64_t audit_suppressed;
static struct audit_rate audit_rates[AUDIT_RATE_DOMAINS], audit_overflow_rate;
static struct audit_record_rate audit_record_rates[AUDIT_RATE_DOMAINS], audit_record_overflow;
static spinlock audit_lock = spinlock_initiator;
static ipcbus_kchannel *audit_channel;
static bool audit_pending, audit_draining;
static completion audit_drained = completion_initiator("audit-drained");
static struct task *audit_sender;
static void audit_publish(work_struct *work);
static DECLARE_WORK(audit_work, audit_publish);
static void audit_poll(work_struct *work);
static DECLARE_DELAYED_WORK(audit_poll_work, audit_poll);

static uint64_t audit_time(void)
{
	uint64_t freq = timer_read_freq(), tick = timer_read_tick();
	return freq ? tick / freq * 1000000000ULL +
		tick % freq * 1000000000ULL / freq : 0;
}

static void audit_enqueue(struct security_audit_record *record)
{
	record->seq = ++audit_seq;
	audit_ring[(record->seq - 1) % AUDIT_SLOTS] = *record;
}

static bool audit_record_summary(struct audit_record_rate *rate)
{
	if (!rate->count)
		return false;
	struct security_audit_record record = {
		.time_ns = rate->last, .first_ns = rate->first, .last_ns = rate->last,
		.count = rate->count, .uid = rate->uid, .euid = rate->uid,
	};
	strlcpy(record.type, "RATE_LIMITED", sizeof(record.type));
	strlcpy(record.scontext, "unknown", sizeof(record.scontext));
	strlcpy(record.tcontext, "unknown", sizeof(record.tcontext));
	audit_enqueue(&record);
	rate->count = 0;
	return true;
}

static bool audit_record_limit(const struct security_audit_record *record,
	uint64_t now, bool *queued)
{
	struct audit_record_rate *rate = NULL, *vacant = NULL;
	for (size_t index = 0; index < AUDIT_RATE_DOMAINS; index++) {
		struct audit_record_rate *candidate = &audit_record_rates[index];
		if (candidate->used && candidate->uid == record->euid) {
			rate = candidate;
			break;
		}
		if (!vacant && (!candidate->used || now - candidate->start >= AUDIT_RATE_NS))
			vacant = candidate;
	}
	if (!rate) {
		rate = vacant ? vacant : &audit_record_overflow;
		if (vacant) {
			*queued |= audit_record_summary(rate);
			*rate = (struct audit_record_rate){ .uid = record->euid, .start = now, .used = true };
		} else if (!rate->used) {
			*rate = (struct audit_record_rate){ .uid = UINT32_MAX, .start = now, .used = true };
		}
	}
	if (now - rate->start >= AUDIT_RATE_NS) {
		*queued |= audit_record_summary(rate);
		rate->start = now;
		rate->admitted = 0;
	}
	if (rate->admitted < AUDIT_RECORD_BURST) {
		rate->admitted++;
		return true;
	}
	if (!rate->count)
		rate->first = record->time_ns;
	rate->last = record->time_ns;
	rate->count++;
	audit_suppressed++;
	return false;
}

/* Summarize the windows that are over, or all: how many records that stands for. */
static uint64_t audit_record_flush(uint64_t now, bool all)
{
	uint64_t limited = 0;
	uintn_t flags = spinlock_lock_irqsave(&audit_lock);
	for (size_t index = 0; index <= AUDIT_RATE_DOMAINS; index++) {
		struct audit_record_rate *rate = index < AUDIT_RATE_DOMAINS ?
			&audit_record_rates[index] : &audit_record_overflow;
		if (!rate->used || (!all && now - rate->start < AUDIT_RATE_NS))
			continue;
		limited += rate->count;
		audit_record_summary(rate);
	}
	spinlock_unlock_irqrestore(&audit_lock, flags);
	if (limited)
		__atomic_store_n(&audit_pending, true, __ATOMIC_RELEASE);
	return limited;
}

static bool audit_ratelimit(const struct security_audit_record *record,uint32_t sid)
{
	/* Producers can enter the ring out of timestamp order. */
	uint64_t now=audit_time();
	bool labeled=!sid&&record->scontext[0]&&strcmp(record->scontext,"unknown");
	struct audit_rate *rate = NULL, *vacant = NULL;
	for (size_t index = 0; index < AUDIT_RATE_DOMAINS; index++) {
		struct audit_rate *candidate = &audit_rates[index];
		if (candidate->used && candidate->sid==sid && (sid||(labeled?
			!strncmp(candidate->domain,record->scontext,sizeof(candidate->domain)-1):
			!candidate->domain[0]&&candidate->uid==record->euid))) {
			rate = candidate;
			break;
		}
		if (!vacant && (!candidate->used || now - candidate->start >= AUDIT_RATE_NS))
			vacant = candidate;
	}
	if (!rate) {
		rate = vacant ? vacant : &audit_overflow_rate;
		if (vacant) {
			*rate = (struct audit_rate){ .uid = record->euid, .sid = sid, .start = now, .used = true };
			if(labeled)strlcpy(rate->domain,record->scontext,sizeof(rate->domain));
		}
	}
	if (!rate->used || now - rate->start >= AUDIT_RATE_NS) {
		rate->start = now;
		rate->count = 0;
		rate->used = true;
	}
	if (rate->count >= AUDIT_RATE_BURST) {
		audit_suppressed++;
		return false;
	}
	rate->count++;
	return true;
}

static const char *audit_capability_name(unsigned cap)
{
	static const char *const names[]={
		"chown","dac_override","dac_read_search","fowner","fsetid","kill",
		"setgid","setuid","setpcap","linux_immutable","net_bind_service",
		"net_broadcast","net_admin","net_raw","ipc_lock","ipc_owner",
		"sys_module","sys_rawio","sys_chroot","sys_ptrace","sys_pacct",
		"sys_admin","sys_boot","sys_nice","sys_resource","sys_time",
		"sys_tty_config","mknod","lease","audit_write","audit_control",
		"setfcap","mac_override","mac_admin","syslog","wake_alarm",
		"block_suspend","audit_read","perfmon","bpf","checkpoint_restore"
	};
	return cap<ARRAY_SIZE(names)?names[cap]:"unknown";
}

static int64_t audit_syscall_number(const struct task *task)
{
	if (!task || task!=task_current() || !task->trap_ctx) return -1;
#if defined(HAVE_cpu_context_aarch64)
	return (int64_t)task->trap_ctx->arm64.x8;
#elif defined(HAVE_cpu_context_arm)
	return (int64_t)task->trap_ctx->arm.r7;
#elif defined(HAVE_cpu_context_x86_64)
	return (int64_t)task->trap_ctx->x86_64.rax;
#elif defined(HAVE_cpu_context_riscv)
	return (int64_t)task->trap_ctx->riscv.gregs[17];
#else
	return -1;
#endif
}

static const char *audit_arch(void)
{
#if defined(__aarch64__)
	return "aarch64";
#elif defined(__arm__)
	return "arm";
#elif defined(__x86_64__)
	return "x86_64";
#elif defined(__riscv)
	return "riscv";
#else
	return "unknown";
#endif
}

static void audit_task(struct security_audit_record *record,const struct task *task,int result)
{
	record->time_ns=audit_time();
	record->result=result;
	record->syscall_nr=audit_syscall_number(task);
	if(task){
		record->pid=task->pid;record->tgid=task->tgid;
		record->uid=task->uid;record->euid=task->euid;
		if(task==task_current())strlcpy(record->comm,task->name?:"",sizeof(record->comm));
	}
	strlcpy(record->scontext,"unknown",sizeof(record->scontext));
	strlcpy(record->tcontext,"unknown",sizeof(record->tcontext));
	strlcpy(record->arch,audit_arch(),sizeof(record->arch));
}

static void audit_submit(struct security_audit_record *record,uint32_t sid,bool mac,bool kmsg)
{
	struct task *issuer = task_current();
	bool trusted = issuer && (issuer->cap_effective & (1ULL << NS_CAP_AUDIT_CONTROL));
	bool queued = false;
	uintn_t flags = spinlock_lock_irqsave(&audit_lock);
	bool denial = !strcmp(record->type, "AVC_DENIED") || !strcmp(record->type, "CAP_DENIED");
	if (trusted || (!mac && !denial) ||
	    audit_record_limit(record, audit_time(), &queued)) {
		record->kmsg = denial && kmsg && audit_ratelimit(record,sid);
		record->replay_only = issuer && issuer==audit_sender;
		audit_enqueue(record);
		queued = true;
	}
	spinlock_unlock_irqrestore(&audit_lock, flags);
	if (queued)
		__atomic_store_n(&audit_pending, true, __ATOMIC_RELEASE);
}

void security_audit_record(const struct security_audit_record *source)
{
	if(!source)return;
	struct security_audit_record record=*source;
	record.type[sizeof(record.type)-1]=0;
	record.comm[sizeof(record.comm)-1]=0;
	record.exe[sizeof(record.exe)-1]=0;
	record.scontext[sizeof(record.scontext)-1]=0;
	record.tcontext[sizeof(record.tcontext)-1]=0;
	record.tclass[sizeof(record.tclass)-1]=0;
	record.perms[sizeof(record.perms)-1]=0;
	record.object[sizeof(record.object)-1]=0;
	record.arch[sizeof(record.arch)-1]=0;
	if(!record.time_ns)record.time_ns=audit_time();
	audit_submit(&record,0,false,true);
}

void security_audit_avc(uint32_t sid,const char *source,const char *target,
	const char *class_name,const char *permission,bool denied,bool permissive,bool kmsg)
{
	struct security_audit_record record={0};
	audit_task(&record,task_current(),denied&&!permissive?EACCES:0);
	record.permissive=permissive;
	strlcpy(record.type,denied?"AVC_DENIED":"AVC_GRANTED_AUDIT",sizeof(record.type));
	strlcpy(record.scontext,source?:"invalid",sizeof(record.scontext));
	strlcpy(record.tcontext,target?:"invalid",sizeof(record.tcontext));
	strlcpy(record.tclass,class_name,sizeof(record.tclass));
	strlcpy(record.perms,permission,sizeof(record.perms));
	audit_submit(&record,sid,true,kmsg);
}

void security_audit_capable(const struct task *task, unsigned cap, int result)
{
	if (!task || !task->mm || (result != EACCES && result != EPERM)) return;
	struct security_audit_record record={0};
	audit_task(&record,task,result);
	record.cap=cap;
	strlcpy(record.type, "CAP_DENIED", sizeof(record.type));
	strlcpy(record.tclass, "capability", sizeof(record.tclass));
	strlcpy(record.perms, audit_capability_name(cap), sizeof(record.perms));
	strlcpy(record.object, "capability", sizeof(record.object));
	audit_submit(&record,0,false,true);
}

void security_audit_hook(const char *hook,int result)
{
	struct task *task=task_current();
	if(!task||!task->mm||(result!=EACCES&&result!=EPERM))return;
	struct security_audit_record record={0};
	audit_task(&record,task,result);
	strlcpy(record.type,"AVC_DENIED",sizeof(record.type));
	strlcpy(record.tclass,"security",sizeof(record.tclass));
	strlcpy(record.perms,hook,sizeof(record.perms));
	audit_submit(&record,0,false,true);
}

void security_audit_flush(void)
{
	if (__atomic_load_n(&audit_channel,__ATOMIC_ACQUIRE) &&
		__atomic_exchange_n(&audit_pending,false,__ATOMIC_ACQ_REL))
		schedule_work(&audit_work);
}

static int audit_write(ipcbus_writer *writer, const struct security_audit_record *record)
{
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"type");ipcbus_write_string(writer,record->type);
	ipcbus_write_key(writer,"seq");ipcbus_write_int(writer,record->seq);
	ipcbus_write_key(writer,"time_ns");ipcbus_write_int(writer,record->time_ns);
	if (record->count) {
		ipcbus_write_key(writer, "count");
		ipcbus_write_int(writer, record->count);
		ipcbus_write_key(writer, "first_ns");
		ipcbus_write_int(writer, record->first_ns);
		ipcbus_write_key(writer, "last_ns");
		ipcbus_write_int(writer, record->last_ns);
	}
	ipcbus_write_key(writer,"pid");ipcbus_write_int(writer,record->pid);
	ipcbus_write_key(writer,"tgid");ipcbus_write_int(writer,record->tgid);
	ipcbus_write_key(writer,"uid");ipcbus_write_int(writer,record->uid);
	ipcbus_write_key(writer,"euid");ipcbus_write_int(writer,record->euid);
	ipcbus_write_key(writer,"cap");ipcbus_write_int(writer,record->cap);
	ipcbus_write_key(writer,"result");ipcbus_write_int(writer,record->result);
	ipcbus_write_key(writer,"kmsg");ipcbus_write_bool(writer,record->kmsg);
	ipcbus_write_key(writer,"comm");ipcbus_write_string(writer,record->comm);
	ipcbus_write_key(writer,"exe");ipcbus_write_string(writer,record->exe);
	ipcbus_write_key(writer,"scontext");ipcbus_write_string(writer,record->scontext);
	ipcbus_write_key(writer,"tcontext");ipcbus_write_string(writer,record->tcontext);
	ipcbus_write_key(writer,"tclass");ipcbus_write_string(writer,record->tclass);
	ipcbus_write_key(writer,"perms");ipcbus_write_string(writer,record->perms);
	ipcbus_write_key(writer,"object");ipcbus_write_string(writer,record->object);
	ipcbus_write_key(writer,"syscall_nr");ipcbus_write_int(writer,record->syscall_nr);
	ipcbus_write_key(writer,"arch");ipcbus_write_string(writer,record->arch);
	ipcbus_write_key(writer,"permissive");ipcbus_write_bool(writer,record->permissive);
	return ipcbus_write_map_end(writer);
}

static int audit_send(const struct security_audit_record *record, uint64_t lost)
{
	ipcbus_writer writer;
	const void *data;
	size_t size;
	ipcbus_writer_init(&writer,NULL,0);
	if (lost) {
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"type");ipcbus_write_string(&writer,"LOST");
		ipcbus_write_key(&writer,"count");ipcbus_write_int(&writer,lost);
		ipcbus_write_map_end(&writer);
	} else audit_write(&writer,record);
	int error = ipcbus_writer_finish(&writer,&data,&size);
	if (!error) {
		/* Auditing the transport itself must not recursively publish events. */
		uintn_t flags=spinlock_lock_irqsave(&audit_lock);
		audit_sender=task_current();
		spinlock_unlock_irqrestore(&audit_lock,flags);
		error=ipcbus_kchannel_send(audit_channel,data,size);
		flags=spinlock_lock_irqsave(&audit_lock);
		audit_sender=NULL;
		spinlock_unlock_irqrestore(&audit_lock,flags);
	}
	ipcbus_writer_fini(&writer);
	return error;
}

static void audit_publish(work_struct *work)
{
	(void)work;
	for (;;) {
		struct security_audit_record record;
		uint64_t lost;
		uintn_t flags = spinlock_lock_irqsave(&audit_lock);
		if (audit_delivery == audit_seq) {
			bool drained = audit_draining;
			audit_draining = false;
			spinlock_unlock_irqrestore(&audit_lock,flags);
			if (drained)
				complete(&audit_drained);
			break;
		}
		if (audit_seq - audit_delivery > AUDIT_SLOTS) {
			uint64_t overwritten = audit_seq - audit_delivery - AUDIT_SLOTS;
			audit_delivery += overwritten;
			audit_dropped += overwritten;
			audit_unreported += overwritten;
		}
		lost = audit_unreported;
		audit_unreported = 0;
		record = audit_ring[audit_delivery++ % AUDIT_SLOTS];
		spinlock_unlock_irqrestore(&audit_lock,flags);
		if (lost && (record.replay_only || audit_send(NULL,lost))) {
			flags=spinlock_lock_irqsave(&audit_lock);
			audit_unreported += lost;
			spinlock_unlock_irqrestore(&audit_lock,flags);
		}
		if (record.kmsg)
			log_warn("avc: denied { %s } for pid=%u uid=%u scontext=%s tcontext=%s tclass=%s permissive=%u result=%d",
				record.perms,record.pid,record.euid,record.scontext,record.tcontext,
				record.tclass,record.permissive,record.result);
		if (record.replay_only || audit_send(&record,0)) {
			flags=spinlock_lock_irqsave(&audit_lock);
			audit_dropped++;
			audit_unreported++;
			spinlock_unlock_irqrestore(&audit_lock,flags);
		}
	}
}

static uint64_t audit_delivered(void)
{
	uintn_t flags = spinlock_lock_irqsave(&audit_lock);
	uint64_t delivered = audit_delivery;
	spinlock_unlock_irqrestore(&audit_lock, flags);
	return delivered;
}

/*
 * Before the machine stops, as nothing polls for the last records after that.
 * A slow console takes its time for each of them, so wait while they go out,
 * but not once nothing moves, and no longer than ms.
 */
void security_audit_drain(uint64_t ms)
{
	if (!__atomic_load_n(&audit_channel, __ATOMIC_ACQUIRE))
		return;
	/* Whoever reads the summaries may be gone by now, but the log is kept. */
	uint64_t limited = audit_record_flush(audit_time(), true);
	if (limited)
		log_warn("%llu more records were rate limited", (unsigned long long)limited);
	/*
	 * Else the worker has to print what others left in the log before its first
	 * record. As any line logged does: do not wait for a CPU stuck in a console.
	 */
	log_flush_try();
	completion_reinit(&audit_drained);
	uintn_t flags = spinlock_lock_irqsave(&audit_lock);
	audit_draining = true;
	spinlock_unlock_irqrestore(&audit_lock, flags);
	schedule_work(&audit_work);
	uint64_t start = timer_read_milliseconds(), delivered;
	int error;
	do {
		delivered = audit_delivered();
		error = wait_for_completion_uninterruptible_timeout(&audit_drained, AUDIT_STALL_MS);
	} while (error == ETIMEDOUT && audit_delivered() != delivered &&
		timer_read_milliseconds() - start < ms);
	if (error) {
		flags = spinlock_lock_irqsave(&audit_lock);
		uint64_t left = audit_seq - audit_delivery;
		spinlock_unlock_irqrestore(&audit_lock, flags);
		log_warn("%llu records are left behind: %s", (unsigned long long)left, strerror(error));
	}
}

static void audit_poll(work_struct *work)
{
	(void)work;
	audit_record_flush(audit_time(), false);
	security_audit_flush();
	queue_delayed_work(system_wq, &audit_poll_work, 100);
}

static int audit_replay(ipcbus_kcall *call, void *data)
{
	(void)data;
	if (ipcbus_kcall_mm(call) && !task_capable(task_current(), NS_CAP_AUDIT_READ))
		return -EACCES;
	ipcbus_view request = ipcbus_kcall_request(call);
	if (ipcbus_view_type(request) != IPCBUS_TYPE_MAP) return -EINVAL;
	for (size_t index = 0; index < ipcbus_view_count(request); index++) {
		const char *key = ipcbus_view_key_at(request, index, NULL);
		if (!key || (strcmp(key, "after") && strcmp(key, "limit"))) return -EINVAL;
	}
	int64_t after, limit = AUDIT_REPLAY_MAX;
	if (!ipcbus_view_int(ipcbus_view_get(request, "after"), &after) || after < 0)
		return -EINVAL;
	ipcbus_view requested_limit = ipcbus_view_get(request, "limit");
	if (requested_limit.at && (!ipcbus_view_int(requested_limit, &limit) ||
		limit < 1 || limit > AUDIT_REPLAY_MAX)) return -EINVAL;
	struct security_audit_record *records = malloc(sizeof(*records) * (size_t)limit);
	if (!records) return -ENOMEM;
	uint64_t oldest, newest, lost, next, suppressed, dropped;
	size_t count = 0;
	uintn_t flags = spinlock_lock_irqsave(&audit_lock);
	newest = audit_seq;
	suppressed = audit_suppressed;
	dropped = audit_dropped;
	oldest = newest > AUDIT_SLOTS ? newest - AUDIT_SLOTS + 1 : 1;
	if ((uint64_t)after > newest) {
		spinlock_unlock_irqrestore(&audit_lock, flags);
		free(records);
		return -EINVAL;
	}
	next = (uint64_t)after + 1;
	lost = next < oldest ? oldest - next : 0;
	if (next < oldest) next = oldest;
	while (next <= newest && count < (size_t)limit) {
		records[count++] = audit_ring[(next - 1) % AUDIT_SLOTS];
		next++;
	}
	spinlock_unlock_irqrestore(&audit_lock, flags);
	ipcbus_writer writer, row;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_writer_init(&row, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "oldest"); ipcbus_write_int(&writer, oldest);
	ipcbus_write_key(&writer, "newest"); ipcbus_write_int(&writer, newest);
	ipcbus_write_key(&writer, "lost"); ipcbus_write_int(&writer, lost);
	ipcbus_write_key(&writer, "dropped"); ipcbus_write_int(&writer, dropped);
	ipcbus_write_key(&writer, "kmsg_suppressed"); ipcbus_write_int(&writer, suppressed);
	ipcbus_write_key(&writer, "events"); ipcbus_write_array_begin(&writer);
	int error = 0;
	for (size_t index = 0; index < count; index++) {
		const void *value;
		size_t length;
		ipcbus_writer_reset(&row);
		audit_write(&row, &records[index]);
		if ((error = ipcbus_writer_finish(&row, &value, &length))) break;
		if ((error = ipcbus_write_view(&writer, ipcbus_view_root(value, length, NULL)))) break;
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer, "next"); ipcbus_write_int(&writer, next - 1);
	ipcbus_write_map_end(&writer);
	const void *reply;
	size_t length;
	if (!error) error = ipcbus_writer_finish(&writer, &reply, &length);
	if (!error) error = ipcbus_kcall_reply(call, reply, length);
	ipcbus_writer_fini(&row);
	ipcbus_writer_fini(&writer);
	free(records);
	return error ? -error : 0;
}

static void audit_init(void)
{
	ipcbus_kchannel *channel;
	ipcbus_kmethod *replay;
	int error = ipcbus_kchannel_create_cap("/kernel/security","Events",0444,
		NS_CAP_AUDIT_READ,&channel);
	if (!error) error = ipcbus_kmethod_create_group("/kernel/security", "Replay",
		IPCBUS_REG_SECRET, 0, 0555, audit_replay, NULL, &replay);
	PANIC_IF(error,"cannot publish audit events");
	__atomic_store_n(&audit_channel,channel,__ATOMIC_RELEASE);
	schedule_work(&audit_work);
}
REGISTER_TASK_INIT(audit_init);

static void audit_start(void)
{
	queue_delayed_work(system_wq, &audit_poll_work, 100);
}
REGISTER_PROBE_INIT(audit_start);
