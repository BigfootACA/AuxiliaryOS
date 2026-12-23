// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include <kernel/task/cgroup.h>
#include <kernel/task/wait-event.h>
#include "../../../drivers/usb/gadget/adb/adb.h"
#include "usb-selftest-private.h"

#define KEEP_CGROUP "adb-unroot-keep"
#define QUIET "</dev/null >/dev/null 2>&1"
#define UNROOT_STARTS 32U

static bool check_value(bool value, const char *what)
{
	check(value, what);
	return value;
}

struct adb_unroot_transport {
	adb_state state;
	uint32_t remote, account;
	char reply[128];
	unsigned int ready;
};

/* Send what is queued: keep account replies, count "ready", acknowledge all. */
static void adb_unroot_notify(adb_state *state)
{
	struct adb_unroot_transport *t =
		container_of(state, struct adb_unroot_transport, state);

	for (;;) {
		uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
		adb_tx_frame *frame = &state->tx_frames[state->tx_head];
		adb_message message = frame->message;

		if (!state->tx_count) {
			state->tx_active = false;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			return;
		}
		if (usb_get_le32(&message.command) == ADB_COMMAND_WRTE) {
			if (usb_get_le32(&message.arg1) == t->account) {
				size_t length = MIN(frame->payload_length,
						    sizeof(t->reply) - 1);

				memcpy(t->reply, frame->payload, length);
				t->reply[length] = 0;
			} else if (frame->payload_length >= 5 &&
				   !memcmp(frame->payload, "ready", 5)) {
				t->ready++;
			}
		}
		state->tx_head = (state->tx_head + 1) % ADB_TX_QUEUE_DEPTH;
		state->tx_count--;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		if (usb_get_le32(&message.command) == ADB_COMMAND_WRTE) {
			adb_message ack = {
				.command = usb_cpu_to_le32(ADB_COMMAND_OKAY),
				.arg0 = message.arg1,
				.arg1 = message.arg0,
			};

			(void)adb_protocol_receive(state, &ack, NULL, 0);
		}
	}
}

static struct adb_unroot_transport *adb_unroot_transport_new(void)
{
	struct adb_unroot_transport *t = zalloc(sizeof(*t));

	if (!t)
		return NULL;
	spinlock_init(&t->state.tx_lock);
	adb_reverse_init(&t->state);
	t->state.changed = (wait_queue)wait_queue_initiator("adbd-unroot-test");
	t->state.tx_notify = adb_unroot_notify;
	t->state.configured = t->state.connected = true;
	t->state.peer_version = ADB_PROTOCOL_VERSION;
	t->state.peer_payload = 4096;
	t->state.next_local_id = 1;
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++)
		t->state.sessions[i].state = &t->state;
	adb_state_register(&t->state);
	return t;
}

static void adb_unroot_transport_free(struct adb_unroot_transport *t)
{
	if (!t)
		return;
	adb_sessions_stop(&t->state);
	if (__atomic_load_n(&t->state.worker_timeout, __ATOMIC_ACQUIRE))
		return;
	adb_state_unregister(&t->state);
	adb_tx_buffers_free(&t->state);
	free(t);
}

static adb_session *adb_unroot_open(struct adb_unroot_transport *t, const char *name)
{
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_OPEN),
		.arg0 = usb_cpu_to_le32(++t->remote),
	};

	if (adb_protocol_receive(&t->state, &message, name, strlen(name) + 1))
		return NULL;
	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *s = &t->state.sessions[i];

		if (s->active && s->remote_id == t->remote)
			return s;
	}
	return NULL;
}

/* Wait until s ends by itself. */
static bool adb_unroot_join(adb_session *s)
{
	if (!s || !adb_worker_join(s->state, s->worker, "adbd-unroot-test"))
		return false;
	s->worker = NULL;
	return true;
}

static adb_session *adb_unroot_account_start(struct adb_unroot_transport *t, const char *name)
{
	t->reply[0] = 0;
	t->account = t->remote + 1;
	return adb_unroot_open(t, name);
}

static bool adb_unroot_account(struct adb_unroot_transport *t, const char *name, const char *reply)
{
	return adb_unroot_join(adb_unroot_account_start(t, name)) &&
	       !strncmp(t->reply, reply, strlen(reply));
}

/* Open a program that says "ready", and wait until it has. */
static adb_session *adb_unroot_run(struct adb_unroot_transport *t, const char *name)
{
	unsigned int before = t->ready;
	adb_session *s = adb_unroot_open(t, name);

	if (!s || wait_event_timeout(&t->state.changed,
				     __atomic_load_n(&t->ready, __ATOMIC_ACQUIRE) != before,
				     ADB_WORKER_JOIN_MS))
		return NULL;
	return s;
}

static bool adb_unroot_ended(const adb_session *s)
{
	return s && s->stopped_by_unroot && s->finished;
}

/* With its group's name taken, adbd cannot track a root program: it must not run. */
static void adb_test_root_untracked(struct adb_unroot_transport *t)
{
	cgroup *cg = adb_root_group_get(), *taken = NULL;
	unsigned int ready = t->ready;

	if (cg)
		check(!cgroup_rmdir(cg, NULL), "remove the empty adb root group");
	cgroup_put(cg);
	if (!check_value(!cgroup_mkdir(&cgroup_root, ADB_ROOT_CGROUP, &taken, NULL),
			 "take the name of the adb root group"))
		return;
	check(adb_unroot_join(adb_unroot_open(t, "exec:echo ready")) && t->ready == ready,
	      "refuse a root program that cannot join the adb root group");
	check(!cgroup_rmdir(taken, NULL), "give the name of the adb root group back");
	cgroup_put(taken);
	check(adb_unroot_join(adb_unroot_open(t, "exec:echo ready")) && t->ready == ready + 1,
	      "run a root program once it can join the adb root group");
}

/* A root session that does not end keeps unroot from claiming success. */
static void adb_test_unroot_timeout(struct adb_unroot_transport *a, struct adb_unroot_transport *b)
{
	adb_session *stuck = &b->state.sessions[ADB_MAX_SESSIONS - 1], *unroot, *root;
	bool stopped;

	stuck->root = stuck->active = true;
	unroot = adb_unroot_account_start(a, "unroot:");
	stopped = !wait_event_timeout(&b->state.changed, adb_session_stopped_by_unroot(stuck),
				      ADB_WORKER_JOIN_MS);
	root = adb_unroot_account_start(b, "root:");
	check(stopped && adb_unroot_join(unroot) && !strncmp(a->reply, "adb unroot failed: ", 19),
	      "report an unroot that times out as failed");
	check(adb_unroot_join(root) && !strncmp(b->reply, "adb root failed: ", 17) && !b->state.root,
	      "an adb root requested during an unroot does not take effect after it");
	stuck->root = stuck->active = false;
	stuck->stopped_by_unroot = false;
	check(adb_unroot_account(a, "unroot:", "adbd is running as shell\n"),
	      "unroot succeeds once the last root session ended");
}

/* Unroot fails while another request is stuck, but still leaves root mode. */
static void adb_test_unroot_busy(struct adb_unroot_transport *a, struct adb_unroot_transport *b)
{
	adb_session *live, *after;
	bool held;

	check(adb_unroot_account(b, "root:", "adbd is running as root\n") && b->state.root,
	      "adb root before an unroot that cannot run");
	live = adb_unroot_run(b, "exec:echo ready; exec sleep 300");
	check(live && live->root, "start a root program before an unroot that cannot run");
	held = adb_root_test_hold(true);
	check(held && adb_unroot_account(a, "unroot:", "adb unroot failed: "),
	      "report an unroot that cannot run as failed");
	check(!a->state.root && !b->state.root && live && adb_session_stopped_by_unroot(live),
	      "an unroot that cannot run still leaves root mode on every transport");
	after = adb_unroot_run(b, "exec:echo ready");
	check(after && !after->root, "a session after a failed unroot uses the shell account");
	if (held)
		(void)adb_root_test_hold(false);
	check(adb_unroot_account(a, "unroot:", "adbd is running as shell\n"),
	      "unroot succeeds once the other request ended");
}

/* Unroot right after a program starts, which may still be loading its image. */
static void adb_test_unroot_starting(struct adb_unroot_transport *a, struct adb_unroot_transport *b)
{
	bool ok = true;

	for (unsigned int i = 0; i < UNROOT_STARTS && ok; i++) {
		cgroup *cg;
		adb_session *s;

		ok = adb_unroot_account(b, "root:", "adbd is running as root\n");
		s = adb_unroot_open(b, "exec:setsid sleep 300 " QUIET " & setsid sleep 300 " QUIET " &");
		/* A little later each time, to meet the start at different points. */
		if (i % 4)
			task_msleep(i % 4);
		ok = ok && adb_unroot_account(a, "unroot:", "adbd is running as shell\n");
		cg = adb_root_group_get();
		ok = ok && (!cg || !cgroup_wait_empty(cg, 1));
		cgroup_put(cg);
		ok = adb_unroot_join(s) && ok;
	}
	check(ok, "unroot ends programs that have only just started");
}

void test_usb_adb_unroot(void)
{
	struct adb_unroot_transport *a = adb_unroot_transport_new();
	struct adb_unroot_transport *b = adb_unroot_transport_new();
	struct adb_unroot_transport *open = adb_unroot_transport_new();
	adb_session *shell, *live, *forks, *sync, *after;
	cgroup *cg = NULL, *keep = NULL;

	if (!check_value(a && b && open, "allocate ADB unroot transports"))
		goto done;
	open->state.no_auth = true;
	shell = adb_unroot_run(b, "exec:echo ready; exec sleep 300");
	check(shell && !shell->root, "start a shell session before adb root");
	check(adb_unroot_account(a, "root:", "adbd is running as root\n") && a->state.root &&
	      !b->state.root, "adb root applies to its own transport");
	check(adb_unroot_account(b, "root:", "adbd is running as root\n") && b->state.root,
	      "adb root applies to a second transport");
	check(adb_unroot_account(open, "root:", "adb root requires an authenticated transport\n") &&
	      adb_unroot_account(open, "unroot:", "adb unroot requires an authenticated transport\n") &&
	      a->state.root && b->state.root,
	      "an unauthenticated transport changes no root mode");
	adb_test_root_untracked(b);

	check(adb_unroot_join(adb_unroot_open(b, "exec:sleep 300 " QUIET " & setsid sleep 300 " QUIET " &")) &&
	      (cg = adb_root_group_get()) && cgroup_wait_empty(cg, 1) == ETIMEDOUT,
	      "root background programs outlive their stream in the adb root group");
	live = adb_unroot_run(b, "exec:setsid sleep 300 & echo ready; sleep 300");
	forks = adb_unroot_run(b, "exec:(while :; do /bin/sh -c :; done) & echo ready; wait");
	check(live && live->root && forks && forks->root, "start root programs that fork");
	check(adb_unroot_join(adb_unroot_run(b, "exec:g=/sys/fs/cgroup/" ADB_ROOT_CGROUP "/below; "
		"mkdir -p $g && echo $$ >$g/cgroup.procs && echo ready; sleep 300 " QUIET " &")),
	      "move a root program to a group below the adb root group");
	check(!cgroup_mkdir(&cgroup_root, KEEP_CGROUP, &keep, NULL) &&
	      adb_unroot_join(adb_unroot_run(b, "exec:echo $$ >/sys/fs/cgroup/" KEEP_CGROUP
		"/cgroup.procs && echo ready; sleep 300 " QUIET " &")),
	      "move a root program to a group elsewhere, as a service manager does");
	sync = adb_unroot_open(b, "sync:");
	check(sync && sync->root, "open a root sync stream");

	check(adb_unroot_account(a, "unroot:", "adbd is running as shell\n") &&
	      !a->state.root && !b->state.root,
	      "unroot leaves root mode on every transport");
	check(cg && !cgroup_wait_empty(cg, 1),
	      "unroot ends root programs in the background, in new sessions and in groups below");
	check(adb_unroot_ended(live) && adb_unroot_ended(forks) && adb_unroot_ended(sync),
	      "unroot ends the root streams of another transport before it replies");
	check(shell && !adb_session_stopped(shell) && !shell->finished,
	      "unroot leaves a shell session alone");
	check(keep && cgroup_wait_empty(keep, 1) == ETIMEDOUT,
	      "unroot leaves a program in a group elsewhere alone");
	after = adb_unroot_run(b, "exec:echo ready; exec sleep 300");
	check(after && !after->root, "a session after unroot uses the shell account");
	adb_test_unroot_timeout(a, b);
	adb_test_unroot_busy(a, b);
	adb_test_unroot_starting(a, b);
done:
	if (keep) {
		check(!cgroup_kill(keep, NULL) && !cgroup_wait_empty(keep, ADB_WORKER_JOIN_MS) &&
		      !cgroup_rmdir(keep, NULL), "clean up the group elsewhere");
		cgroup_put(keep);
	}
	cgroup_put(cg);
	adb_unroot_transport_free(a);
	adb_unroot_transport_free(b);
	adb_unroot_transport_free(open);
}
