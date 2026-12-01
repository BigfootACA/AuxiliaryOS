// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/pipe.h>
#include <kernel/task/exec.h>
#include <kernel/task/poll.h>
#include <kernel/task/signal.h>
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

static int adb_shell_wait(adb_session *s, file *out, file *err, file *in,
			  bool receive)
{
	wait_queue *queues[12];
	uint64_t generations[ARRAY_SIZE(queues)];
	wait_queue_entry entries[ARRAY_SIZE(queues)];
	poll_table table = { .queues = queues, .generations = generations,
			     .capacity = ARRAY_SIZE(queues) };
	adb_state *state = s->state;
	uintn_t flags;
	bool ready;
	int r;

	poll_wait_ref(&state->changed, &table, NULL, NULL, NULL, false);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	ready = s->stopped || !state->configured || state->transport_error ||
		(receive && s->consumed < s->received);
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (out)
		ready |= !!(file_poll(out, &table) & (POLLIN | POLLHUP | POLLERR));
	if (err)
		ready |= !!(file_poll(err, &table) & (POLLIN | POLLHUP | POLLERR));
	if (in)
		ready |= !!(file_poll(in, &table) & (POLLOUT | POLLHUP | POLLERR));
	if (ready || table.error)
		return table.error;
	r = wait_queue_prepare_many(entries, queues, table.count, 0, false);
	if (r)
		return r;
	if (poll_table_sources_changed(&table)) {
		wait_queue_cancel_prepared();
		return 0;
	}
	return wait_queue_sleep_prepared();
}

static bool adb_shell_child_exited(task *child)
{
	bool exited;

	if (!child)
		return true;
	sched_lock_acquire();
	exited = child->state == TASK_ZOMBIE || child->state == TASK_DEAD;
	sched_lock_release();
	return exited;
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
	uint8_t *in = NULL, *out = NULL, header[5];
	size_t pending = 0, position = 0, header_used = 0, remaining = 0, used,
	       got, output_limit;
	char window[64];
	size_t window_used = 0;
	bool v2 = false, pty, stdout_done = false, stderr_done = false;
	bool child_exited = false, output_quiet_after_exit = false;
	uint8_t channel = 0;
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
	in = malloc(ADB_TX_BUFFER_SIZE);
	out = malloc(capacity + 5);
	if (!in || !out) {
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
			r = pipe_create(&error, &child_err, FILE_NONBLOCK);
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
	r = user_task_set_stdio(child, child_in, child_out, child_err);
	if (!r && child->sid != child->pid)
		r = task_set_sid(child);
	if (!r && pty)
		r = pty_bind_session(child_in, child->sid, child->pgid);
	if (!r)
		r = task_start(child);
	if (r) {
		(void)user_task_discard(child);
		child = NULL;
		goto done;
	}
	file_unref(child_in);
	file_unref(child_out);
	file_unref(child_err);
	child_in = child_out = child_err = NULL;
	stderr_done = !error;
	while (!adb_session_stopped(s) &&
	       (!(stdout_done && stderr_done) ||
		(child && !adb_shell_child_exited(child)) ||
		(input && (pending || adb_session_input_pending(s))))) {
		bool closing = adb_session_close_requested(s);
		bool progress = false;

		r = 0;

		if (!pending && input) {
			if (v2 && !remaining) {
				r = adb_stream_read(s, header + header_used,
						    5 - header_used, &got,
						    false);
				if (!r) {
					header_used += got;
					progress = true;
				}
				if (header_used == 5) {
					channel = header[0];
					remaining = usb_get_le32(header + 1);
					header_used = 0;
					if ((channel != 0 && channel != 4 &&
					     channel != 5) ||
					    remaining > 65536 ||
					    (channel == 4 && remaining)) {
						r = EPROTO;
						goto done;
					}
					if (channel == 4) {
						if (pty) {
							in[0] = 4;
							pending = 1;
							position = 0;
						} else {
							file_unref(input);
							input = NULL;
							adb_session_input_closed(s);
						}
					}
				}
			}
			if (!pending && input && (!v2 || remaining)) {
				r = adb_stream_read(
					s, in,
					v2 ? MIN((size_t)ADB_TX_BUFFER_SIZE,
						 remaining) :
					     ADB_TX_BUFFER_SIZE,
					&got, false);
				if (!r) {
					pending = got;
					position = 0;
					progress = true;
					if (v2)
						remaining -= got;
				}
			}
		}
		if (pending && v2 && channel == 5) {
			if (pending >= sizeof(window) - window_used) {
				r = EPROTO;
				goto done;
			}
			memcpy(window + window_used, in + position, pending);
			window_used += pending;
			pending = 0;
			if (!remaining) {
				char *separator, *end;
				unsigned long rows, columns;

				window[window_used] = 0;
				rows = strtoul(window, &separator, 10);
				if (*separator == 'x') {
					columns = strtoul(separator + 1, &end,
							  10);
					if (pty && end != separator + 1 &&
					    rows <= UINT16_MAX &&
					    columns <= UINT16_MAX)
						(void)pty_set_window(
							input, rows, columns);
				}
				window_used = 0;
			}
		}
		if (pending && input) {
			r = file_write(input, in + position, pending, &used);
			if (r && r != EAGAIN && r != EINTR) {
				file_unref(input);
				input = NULL;
				pending = 0;
				adb_session_input_closed(s);
			} else if (!r) {
				position += used;
				pending -= used;
				progress |= used != 0;
			}
		}
		if (closing && input && !pending && !adb_session_input_pending(s)) {
			file_unref(input);
			input = NULL;
			adb_session_input_closed(s);
			progress = true;
		}
		for (unsigned int i = 0; i < 2; i++) {
			file *source = i ? error : output;
			bool *finished = i ? &stderr_done : &stdout_done;

			if (!source || *finished)
				continue;
			size_t limit = MIN(output_limit, capacity - (v2 ? 5 : 0));
			r = file_read(source, out + 5, limit, &got);
			if (!r && got) {
				while (got < limit) {
					size_t more = 0;
					r = file_read(source, out + 5 + got, limit - got, &more);
					if (r || !more)
						break;
					got += more;
				}
				if (r && r != EAGAIN && r != EINTR && !(pty && r == EIO))
					goto done;
				if (!closing && !adb_session_close_requested(s)) {
					r = adb_shell_output(s, v2, i ? 2 : 1, out,
						     got);
					if (r && !(r == ESHUTDOWN &&
						   adb_session_close_requested(s)))
						goto done;
					if (r == ESHUTDOWN && adb_session_close_requested(s)) {
						r = 0;
						closing = true;
					}
				}
				progress = true;
			} else if ((!r && !got) || (pty && r == EIO)) {
				*finished = true;
			} else if (r != EAGAIN && r != EINTR) {
				goto done;
			}
		}
		if (child && adb_shell_child_exited(child))
			child_exited = true;
		if (child_exited && stdout_done && stderr_done)
			break;
		if (child_exited && !progress) {
			if (!output_quiet_after_exit) {
				output_quiet_after_exit = true;
				task_msleep(2);
				continue;
			}
			stdout_done = stderr_done = true;
			break;
		}
		if (progress)
			output_quiet_after_exit = false;
		if (!progress && !(stdout_done && stderr_done)) {
			if (child && !adb_shell_child_exited(child)) {
				task_msleep(2);
				continue;
			}
			r = adb_shell_wait(s, stdout_done ? NULL : output,
					   stderr_done ? NULL : error,
					   pending ? input : NULL, input && !pending);
			if (r && r != EINTR)
				goto done;
		} else if (child && !adb_shell_child_exited(child)) {
			task_msleep(2);
		}
	}
	/* Only unroot cancels a root reboot after it reaches userspace. */
	r = adb_session_stopped(s) &&
		(!reboot || adb_session_stopped_by_unroot(s)) ? ESHUTDOWN : 0;
	while (child && !r) {
		if (adb_shell_child_exited(child))
			break;
		if (adb_session_stopped(s) &&
		    (!reboot || adb_session_stopped_by_unroot(s)))
			r = ESHUTDOWN;
		else
			task_msleep(2);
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
			for (;;) {
				int status;

				(void)signal_send_pgrp(child->pgid, SIGKILL);
				status = signal_send(child, SIGKILL, SI_KERNEL,
						     0);
				if (status != EPERM)
					break;
				task_msleep(1);
			}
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
	free(in);
	free(out);
	return r;
}
