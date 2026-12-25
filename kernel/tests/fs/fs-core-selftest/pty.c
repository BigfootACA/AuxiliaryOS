// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/time/timer.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/vma.h>
#include <kernel/task/signal.h>
#include <kernel/tty/tty.h>
#include "../../../tty/pty/pty-private.h"

struct pty_writer {
	file *fo;
	const uint8_t *data;
	size_t length;
	size_t written;
	int result;
};

static int pty_test_set_termios(
	file *slave, mm_struct *mm, const struct termios *termios, int action)
{
	intn_t result;

	if (mm_copy_to_user(mm, VIRT_USER_START, termios, sizeof(*termios)) != 0)
		return EFAULT;
	return file_ioctl(slave, action, VIRT_USER_START, mm, &result);
}

static int pty_writer_task(void *argument)
{
	struct pty_writer *writer = argument;

	writer->result = file_write(writer->fo, writer->data, writer->length,
				    &writer->written);
	return 0;
}

static int pty_join(task *task, int *code)
{
	int r;

	do
		r = task_join(task, code);
	while (r == EINTR);
	return r;
}

static task *pty_start(const char *name, int (*entry)(void *),
		       struct pty_writer *writer, int priority)
{
	task *worker =
		task_create_kernel_ex(name, entry, writer, priority, false);
	if (!worker)
		return NULL;
	worker->signals = signal_state_new();
	if (!worker->signals || task_start(worker) != 0) {
		task_free(worker);
		return NULL;
	}
	return worker;
}

static bool pty_finished(task *worker)
{
	bool done;

	sched_lock_acquire();
	done = worker->state == TASK_ZOMBIE && !worker->oncpu;
	sched_lock_release();
	return done;
}

static bool pty_wait_space(task *worker, pty_pair *p)
{
	unsigned int i;

	for (i = 0; i < 5000 && !pty_finished(worker); i++) {
		task_msleep(1);
		if (worker->waiting == &p->output_space_wait)
			return true;
	}
	return worker->waiting == &p->output_space_wait;
}

static bool pty_release(task **worker, int *code)
{
	task *task;
	bool joined;

	if (!worker || !*worker)
		return true;
	task = *worker;
	if (!pty_finished(task))
		signal_send(task, SIGKILL, SI_KERNEL, 0);
	joined = pty_join(task, code) == 0;
	if (joined)
		*worker = NULL;
	return joined;
}

static int pty_test_write_user(file *fo, mm_struct *mm, uintn_t buffer,
				       size_t length, size_t *writes)
{
#ifdef PTY_HAS_WRITE_USER
	return pty_slave_write_user(fo, mm, buffer, length, writes);
#else
	uint8_t chunk[512];
	size_t done = 0;
	int r = 0;

	if (!mm || !writes)
		return EINVAL;
	*writes = 0;
	while (done < length) {
		size_t want = MIN(length - done, sizeof(chunk)), put = 0;

		if (buffer > UINTN_MAX - done ||
		    mm_copy_from_user(mm, chunk, buffer + done, want) != 0) {
			r = EFAULT;
			break;
		}
		r = file_write(fo, chunk, want, &put);
		done += put;
		if (r || put < want)
			break;
	}
	*writes = done;
	if (done && r)
		r = 0;
	return r;
#endif
}

static int pty_user_write_task(void *argument)
{
	struct pty_writer *writer = argument;
	mm_struct *mm = mm_new();
	uintn_t address = 0x3d000000;

	if (!mm || mm_map_area(mm, address, writer->length, VM_READ | VM_WRITE,
			       VM_PRIVATE | VM_ANON, NULL, 0) != 0) {
		writer->result = ENOMEM;
		mm_unref(mm);
		return 0;
	}
	if (mm_write_user(mm, address, writer->data, writer->length) == 0)
		writer->result = pty_test_write_user(writer->fo, mm, address,
						     writer->length,
						     &writer->written);
	else
		writer->result = EFAULT;
	mm_unref(mm);
	return 0;
}

static int pty_user_flood_task(void *argument)
{
	struct pty_writer *writer = argument;
	mm_struct *mm = mm_new();
	uintn_t address = 0x3d010000;

	if (!mm || mm_map_area(mm, address, writer->length, VM_READ | VM_WRITE,
			       VM_PRIVATE | VM_ANON, NULL, 0) != 0) {
		writer->result = ENOMEM;
		mm_unref(mm);
		return 0;
	}
	if (mm_write_user(mm, address, writer->data, writer->length) == 0)
		writer->result = pty_test_write_user(writer->fo, mm, address,
						     writer->length,
						     &writer->written);
	else
		writer->result = EFAULT;
	mm_unref(mm);
	return 0;
}

int pty_selftest(void)
{
	file *master = NULL, *slave = NULL, *probe = NULL, *pts = NULL;
	pty_pair *p;
	char path[32], buffer[64];
	size_t done = 0;
	int failed = 0, r;
#define check(_ok)                                                          \
	do {                                                                \
		if (!(_ok)) {                                               \
			failed++;                                           \
			log_error("pty check failed at line %d", __LINE__); \
		}                                                           \
	} while (0)
	r = file_open(NULL, &pts, "/dev/pts", FILE_READ);
	check(r == 0 && pts && pts->type == FILE_FOLDER);
	if (pts)
		file_unref(pts);
	pts = NULL;
	r = file_open(NULL, &probe, "/dev/pts/ptmx", FILE_PATH);
	check(r == 0 && probe && probe->type == FILE_CHAR &&
	      probe->rdev == makedev(PTY_MASTER_MAJOR, PTY_MASTER_MINOR));
	if (probe)
		file_unref(probe);
	probe = NULL;
	r = file_open(NULL, &master, "/dev/ptmx", FILE_RW);
	check(r == 0 && master);
	if (!master)
		return EIO;
	p = master->private;
	check(p != NULL);
	if (!p) {
		file_unref(master);
		return EIO;
	}
	spinlock_lock(&p->lock);
	p->slave_locked = false;
	snprintf(path, sizeof(path), "/dev/pts/%u", p->index);
	spinlock_unlock(&p->lock);
	r = file_open(NULL, &slave, path, FILE_RW);
	check(r == 0 && slave);
	if (slave) {
		check(file_write(master, "hello\n", 6, &done) == 0 &&
		      done == 6);
		memzero(buffer, sizeof(buffer));
		done = 0;
		check(file_read(slave, buffer, sizeof(buffer), &done) == 0 &&
		      done == 6 && !memcmp(buffer, "hello\n", 6));
		check(file_write(slave, "world\n", 6, &done) == 0 && done == 6);
		memzero(buffer, sizeof(buffer));
		done = 0;
		check(file_read(master, buffer, sizeof(buffer), &done) == 0 &&
		      done == 14 && !memcmp(buffer, "hello\r\nworld\r\n", 14));
	}
	file_unref(master);
	master = NULL;
	if (slave) {
		check((file_poll(slave, NULL) & POLLHUP) != 0);
		check(file_write(slave, "x", 1, &done) == EIO);
		file_unref(slave);
		slave = NULL;
	}
	check(file_open(NULL, &probe, path, FILE_PATH) == ENOENT);
	if (probe)
		file_unref(probe);
	check(pty_open_pair(&master, &slave, true) == 0 && master && slave);
	if (master && slave) {
		static const uint8_t raw[] = { 0, 10, 3, 13, 255 };
		intn_t ignored = 0;
		p = master->private;

		/* A master signals its foreground job only as the keyboard can. */
		check(file_ioctl(master, TIOCSIG, SIGKILL, NULL, &ignored) == EINVAL &&
		      file_ioctl(master, TIOCSIG, SIGSTOP, NULL, &ignored) == EINVAL &&
		      file_ioctl(master, TIOCSIG, SIGTERM, NULL, &ignored) == EINVAL);
		check(file_ioctl(master, TIOCSIG, SIGINT, NULL, &ignored) == 0 &&
		      file_ioctl(master, TIOCSIG, SIGQUIT, NULL, &ignored) == 0 &&
		      file_ioctl(master, TIOCSIG, SIGTSTP, NULL, &ignored) == 0);

		check(file_write(master, raw, sizeof(raw), &done) == 0 &&
		      done == sizeof(raw));
		check(file_read(slave, buffer, sizeof(buffer), &done) == 0 &&
		      done == sizeof(raw) && !memcmp(buffer, raw, sizeof(raw)));
		check(file_read(master, buffer, sizeof(buffer), &done) ==
		      EAGAIN);
		check(pty_set_window(master, 40, 120) == 0 &&
		      pty_set_window(master, 65536, 120) == EINVAL &&
		      pty_bind_session(slave, 0, 0) == EINVAL);
		{
			struct pty_writer blocking, nonblocking;
			uint8_t *first = malloc(PTY_OUTPUT_SIZE + 1),
				*second = malloc(2);
			task *blocked = NULL, *contender = NULL;

			if (first)
				memset(first, 0x51, PTY_OUTPUT_SIZE + 1);
			if (second)
				memset(second, 0x52, 2);
			memzero(&blocking, sizeof(blocking));
			memzero(&nonblocking, sizeof(nonblocking));
			blocking.fo = slave;
			blocking.data = first;
			blocking.length = PTY_OUTPUT_SIZE + 1;
			nonblocking.fo = slave;
			nonblocking.data = second;
			nonblocking.length = 2;
			if (first && second) {
				blocked = pty_start("pty-blocking",
						    pty_writer_task, &blocking,
						    TASK_PRIORITY_DEFAULT);
				check(blocked != NULL);
				if (blocked)
					check(pty_wait_space(blocked, p));
				slave->flags |= FILE_NONBLOCK;
				contender =
					pty_start("pty-nonblocking",
						  pty_writer_task, &nonblocking,
						  TASK_PRIORITY_DEFAULT - 1);
				check(contender != NULL);
				if (contender) {
					for (unsigned int i = 0;
					     i < 1000 &&
					     !pty_finished(contender);
					     i++)
						task_msleep(1);
					if (!pty_finished(contender) ||
					    nonblocking.result != EAGAIN ||
					    nonblocking.written)
						log_error(
							"pty nonblocking writer: finished=%d result=%d written=%zu",
							pty_finished(contender),
							nonblocking.result,
							nonblocking.written);
					check(pty_finished(contender) &&
					      nonblocking.result == EAGAIN &&
					      !nonblocking.written);
				}
				slave->flags &= ~FILE_NONBLOCK;
				if (blocked)
					pty_release(&blocked, NULL);
				if (contender)
					pty_release(&contender, NULL);
				for (unsigned int i = 0; i < 200; i++) {
					uint8_t drain[64];
					size_t drained = 0;

					if (file_read(master, drain,
						      sizeof(drain),
						      &drained) != 0 ||
					    !drained)
						break;
				}
			} else
				check(false);
			free(second);
			free(first);
		}
		{
			size_t written = 99;
			mm_struct *mm = mm_new();

			check(mm &&
			      pty_test_write_user(slave, mm,
						   VIRT_USER_START - 1, 1,
						   &written) == EFAULT &&
			      !written &&
			      pty_test_write_user(slave, mm, 0, 1, &written) ==
				      EFAULT &&
			      !written &&
			      pty_test_write_user(slave, mm, UINTN_MAX - 255,
						   512, &written) == EFAULT &&
			      !written);
			mm_unref(mm);
		}
	}
	if (master && slave) {
		const size_t flood_size = 16384;
		uint8_t marker[8] = { 'M', 'A', 'R', 'K', 'E', 'R', '0', '0' };
		uint8_t *flood = malloc(flood_size);
		uint8_t *output = malloc(flood_size + sizeof(marker));
		struct pty_writer first, second;
		task *flood_task = NULL, *marker_task = NULL;
		size_t got = 0;
		uint64_t deadline;
		int code;

		if (flood)
			memset(flood, 'A', flood_size);
		memzero(&first, sizeof(first));
		memzero(&second, sizeof(second));
		first.fo = slave;
		first.data = flood;
		first.length = flood_size;
		second.fo = slave;
		second.data = marker;
		second.length = sizeof(marker);
		check(flood != NULL && output != NULL);
		if (flood && output) {
			bool saturated = false;

			flood_task = pty_start("pty-flood-writer",
					       pty_user_flood_task, &first,
					       TASK_PRIORITY_DEFAULT);
			if (!flood_task) {
				log_error("pty flood writer start failed: %s",
					  strerror(ENOMEM));
			} else
				for (unsigned int i = 0; i < 5000; i++) {
					spinlock_lock(&p->lock);
					saturated = p->output_count ==
						    PTY_OUTPUT_SIZE;
					spinlock_unlock(&p->lock);
					if (saturated ||
					    pty_finished(flood_task))
						break;
					task_msleep(1);
				}
			if (!saturated)
				log_error(
					"pty ring not saturated: count=%zu result=%d written=%zu",
					p->output_count, first.result,
					first.written);
			check(saturated);
			marker_task = pty_start("pty-marker-writer",
						pty_user_write_task, &second,
						TASK_PRIORITY_DEFAULT - 1);
			check(marker_task != NULL);
			task_msleep(20);
			deadline = timer_read_milliseconds() + 10000;
			while (got < flood_size + sizeof(marker) &&
			       timer_read_milliseconds() < deadline) {
				size_t done = 0;

				r = file_read(master, output + got,
					      flood_size + sizeof(marker) - got,
					      &done);
				if (r == 0)
					got += done;
				else if (r != EAGAIN)
					break;
				if (!done)
					task_msleep(1);
			}
			if (got != flood_size + sizeof(marker) ||
			    memcmp(output, flood, flood_size) ||
			    memcmp(output + flood_size, marker, sizeof(marker)))
				log_error(
					"pty flood result: got=%zu first=%zu second=%zu first_result=%d second_result=%d",
					got, first.written, second.written,
					first.result, second.result);
			check(got == flood_size + sizeof(marker) &&
			      !memcmp(output, flood, flood_size) &&
			      !memcmp(output + flood_size, marker,
				      sizeof(marker)));
			if (flood_task) {
				if (pty_finished(flood_task)) {
					bool joined = pty_join(flood_task,
							       &code) == 0;
					check(joined && !code &&
					      !first.result &&
					      first.written == flood_size);
					if (joined)
						flood_task = NULL;
				}
			}
			if (marker_task) {
				if (pty_finished(marker_task)) {
					bool joined = pty_join(marker_task,
							       &code) == 0;
					check(joined && !code &&
					      !second.result &&
					      second.written == sizeof(marker));
					if (joined)
						marker_task = NULL;
				}
			}
			file_unref(master);
			master = NULL;
			if (marker_task)
				pty_release(&marker_task, &code);
			if (flood_task)
				pty_release(&flood_task, &code);
		}
		free(output);
		free(flood);
	}
	{
		file *base = NULL, *source = NULL, *target = NULL, *bound = NULL;
		bool base_mounted = false, mounted = false;

		/* A file bind creates a fresh alias; its device close is per open. */
		if (file_open(NULL, &base, "/usr/lib", FILE_READ) != 0 ||
		    filesystem_mount(base, "tmpfs", "pty-bind", NULL, NULL) != 0)
			check(false);
		else if ((base_mounted = true) &&
			 (file_create(base, &target, "pty-bind",
				       FILE_READ | FILE_WRITE, 0644) != 0 ||
			  file_open(NULL, &source, "/dev/ptmx", FILE_PATH) != 0 ||
			  filesystem_bind(source, target, false) != 0))
			check(false);
		else {
			mounted = true;
			check(file_open(NULL, &bound, "/usr/lib/pty-bind",
					FILE_RW) == 0 && bound);
			if (bound && bound->private) {
				pty_pair *bound_pair = bound->private;

				spinlock_lock(&bound_pair->lock);
				snprintf(path, sizeof(path), "/dev/pts/%u",
					 bound_pair->index);
				spinlock_unlock(&bound_pair->lock);
				file_unref(bound), bound = NULL;
				r = file_open(NULL, &probe, path, FILE_PATH);
				if (!r)
					log_error("pty bind: slot %s survived close", path);
				check(r == ENOENT);
			} else
				check(false);
		}
		if (probe)
			file_unref(probe), probe = NULL;
		if (bound)
			file_unref(bound);
		if (mounted) {
			r = filesystem_umount(target);
			if (r)
				log_error("pty bind: unmount failed: %s", strerror(r));
			check(r == 0);
		}
		if (target)
			file_unref(target);
		if (source)
			file_unref(source);
		if (base_mounted)
			check(filesystem_umount(base) == 0);
		if (base)
			file_unref(base);
	}
	if (master)
		file_unref(master);
	if (slave)
		file_unref(slave);
	master = slave = NULL;
	check(pty_open_pair(&master, &slave, false) == 0 && master && slave);
	if (master && slave) {
		uint8_t *line = malloc(PTY_INPUT_SIZE + 1);

		if (line) {
			memset(line, 'x', PTY_INPUT_SIZE);
			master->flags |= FILE_NONBLOCK;
			done = 0;
			check(file_write(master, line, PTY_INPUT_SIZE, &done) == 0 &&
			      done == PTY_INPUT_SIZE);
			done = 0;
			check(file_write(master, "\n", 1, &done) == 0 && done == 1);
			slave->flags |= FILE_NONBLOCK;
			done = 0;
			check(file_read(slave, line, PTY_INPUT_SIZE + 1, &done) == 0 &&
			      done == PTY_INPUT_SIZE &&
			      line[PTY_INPUT_SIZE - 1] == '\n');
			free(line);
		} else {
			failed++;
		}
		file_unref(master);
		file_unref(slave);
		master = slave = NULL;
	}
	{
		file *transition_master = NULL, *transition_slave = NULL;
		mm_struct *mm = NULL;
		uint8_t *input = malloc(PTY_INPUT_SIZE);
		uint8_t *output = malloc(PTY_INPUT_SIZE + 1);
		struct termios raw, canonical;
		static const size_t sizes[] = { 1, 2, PTY_INPUT_SIZE - 1,
			PTY_INPUT_SIZE };
		bool resources = input && output;

		check(resources && pty_open_pair(&transition_master,
			&transition_slave, true) == 0 && transition_master &&
			transition_slave);
		if (transition_slave)
			transition_slave->flags |= FILE_NONBLOCK;
		if (resources && transition_master && transition_slave &&
			(mm = mm_new()) &&
			mm_map_area(mm, VIRT_USER_START, PAGE_SIZE,
				VM_READ | VM_WRITE, VM_PRIVATE | VM_ANON, NULL, 0) == 0) {
			pty_pair *pair = transition_master->private;

			spinlock_lock(&pair->lock);
			raw = pair->termios;
			spinlock_unlock(&pair->lock);
			canonical = raw;
			canonical.c_lflag |= ICANON;
			for (size_t size_index = 0;
			     size_index < ARRAYLEN(sizes); size_index++) {
				size_t size = sizes[size_index];

				for (size_t index = 0; index < size; index++)
					input[index] = (uint8_t)('a' + index % 26);
				check(pty_test_set_termios(transition_slave, mm,
					&raw, TCSETSF) == 0);
				done = 0;
				check(file_write(transition_master, input, size,
					&done) == 0 && done == size);
				check(pty_test_set_termios(transition_slave, mm,
					&canonical, TCSETS) == 0);
				done = 0;
				check(file_read(transition_slave, output, size + 1,
					&done) == 0 && done == size &&
					!memcmp(output, input, size));
				input[0] = 'z';
				done = 0;
				check(file_write(transition_master, input, 1,
					&done) == 0 && done == 1);
				check(pty_test_set_termios(transition_slave, mm,
					&raw, TCSETS) == 0);
				done = 0;
				check(file_read(transition_slave, output, 2, &done) ==
					0 && done == 1 && output[0] == 'z');
			}
			check(pty_test_set_termios(transition_slave, mm,
				&raw, TCSETSF) == 0);
			for (size_t index = 0; index < PTY_INPUT_SIZE - 1; index++)
				input[index] = (uint8_t)('A' + index % 26);
			done = 0;
			check(file_write(transition_master, input,
				PTY_INPUT_SIZE - 1, &done) == 0 &&
				done == PTY_INPUT_SIZE - 1);
			check(pty_test_set_termios(transition_slave, mm,
				&canonical, TCSETS) == 0);
			done = 0;
			{
				uint8_t eof = canonical.c_cc[VEOF];

				check(file_write(transition_master, &eof, 1,
					&done) == 0 && done == 1);
			}
			done = 0;
			check(file_read(transition_slave, output, PTY_INPUT_SIZE,
				&done) == 0 && done == PTY_INPUT_SIZE - 1 &&
				!memcmp(output, input, PTY_INPUT_SIZE - 1));
		} else if (resources) {
			failed++;
		}
		if (mm)
			mm_unref(mm);
		if (transition_master)
			file_unref(transition_master);
		if (transition_slave)
			file_unref(transition_slave);
		free(input);
		free(output);
	}
	#undef check
	return failed?EIO:0;
}
