/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_GADGET_ADB_H
#define _KERNEL_DRIVERS_USB_GADGET_ADB_H

#include <defines.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <adb/service.h>
#include <auxinstall/service.h>
#include <kernel/task/cgroup.h>
#include <kernel/task/sync.h>
#include <kernel/task/task-api.h>
#include <kernel/fs/filesystem.h>
#include <kernel/task/workqueue.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/usb/usb-composite.h>
#include <kernel/net/socket.h>
#include <sys/un.h>

#define ADB_MAX_PAYLOAD (1024U * 1024U)
#define ADB_RX_BUFFER_SIZE (ADB_MAX_PAYLOAD + sizeof(adb_message))
#define ADB_RX_CHUNK_SIZE 8192U
#define ADB_TX_BUFFER_SIZE 65536U
#define ADB_SHELL_OUTPUT_SIZE 32768U
#define ADB_TX_QUEUE_DEPTH 16U
#define ADB_DELAYED_ACK_INITIAL (4U * ADB_MAX_PAYLOAD)
#define ADB_DELAYED_ACK_HOST_INITIAL (32U * ADB_MAX_PAYLOAD)
#define ADB_DELAYED_RX_GLOBAL_SIZE (32U * ADB_MAX_PAYLOAD)
#define ADB_DELAYED_RX_MIN_WINDOW (256U * 1024U)
#define ADB_DELAYED_RX_PACKET_COST 256U
#define ADB_MAX_SESSIONS 32U
#define ADB_DESTINATION_SIZE ADB_MAX_PAYLOAD
#define ADB_AUTH_TOKEN_SIZE 20U
#define ADB_RSA_KEY_SIZE 524U
#define ADB_RSA_SIGNATURE_SIZE 256U
#define ADB_AUTH_SIGNATURE_MAX 16U
#define ADB_AUTH_TIMEOUT_MS 60000U
#define ADB_RX_RECOVERY_LIMIT 8U
#define ADB_MAX_REVERSE_RULES 16U
#define ADB_MAX_REVERSE_CONNECTIONS 8U
#define ADB_SOCKET_NAME_SIZE (UNIX_PATH_MAX - 1U)
#define ADB_REVERSE_SPEC_SIZE 128U
#define ADB_WORKER_JOIN_MS 5000U
/* Within the join time of the worker that runs it. */
#define ADB_UNROOT_MS (ADB_WORKER_JOIN_MS / 2U)
#define ADB_ROOT_CGROUP "adb-root"
#define ADB_LOCAL_ABSTRACT "localabstract:"
#define ADB_LOCAL_FILESYSTEM "localfilesystem:"
#define ADB_LOCAL_RESERVED "localreserved:"

/* A failure leaves the task untouched; callers must discard it. */
enum adb_shell_identity_failure {
	ADB_SHELL_IDENTITY_FAIL_NONE,
	ADB_SHELL_IDENTITY_FAIL_SETGROUPS,
	ADB_SHELL_IDENTITY_FAIL_SETGID,
	ADB_SHELL_IDENTITY_FAIL_SETUID,
	ADB_SHELL_IDENTITY_FAIL_CAPABILITIES,
	ADB_SHELL_IDENTITY_FAIL_NO_NEW_PRIVS,
};

struct adb_shell_credentials {
	uid_t uid, euid, suid;
	gid_t gid, egid, sgid;
	uint32_t ngroups;
	gid_t groups[TASK_NGROUPS];
	uint64_t cap_permitted;
	uint64_t cap_effective;
	uint64_t cap_inheritable;
	uint64_t cap_bounding;
	uint64_t cap_ambient;
	bool keep_caps;
	uint32_t securebits;
	bool no_new_privs;
};

static inline bool adb_shell_credentials_valid(
	const struct adb_shell_credentials *c)
{
	if (!c || c->uid != ADB_SHELL_UID || c->euid != ADB_SHELL_UID ||
	    c->suid != ADB_SHELL_UID || c->gid != ADB_SHELL_GID ||
	    c->egid != ADB_SHELL_GID || c->sgid != ADB_SHELL_GID ||
	    c->ngroups || c->cap_permitted || c->cap_effective ||
	    c->cap_inheritable || c->cap_bounding || c->cap_ambient ||
	    c->keep_caps || c->securebits || !c->no_new_privs)
		return false;
	for (size_t i = 0; i < ARRAY_SIZE(c->groups); i++)
		if (c->groups[i])
			return false;
	return true;
}

static inline bool adb_shell_identity_valid(const task *t)
{
	struct adb_shell_credentials c;

	if (!t)
		return false;
	c.uid = t->uid;
	c.euid = t->euid;
	c.suid = t->suid;
	c.gid = t->gid;
	c.egid = t->egid;
	c.sgid = t->sgid;
	c.ngroups = t->ngroups;
	memcpy(c.groups, t->groups, sizeof(c.groups));
	c.cap_permitted = t->cap_permitted;
	c.cap_effective = t->cap_effective;
	c.cap_inheritable = t->cap_inheritable;
	c.cap_bounding = t->cap_bounding;
	c.cap_ambient = t->cap_ambient;
	c.keep_caps = t->keep_caps;
	c.securebits = t->securebits;
	c.no_new_privs = t->no_new_privs;
	return adb_shell_credentials_valid(&c);
}

static inline int adb_set_shell_identity_with_failure(
	task *t, enum adb_shell_identity_failure failure)
{
	struct adb_shell_credentials c = { 0 };

	if (!t)
		return EINVAL;
	if (failure < ADB_SHELL_IDENTITY_FAIL_NONE ||
	    failure > ADB_SHELL_IDENTITY_FAIL_NO_NEW_PRIVS)
		return EINVAL;
	if (failure == ADB_SHELL_IDENTITY_FAIL_SETGROUPS)
		return EIO;
	c.ngroups = 0;
	memzero(c.groups, sizeof(c.groups));
	if (failure == ADB_SHELL_IDENTITY_FAIL_SETGID)
		return EIO;
	c.gid = c.egid = c.sgid = ADB_SHELL_GID;
	if (failure == ADB_SHELL_IDENTITY_FAIL_SETUID)
		return EIO;
	c.uid = c.euid = c.suid = ADB_SHELL_UID;
	if (failure == ADB_SHELL_IDENTITY_FAIL_CAPABILITIES)
		return EIO;
	c.cap_permitted = c.cap_effective = c.cap_inheritable = 0;
	c.cap_bounding = c.cap_ambient = 0;
	c.keep_caps = false;
	c.securebits = 0;
	if (failure == ADB_SHELL_IDENTITY_FAIL_NO_NEW_PRIVS)
		return EIO;
	c.no_new_privs = true;
	if (!adb_shell_credentials_valid(&c))
		return EINVAL;

	/* TASK_NEW is not visible to the scheduler; publish all fields together. */
	sched_lock_acquire();
	if (t->state != TASK_NEW) {
		sched_lock_release();
		return EBUSY;
	}
	t->uid = c.uid;
	t->euid = c.euid;
	t->suid = c.suid;
	t->gid = c.gid;
	t->egid = c.egid;
	t->sgid = c.sgid;
	t->ngroups = c.ngroups;
	memcpy(t->groups, c.groups, sizeof(t->groups));
	t->cap_permitted = c.cap_permitted;
	t->cap_effective = c.cap_effective;
	t->cap_inheritable = c.cap_inheritable;
	t->cap_bounding = c.cap_bounding;
	t->cap_ambient = c.cap_ambient;
	t->keep_caps = c.keep_caps;
	t->securebits = c.securebits;
	t->no_new_privs = c.no_new_privs;
	sched_lock_release();
	return 0;
}

/* Apply before starting the service worker or its userspace child. */
static inline int adb_set_shell_identity(task *t)
{
	return adb_set_shell_identity_with_failure(t,
		ADB_SHELL_IDENTITY_FAIL_NONE);
}

/*
 * The shell after adb root is a root shell and so belongs to admin; the
 * ordinary shell keeps the identity above and no role. Apply before start.
 */
static inline int adb_shell_apply_role(task *t, bool root)
{
	if (!t)
		return EINVAL;
	if (!root)
		return t->aux_role == AUX_ROLE_NONE ? 0 : EPERM;
	if (t->uid || t->euid || t->suid)
		return EPERM;
	task_aux_role_install(t, AUX_ROLE_ADMIN, NULL, false);
	/* An image still to be executed gets it too, and keeps it for its execs. */
	t->aux_role_pending = AUX_ROLE_ADMIN;
	return 0;
}

#define ADB_COMMAND_SYNC 0x434e5953U
#define ADB_COMMAND_CNXN 0x4e584e43U
#define ADB_COMMAND_OPEN 0x4e45504fU
#define ADB_COMMAND_OKAY 0x59414b4fU
#define ADB_COMMAND_CLSE 0x45534c43U
#define ADB_COMMAND_WRTE 0x45545257U
#define ADB_COMMAND_AUTH 0x48545541U
#define ADB_PROTOCOL_VERSION 0x01000001U
#define ADB_AUTH_TOKEN 1U
#define ADB_AUTH_SIGNATURE 2U
#define ADB_AUTH_RSAPUBLICKEY 3U

struct adb_message {
	uint32_t command;
	uint32_t arg0;
	uint32_t arg1;
	uint32_t data_length;
	uint32_t data_checksum;
	uint32_t magic;
} cdecl_attr_packed;
typedef struct adb_message adb_message;

struct adb_tx_frame {
	adb_message message;
	size_t payload_length;
	uint8_t *payload;
	uint8_t small[256];
};
typedef struct adb_tx_frame adb_tx_frame;

struct adb_state;
struct adb_rx_packet {
	struct adb_rx_packet *next;
	size_t offset;
	size_t length;
	size_t accounted;
	uint8_t data[];
};
typedef struct adb_rx_packet adb_rx_packet;

struct adb_reverse_rule {
	struct adb_state *state;
	struct file *listener;
	struct file *shutdown_event;
	task *worker;
	char device[ADB_REVERSE_SPEC_SIZE];
	char host[ADB_REVERSE_SPEC_SIZE];
	unsigned int connections;
	bool active;
#ifdef CONFIG_SELFTEST
	unsigned int accept_attempts;
#endif
};

struct adb_session {
	struct adb_state *state;
	task *worker;
	uint32_t local_id;
	uint32_t remote_id;
	size_t received;
	size_t consumed;
	uint8_t *input;
	char *destination;
	bool active;
	bool stopped;
	bool stopped_by_unroot;
	bool close_requested;
	bool close_sent;
	bool finished;
	bool waiting_ack;
	bool delayed_ack;
	int64_t tx_credit;
	uint32_t tx_window;
	uint8_t *next_write;
	size_t next_length;
	uint32_t next_checksum;
	adb_rx_packet *rx_head;
	adb_rx_packet *rx_tail;
	size_t rx_used;
	size_t rx_credit_pending;
	size_t rx_allocated;
	uint32_t rx_window;
	bool opening;
	bool reserved;
	bool root;
	bool input_closed;
	unsigned int late_writes_dropped;
};
typedef struct adb_session adb_session;

typedef enum adb_tx_stage {
	ADB_TX_HEADER,
	ADB_TX_PAYLOAD,
} adb_tx_stage;

/* The offered public key may match any earlier signature. */
struct adb_auth_attempt {
	uint8_t token[ADB_AUTH_TOKEN_SIZE];
	uint8_t signature[ADB_RSA_SIGNATURE_SIZE];
};

struct adb_state {
	usb_function *function;
	usb_request *out_request;
	usb_request *out_tail;
	uint8_t *tail_buffer;
	unsigned out_inflight;
	bool out_split;
	usb_request *in_request;
	usb_endpoint_descriptor out_descriptor;
	usb_endpoint_descriptor in_descriptor;
	spinlock tx_lock;
	mutex rx_lock;
	wait_queue changed;
	completion rx_ready;
	task *daemon;
	void (*tx_notify)(struct adb_state *state);
	adb_tx_frame tx_frames[ADB_TX_QUEUE_DEPTH];
	adb_session sessions[ADB_MAX_SESSIONS];
	adb_message rx_message;
	uint8_t *rx_buffer;
	uint8_t token[ADB_AUTH_TOKEN_SIZE];
	struct adb_auth_attempt auth_attempts[ADB_AUTH_SIGNATURE_MAX];
	unsigned int auth_attempt_count;
	char auth_key[1025];
	char auth_path[64];
	uint64_t auth_id;
	uint64_t auth_deadline;
	delayed_work auth_timeout;
	mutex reverse_lock;
	mutex reverse_control;
	struct adb_reverse_rule reverse_rules[ADB_MAX_REVERSE_RULES];
	unsigned int reverse_connections;
	bool auth_allow;
	bool auth_offered;
	ipcbus_kchannel *auth_events;
	ipcbus_kmethod *auth_pending_method;
	ipcbus_kmethod *auth_authorize_method;
	unsigned int tx_head;
	unsigned int tx_count;
	size_t rx_received;
	size_t rx_expected;
	uint32_t next_local_id;
	uint32_t peer_version;
	uint32_t peer_payload;
	size_t delayed_rx_allocated;
	size_t delayed_rx_committed;
	bool delayed_ack;
	adb_tx_stage tx_stage;
	bool tx_active;
	bool configured;
	bool connected;
	bool challenge_pending;
	bool transport_error;
#if !defined(CONFIG_AUXINSTALL_ENFORCING) || defined(CONFIG_SELFTEST)
	bool no_auth;
#endif
#ifndef CONFIG_AUXINSTALL_ENFORCING
	bool root;
	/* Every transport, for unroot; under adb_states_lock in root.c. */
	struct adb_state *next;
#endif
	bool worker_timeout;
#ifdef CONFIG_SELFTEST
	unsigned int forward_count;
#endif
	/* After a protocol error only a CNXN header is accepted. */
	bool resync;
	/* The OUT request is owned by the controller until it completes. */
	bool out_pending;
	unsigned int out_traced;
	unsigned int in_traced;
	uint64_t out_completed_ms;
	uint64_t out_queued_ms;
	uint64_t out_completion_count;
	uint64_t out_request_latency_ms;
	uint64_t out_max_request_latency_ms;
	uint64_t rx_completion_count;
	uint64_t rx_request_latency_ms;
	uint64_t rx_max_request_latency_ms;
	uint64_t wake_latency_ms;
	uint64_t wake_max_latency_ms;
	uint64_t late_writes_dropped;
	bool queue_error;
	int rx_error;
#ifdef CONFIG_SELFTEST
	void (*delayed_rx_pause)(struct adb_state *state, adb_session *session);
#endif
	ipcbus_kproperty*counters_property;
};

/* Receive-path stalls longer than this are logged with their cause. */
#define ADB_STALL_MS 1000U
#define ADB_IO_TIMEOUT_MS 5000U
/* How long a program here may leave what a closed stream still has for it unread. */
#define ADB_DRAIN_STALL_MS 30000U
#ifdef CONFIG_SELFTEST
extern unsigned int adb_drain_stall_ms;
#endif
typedef struct adb_state adb_state;

static_assert(sizeof(adb_message) == 24, "ADB message size mismatch");

static inline uint64_t adb_request_latency_ms(uint64_t queued_at,
					      uint64_t completed_at)
{
	if (!queued_at || completed_at < queued_at)
		return 0;
	return completed_at - queued_at;
}

int adb_describe(usb_function *function, usb_speed speed, bool other_speed,
		 void *buffer, size_t capacity, size_t *length);
int adb_counters_publish(adb_state *state);
void adb_counters_destroy(adb_state *state);
void adb_tx_buffers_free(adb_state *state);
int adb_queue_message(adb_state *state, uint32_t command, uint32_t arg0,
		      uint32_t arg1, const void *payload,
		      size_t payload_length);
bool adb_destination_allowed(const char *name, size_t length);
int adb_protocol_receive(adb_state *state, const adb_message *message,
			 const void *payload, size_t payload_length);
void adb_protocol_reset(adb_state *state);
void adb_sessions_stop(adb_state *state);
/* The same with the transport's tx_lock held. */
extern bool adb_session_stopped_locked(const adb_session *session);
bool adb_session_stopped(adb_session *session);
bool adb_session_stopped_by_unroot(adb_session *session);
bool adb_session_close_requested(adb_session *session);
bool adb_session_input_pending(adb_session *session);
void adb_session_input_closed(adb_session *session);
int adb_stream_read(adb_session *session, void *data, size_t capacity,
		    size_t *used, bool wait);
int adb_stream_write(adb_session *session, const void *data, size_t length);
int adb_stream_submit(adb_session *session, const void *data, size_t length);
int adb_submit_wrte(adb_session *session, const void *data, size_t length);
/* The receive window a new stream may offer, zero when none is left; needs tx_lock. */
extern uint32_t adb_delayed_window_locked(adb_state *state);
int adb_send_prepared(adb_state *state, uint32_t command, uint32_t local,
		      uint32_t remote, const void *data, size_t length,
		      uint8_t *owned, uint32_t checksum);
int adb_stream_flush(adb_session *session);
int adb_service_worker(void *argument);
#ifndef CONFIG_AUXINSTALL_ENFORCING
/* A transport is known to unroot from before its first session until its last ended. */
extern void adb_state_register(adb_state *state);
extern void adb_state_unregister(adb_state *state);
extern int adb_account_service(adb_session *session, bool root);
extern void adb_root_session_ended(void);
/* Place an unstarted root child in the group unroot ends, see cgroup_task_fork_into(). */
extern int adb_root_group_join(task *child, cgroup_forked *seen);
/* Referenced, or NULL before the first root child. */
extern cgroup *adb_root_group_get(void);
#ifdef CONFIG_SELFTEST
/* Stand in for an adb root or adb unroot that does not finish; false when one runs. */
extern bool adb_root_test_hold(bool hold);
#endif
#endif
int adb_shell_service(adb_session *session);
typedef bool (*adb_shell_child_done_fn)(void *opaque);
/* Takes ownership of input; output and error remain with the caller. */
extern int adb_shell_transfer(adb_session *session, file *input, file *output,
		file *error, bool v2, bool pty, size_t output_limit,
		adb_shell_child_done_fn child_done, void *child_opaque);
/*
 * Sleep until child_done may have come true, or the session was stopped, with
 * unroot_only by unroot alone. The caller looks at both again.
 */
extern int adb_shell_wait_child(adb_session *session, bool unroot_only,
		adb_shell_child_done_fn child_done, void *child_opaque);
int adb_sync_service(adb_session *session);
int adb_forward_service(adb_session *session);
int adb_local_service(adb_session *session);
int adb_reverse_service(adb_session *session);
int adb_connect_stream(adb_session *session, struct file *stream,
		       const socket_address *address);
bool adb_worker_join(adb_state *state, task *worker, const char *name);
void adb_reverse_init(adb_state *state);
int adb_reverse_reset(adb_state *state);
int adb_forward_test_timeout_cleanup(void);
int adb_reverse_test_accept_error(adb_state *state);
int adb_reverse_test_idle_cpu(adb_state *state);
int adb_reverse_test_idle_wait(adb_state *state);
int adb_reverse_test_shutdown_event(adb_state *state);
int adb_reverse_test_spec_limits(adb_state *state);
int adb_reverse_test_setup_cleanup(adb_state *state);
extern int adb_reverse_test_delayed_session(adb_state *state);
int adb_bridge_stream(adb_session *session, struct file *stream);
int adb_auth_challenge(adb_state *state);
int adb_auth_init(adb_state *state);
void adb_auth_destroy(adb_state *state);
void adb_auth_reset(adb_state *state);
void adb_auth_cancel(adb_state *state);
int adb_auth_offer(adb_state *state, const void *payload, size_t length);
bool adb_auth_take(adb_state *state);
int adb_protocol_authorized(adb_state *state);
void adb_session_stop(adb_session *session);
bool adb_auth_verify(const uint8_t *token, const void *signature,
		     size_t length);
bool adb_rsa_verify(const uint8_t *key, const uint8_t *signature,
		    const uint8_t *token);
#endif
