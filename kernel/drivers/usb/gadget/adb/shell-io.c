// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/fs/filesystem.h>
#include <kernel/task/poll.h>
#include <kernel/tty/tty.h>
#include "adb.h"

/*
 * Whatever ends the wait is looked at only once its queue has been noted, the
 * end of the child included: one between the look and the sleep is not lost.
 */
static int adb_shell_wait(adb_session *s,file *out,file *err,file *in,
	bool receive,bool unroot_only,adb_shell_child_done_fn child_done,void *child_opaque){
	wait_queue *queues[13];
	uint64_t generations[ARRAY_SIZE(queues)];
	wait_queue_entry entries[ARRAY_SIZE(queues)];
	poll_table table={.queues=queues,.generations=generations,
		.capacity=ARRAY_SIZE(queues)};
	adb_state *state=s->state;
	uintn_t flags;
	bool ready;
	int r;
	poll_wait_ref(&state->changed,&table,NULL,NULL,NULL,false);
	poll_wait_ref(&task_child_wait,&table,NULL,NULL,NULL,false);
	flags=spinlock_lock_irqsave(&state->tx_lock);
	ready=(unroot_only?s->stopped_by_unroot:adb_session_stopped_locked(s))||
		(receive&&(s->delayed_ack?s->rx_used!=0:s->consumed<s->received));
	spinlock_unlock_irqrestore(&state->tx_lock,flags);
	if(child_done)ready|=child_done(child_opaque);
	if(out)ready|=!!(file_poll(out,&table)&(POLLIN|POLLHUP|POLLERR));
	if(err)ready|=!!(file_poll(err,&table)&(POLLIN|POLLHUP|POLLERR));
	if(in)ready|=!!(file_poll(in,&table)&(POLLOUT|POLLHUP|POLLERR));
	if(ready||table.error)return table.error;
	r=wait_queue_prepare_many(entries,queues,table.count,0,false);
	if(r)return r;
	if(poll_table_sources_changed(&table)){
		wait_queue_cancel_prepared();
		return 0;
	}
	return wait_queue_sleep_prepared();
}

int adb_shell_wait_child(adb_session *s,bool unroot_only,
	adb_shell_child_done_fn child_done,void *child_opaque){
	return adb_shell_wait(s,NULL,NULL,NULL,false,unroot_only,child_done,child_opaque);
}

int adb_shell_transfer(adb_session *s, file *input, file *output, file *error,
		       bool v2, bool pty, size_t output_limit,
		       adb_shell_child_done_fn child_done, void *child_opaque)
{
	uint8_t *in = malloc(ADB_TX_BUFFER_SIZE);
	size_t output_size = output_limit?output_limit:
		(pty?2048U:ADB_SHELL_OUTPUT_SIZE);
	uint8_t *out = malloc(output_size + 5), header[5];
	size_t pending = 0, position = 0, header_used = 0, remaining = 0, used,
	       got, out_pending = 0, out_position = 0;
	char window[64];
	size_t window_used = 0;
	bool stdout_done = false, stderr_done = !error;
	uint8_t channel = 0;
	unsigned int next_output = 0;
	int r = ENOMEM;
	bool child_running = child_done && !child_done(child_opaque);
	bool output_quiet_after_exit = false;

	if (!in || !out)
		goto done;
	while (!adb_session_stopped(s) &&
	       (!(stdout_done && stderr_done) || child_running ||
		(input && (pending || adb_session_input_pending(s))))) {
		bool closing=adb_session_close_requested(s);
		bool progress = false;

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
					columns = strtoul(separator + 1, &end, 10);
					if (pty && end != separator + 1 &&
					    rows <= UINT16_MAX && columns <= UINT16_MAX)
						(void)pty_set_window(input, rows, columns);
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
		if(closing&&input&&!pending&&!adb_session_input_pending(s)){
			file_unref(input);
			input=NULL;
			adb_session_input_closed(s);
			progress=true;
		}
		for (unsigned int n = 0; !out_pending && n < 2; n++) {
			unsigned int i = (next_output + n) % 2;
			file *source = i ? error : output;
			bool *finished = i ? &stderr_done : &stdout_done;

			if (!source || *finished)
				continue;
			r = file_read(source, out + 5, output_size, &got);
			if (!r && got) {
				out_position = v2 ? 0 : 5;
				out_pending = got + (v2 ? 5 : 0);
				out[0] = i ? 2 : 1;
				uint32_t wire = usb_cpu_to_le32(got);

				memcpy(out + 1, &wire, sizeof(wire));
				next_output = i ^ 1;
				if(closing||adb_session_close_requested(s)){
					out_position=0;
					out_pending=0;
				}
			} else if ((!r && !got) || (pty && r == EIO)) {
				*finished = true;
			} else if (r != EAGAIN && r != EINTR) {
				goto done;
			}
		}
		if (out_pending) {
			/* Return to stdin after each host acknowledgment. */
			size_t chunk = MIN(out_pending,
				MIN((size_t)s->state->peer_payload,
				    (size_t)ADB_TX_BUFFER_SIZE));

			r = adb_stream_write(s, out + out_position, chunk);
			if (r==ESHUTDOWN&&adb_session_close_requested(s)){
				out_position=0;
				out_pending=0;
				closing=true;
			}else if(r)
				goto done;
			else{
				out_position += chunk;
				out_pending -= chunk;
			}
			progress = true;
		}
		child_running = child_done && !child_done(child_opaque);
		if (adb_session_stopped(s))
			break;
		if (!child_running && !progress) {
			/*
			 * What the child wrote was there before it ended, but
			 * maybe not yet when this pass read: read once more.
			 */
			if (!output_quiet_after_exit) {
				output_quiet_after_exit = true;
				continue;
			}
			stdout_done = stderr_done = true;
		} else if (progress) {
			output_quiet_after_exit = false;
		}
		if (stdout_done && stderr_done && !child_running &&
		    !(input && (pending || adb_session_input_pending(s))))
			break;
		if (!progress) {
			r=adb_shell_wait(s,stdout_done?NULL:output,
				stderr_done?NULL:error,pending?input:NULL,
				input&&!pending,false,
				child_running?child_done:NULL,child_opaque);
			if(r&&r!=EINTR)goto done;
		}
	}
	r = (adb_session_stopped(s) || adb_session_close_requested(s)) ? ESHUTDOWN : 0;
done:
	file_unref(input);
	free(in);
	free(out);
	return r;
}
