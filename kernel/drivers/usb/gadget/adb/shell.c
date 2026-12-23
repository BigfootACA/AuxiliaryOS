// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/pipe.h>
#include <kernel/security/mac.h>
#include <kernel/task/exec.h>
#include <kernel/task/poll.h>
#include <kernel/task/signal.h>
#include <kernel/task/wait-event.h>
#include <kernel/tty/tty.h>
#include "adb.h"

#define ADB_SHELL_GUARD_PATH "/bin/adb-shell-guard"

static int adb_shell_output(adb_session *s, bool v2, uint8_t channel,
			    uint8_t *buffer, size_t length)
{
	uint32_t wire = usb_cpu_to_le32(length);

	if (!v2)
		return adb_stream_submit(s, buffer + 5, length);
	buffer[0] = channel;
	memcpy(buffer + 1, &wire, sizeof(wire));
	return adb_stream_submit(s, buffer, length + 5);
}

static bool adb_shell_child_exited(void *opaque)
{
	bool exited;
	task *child=opaque;

	if (!child)
		return true;
	sched_lock_acquire();
	exited = child->state == TASK_ZOMBIE || child->state == TASK_DEAD;
	sched_lock_release();
	return exited;
}

/* It takes no signal while its image loads, and may end before it ever does. */
static bool adb_shell_child_killable(task *child)
{
	return __atomic_load_n(&child->signals, __ATOMIC_ACQUIRE) ||
	       adb_shell_child_exited(child);
}

int adb_shell_service(adb_session *s)
{
	char *command = strchr(s->destination, ':');
	char *target_argv[] = { "/bin/sh", "-c", NULL, NULL };
	char *guard_argv[] = { ADB_SHELL_GUARD_PATH, NULL, NULL, NULL,
				       NULL, NULL };
	char *const *child_argv = target_argv;
	const char *path = "/bin/sh";
	bool reboot = false;
	char *envp[] = { "PATH=/bin:/sbin:/usr/bin:/usr/sbin", "HOME=/",
			 "TERM=xterm", NULL };
	file *input = NULL, *output = NULL, *error = NULL;
	file *child_in = NULL, *child_out = NULL, *child_err = NULL;
	task *child = NULL;
	cgroup_forked forked = { 0 };
	uint8_t *out = NULL;
	size_t output_limit;
	bool v2 = false, pty;
	int r = ENOTSUP, code = 1;
	bool joined = false;
	size_t capacity = MAX((size_t)PAGE_SIZE, (size_t)s->state->peer_payload);

	if (!command)
		return ENOTSUP;
	if (!strncmp(s->destination, "shell", 5) &&
	    (s->destination[5] == ':' || s->destination[5] == ',')) {
		char options[128];
		size_t length = command - s->destination - 5;
		char *save = NULL, *option;

		if (length >= sizeof(options))
			return E2BIG;
		memcpy(options, s->destination + 5, length);
		options[length] = 0;
		pty = !command[1];
		for (option = strtok_r(options, ",", &save); option;
		     option = strtok_r(NULL, ",", &save)) {
			if (!strcmp(option, "v2"))
				v2 = true;
			else if (!strcmp(option, "pty"))
				pty = true;
			else if (!strcmp(option, "raw"))
				pty = false;
			else if (strncmp(option, "TERM=", 5))
				return ENOTSUP;
		}
	} else if (!strncmp(s->destination, "exec:", 5)) {
		pty = false;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	} else if (!strncmp(s->destination, "reboot:", 7)) {
		/* The target goes to reboot(8) as one argument, never through a shell. */
		pty = false;
		reboot = true;
		path = "/usr/bin/reboot";
#endif
	} else {
		return ENOTSUP;
	}
	command++;
	if (reboot) {
		log_notice("ADB reboot request for %s",
			   *command ? command : "default");
		target_argv[0] = "reboot";
		target_argv[1] = *command ? command : NULL;
	} else if (*command)
		target_argv[2] = command;
	else
		target_argv[1] = NULL;
	if (!reboot && !s->root) {
		guard_argv[1] = (char *)path;
		for (size_t i = 0; i < ARRAY_SIZE(target_argv); i++) {
			guard_argv[i + 2] = target_argv[i];
			if (!target_argv[i])
				break;
		}
		child_argv = guard_argv;
		path = ADB_SHELL_GUARD_PATH;
	}
	out = malloc(capacity + 5);
	if (!out) {
		r = ENOMEM;
		goto done;
	}
	if (pty) {
		output_limit = ADB_SHELL_OUTPUT_SIZE;
		r = pty_open_pair(&input, &child_in, false);
		if (r)
			goto done;
		output = file_ref(input);
		child_out = file_ref(child_in);
		child_err = file_ref(child_in);
	} else {
		output_limit = 2048;
		r = pipe_create(&child_in, &input, FILE_NONBLOCK);
		if (r)
			goto done;
		child_in->flags &= ~FILE_NONBLOCK;
		r = pipe_create_sized(&output, &child_out, FILE_NONBLOCK, capacity);
		if (r)
			goto done;
		child_out->flags &= ~FILE_NONBLOCK;
		if (v2) {
			r = pipe_create_sized(&error, &child_err, FILE_NONBLOCK, capacity);
			if (r)
				goto done;
			child_err->flags &= ~FILE_NONBLOCK;
		} else {
			child_err = file_ref(child_out);
		}
	}
	child = user_task_create_args("adb-shell", path, child_argv, envp);
	if (!child) {
		r = errno ?: ENOMEM;
		goto done;
	}
	if (!reboot && !s->root) {
		r = adb_set_shell_identity(child);
		if (!r && !adb_shell_identity_valid(child))
			r = EPERM;
		if (r) {
			(void)user_task_discard(child);
			child = NULL;
			goto done;
		}
	}
	if (!reboot) {
		r = adb_shell_apply_role(child, s->root);
		if (r) {
			(void)user_task_discard(child);
			child = NULL;
			goto done;
		}
	}
	r = reboot ? 0 : mac_task_set_new_exec(child, "system_u:system_r:adb_shell_t:s0");
	if (!r)
		r = user_task_set_stdio(child, child_in, child_out, child_err);
	if (!r && child->sid != child->pid)
		r = task_set_sid(child);
	if (!r && pty)
		r = pty_bind_session(child_in, child->sid, child->pgid);
#ifndef CONFIG_AUXINSTALL_ENFORCING
	if (!r && s->root)
		r = adb_root_group_join(child, &forked);
	/* Only once in the group: an unroot from here on reaches the child. */
	if (!r && adb_session_stopped_by_unroot(s))
		r = ESHUTDOWN;
#endif
	if (!r)
		r = task_start(child);
	if (!r && forked.cg)
		cgroup_task_started(child, NULL, &forked);
	if (r) {
		cgroup_forked_release(&forked);
		(void)user_task_discard(child);
		child = NULL;
		goto done;
	}
	file_unref(child_in);
	file_unref(child_out);
	file_unref(child_err);
	child_in = child_out = child_err = NULL;
	r=adb_shell_transfer(s,input,output,error,v2,pty,output_limit,
		adb_shell_child_exited,child);
	input=NULL;
	/* Only unroot cancels a root reboot after it reaches userspace. */
	if(r==ESHUTDOWN&&adb_session_stopped(s)&&reboot&&
		!adb_session_stopped_by_unroot(s))r=0;
	while (child && !r) {
		if (adb_shell_child_exited(child))
			break;
		if (adb_session_stopped(s) &&
		    (!reboot || adb_session_stopped_by_unroot(s)))
			r = ESHUTDOWN;
		else
			r = adb_shell_wait_child(s, reboot, adb_shell_child_exited, child);
		if (r == EINTR)
			r = 0;
	}
done:
	file_unref(input);
	file_unref(output);
	file_unref(error);
	file_unref(child_in);
	file_unref(child_out);
	file_unref(child_err);
	if (child) {
		if (r) {
			(void)wait_event_uninterruptible(&task_child_wait,
				adb_shell_child_killable(child));
			(void)signal_send_pgrp(child->pgid, SIGKILL);
			(void)signal_send(child, SIGKILL, SI_KERNEL, 0);
		}
		joined = !task_join(child, &code);
	}
	if (reboot && r)
		log_error("ADB reboot request failed: %s", strerror(r));
	else if (reboot && joined && code)
		log_error("ADB reboot request failed with status %d", code);
	if (v2 && !r && !adb_session_close_requested(s)) {
		out[5] = code;
		r = adb_shell_output(s, true, 3, out, 1);
	}
	if (!r)
		r = adb_stream_flush(s);
	free(out);
	return r;
}
