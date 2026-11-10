// SPDX-License-Identifier: LGPL-3.0-or-later
/* Exercise blocking streams through real pipe files and scheduler tasks. */
#define TAG "pipe-stream-test"
#include <kernel/fs/filesystem.h>
#include <kernel/fs/pipe.h>
#include <kernel/mm/memory.h>
#include <kernel/task/signal.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/core/log.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct stream_case {
	struct file *ends[2];
	struct task *threads[2];
	bool started[2];
	uint8_t *source, *received;
	size_t length, reads, writes;
	unsigned int read_calls, write_calls;
	int status[2];
	bool eof;
};

static struct stream_case *retained;
static unsigned int passed, failed;

static bool check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return good;
}

static struct stream_case *new_case(size_t length)
{
	struct stream_case *test = zalloc(sizeof(*test));

	if (!test)
		return NULL;
	test->source = malloc(length);
	test->received = zalloc(length);
	if (!test->source || !test->received) {
		free(test->source);
		free(test->received);
		free(test);
		return NULL;
	}
	test->length = length;
	for (size_t i = 0; i < length; i++)
		test->source[i] = (uint8_t)(i * 197U + (i >> 8) * 29U + 7U);
	return test;
}

static int stream_reader(void *context)
{
	struct stream_case *test = context;
	uint8_t extra;
	int r;

	for (;;) {
		size_t count = 0, left = test->length - test->reads;
		void *buffer = left ? test->received + test->reads : &extra;

		test->read_calls++;
		r = file_read(test->ends[0], buffer, left ? MIN(left, (size_t)8191) : 1, &count);
		if (r)
			break;
		if (!count) {
			test->eof = true;
			break;
		}
		if (!left) {
			r = EOVERFLOW;
			break;
		}
		test->reads += count;
	}
	test->status[0] = r;
	file_unref(test->ends[0]);
	test->ends[0] = NULL;
	return r;
}

static int stream_writer(void *context)
{
	struct stream_case *test = context;
	int r;

	test->write_calls++;
	r = file_write(test->ends[1], test->source, test->length, &test->writes);
	test->status[1] = r;
	file_unref(test->ends[1]);
	test->ends[1] = NULL;
	return r;
}

static int start_worker(struct stream_case *test, unsigned int writer)
{
	task *thread = task_create_kernel_ex(writer ? "pipe-stream-tx" : "pipe-stream-rx",
			writer ? stream_writer : stream_reader, test, TASK_PRIORITY_DEFAULT, false);
	int r;

	if (!thread)
		return ENOMEM;
	thread->signals = signal_state_new();
	if (!thread->signals) {
		task_free(thread);
		return ENOMEM;
	}
	r = task_start(thread);
	if (r) {
		task_free(thread);
		return r;
	}
	test->threads[writer] = thread;
	test->started[writer] = true;
	return 0;
}

static bool terminal(task *thread)
{
	bool done;

	sched_lock_acquire();
	done = thread->state == TASK_ZOMBIE && !thread->oncpu;
	sched_lock_release();
	return done;
}

static bool wait_finished(struct stream_case *test)
{
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when done",__FILE__,__LINE__);
		do {
			bool done = true;

			for (unsigned int i = 0; i < 2; i++)
				if (test->started[i] && !terminal(test->threads[i]))
					done = false;
			if (done)
				return true;
			task_msleep(1);
		} while (((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool wait_for_reader(struct stream_case *test)
{
	task *thread = test->threads[0];

	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when blocked",__FILE__,__LINE__);
		do {
			bool blocked;

			sched_lock_acquire();
			blocked = thread->state == TASK_SLEEP && thread->waiting && thread->waiting->name &&
				  !strcmp(thread->waiting->name, "pipe-read");
			sched_lock_release();
			if (blocked)
				return true;
			task_msleep(1);
		} while (((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static int release_case(struct stream_case *test, bool cancel)
{
	if (!test)
		return 0;
	for (unsigned int i = 0; i < 2; i++) {
		if (!test->started[i]) {
			file_unref(test->ends[i]);
			test->ends[i] = NULL;
		} else if (cancel && !terminal(test->threads[i])) {
			int r = signal_send(test->threads[i], SIGUSR1, SI_KERNEL, 0);

			check(!r || r == ESRCH, "interrupt an unfinished pipe worker for bounded cleanup");
		}
	}
	if (!check(wait_finished(test), "both pipe workers exit before any join")) {
		retained = test;
		return ETIMEDOUT;
	}
	for (unsigned int i = 0; i < 2; i++) {
		int code = 0, r;

		if (!test->started[i])
			continue;
		/* The non-detached task is off its CPU, so join cannot wait for pipe I/O. */
		r = task_join(test->threads[i], &code);
		check(!r && code == test->status[i], "join the exited worker with its original I/O status");
		if (r) {
			retained = test;
			return r;
		}
		test->threads[i] = NULL;
		test->started[i] = false;
	}
	free(test->source);
	free(test->received);
	free(test);
	return 0;
}

static int blocking_stream(void)
{
	struct stream_case *test = new_case(128 * 1024 + PAGE_SIZE + 37);
	bool done = false;
	int r;

	if (!test)
		return ENOMEM;
	if (!check(!pipe_create(&test->ends[0], &test->ends[1], 0), "create a real blocking pipe"))
		goto out;
	check(S_ISFIFO(file_get_mode(test->ends[0])) && S_ISFIFO(file_get_mode(test->ends[1])),
	      "pipe ends expose Linux FIFO file types");
	if (!check(!start_worker(test, 0), "start the real blocking reader task"))
		goto out;
	if (!check(wait_for_reader(test), "the reader sleeps on the empty pipe before writer start"))
		goto out;
	if (!check(!start_worker(test, 1), "start the writer after the reader is waiting"))
		goto out;
	done = wait_finished(test);
	check(done, "a single large write and blocked reader complete without cleanup assistance");
	if (done) {
		check(!test->status[1] && test->write_calls == 1 && test->writes == test->length,
		      "one write transfers more than 128 KiB including a final partial page");
		check(!test->status[0] && test->read_calls > 1 && test->reads == test->length && test->eof,
		      "the reader streams every byte and observes EOF after writer close");
		check(!memcmp(test->source, test->received, test->length),
		      "all binary bytes survive repeated full-pipe waits and ring wrap");
	}
out:
	r = release_case(test, !done);
	check(!r, "release blocking stream tasks and owned pipe references");
	return r;
}

static int nonblocking_stream(void)
{
	struct stream_case *test = new_case(PAGE_SIZE + 37);
	size_t count = 0;
	int r;

	if (!test)
		return ENOMEM;
	if (!check(!pipe_create(&test->ends[0], &test->ends[1], FILE_NONBLOCK),
		   "create a real nonblocking pipe"))
		goto out;
	check(!file_write(test->ends[1], test->source, test->length, &count) && count == PAGE_SIZE,
	      "a nonblocking large write returns its committed prefix");
	check(file_write(test->ends[1], test->source + PAGE_SIZE, 37, &count) == EAGAIN && !count,
	      "a full nonblocking pipe reports EAGAIN without inventing written bytes");
	check(!file_read(test->ends[0], test->received, PAGE_SIZE - 13, &count) && count == PAGE_SIZE - 13,
	      "a partial read frees space while leaving an unread tail");
	check(!file_write(test->ends[1], test->source + PAGE_SIZE, 37, &count) && count == 37,
	      "the remaining write resumes through the wrapped ring");
	check(!file_read(test->ends[0], test->received + PAGE_SIZE - 13, 50, &count) && count == 50,
	      "read the preserved tail and newly appended bytes in order");
	check(!memcmp(test->source, test->received, test->length), "partial nonblocking I/O preserves binary order");
	check(file_read(test->ends[0], test->received, 1, &count) == EAGAIN && !count,
	      "an empty pipe with a live writer remains temporarily unavailable");
	file_unref(test->ends[1]);
	test->ends[1] = NULL;
	check(!file_read(test->ends[0], test->received, 1, &count) && !count,
	      "last-writer close changes nonblocking empty reads to EOF");
out:
	r = release_case(test, false);
	check(!r, "release nonblocking pipe references");
	return r;
}

static int atomic_nonblocking_write(void){
	file*ends[2]={0};
	uint8_t*full=NULL,*received=NULL;
	size_t count=0;
	int r;
	if(!check((full=malloc(PAGE_SIZE))!=NULL&&
		(received=malloc(PAGE_SIZE))!=NULL,"allocate atomic pipe buffers"))goto out;
	r=pipe_create(&ends[0],&ends[1],FILE_NONBLOCK);
	if(!check(!r,"create a nonblocking pipe for atomic writes"))goto out;
	memset(full,0x5a,PAGE_SIZE);
	check(!file_write(ends[1],full,PAGE_SIZE,&count)&&count==PAGE_SIZE,
		"fill the nonblocking pipe exactly");
	check(!file_read(ends[0],received,1,&count)&&count==1,
		"free less than one atomic write of space");
	count=99;
	r=file_write(ends[1],"xy",2,&count);
	check(r==EAGAIN&&!count,
		"a small nonblocking write waits for its whole atomic space");
	check(!file_read(ends[0],received,PAGE_SIZE,&count)&&count==PAGE_SIZE-1,
		"the refused write leaves the pipe contents unchanged");
	check(received[0]==0x5a&&received[count-1]==0x5a,
		"the original pipe bytes remain in order");
out:
	if(ends[0])file_unref(ends[0]);
	if(ends[1])file_unref(ends[1]);
	free(full);
	free(received);
	return failed?EIO:0;
}

static int interrupted_reader(void)
{
	struct stream_case *test = new_case(1);
	bool done = false;
	int r;

	if (!test)
		return ENOMEM;
	if (!check(!pipe_create(&test->ends[0], &test->ends[1], 0), "create a real pipe for interrupted waiting"))
		goto out;
	if (!check(!start_worker(test, 0), "start the interruptible pipe reader"))
		goto out;
	if (!check(wait_for_reader(test), "observe the reader in its guarded pipe wait"))
		goto out;
	check(!signal_send(test->threads[0], SIGUSR1, SI_KERNEL, 0), "send a real signal to the sleeping reader");
	done = wait_finished(test);
	check(done, "the signal returns the reader before the bounded cleanup deadline");
	if (done)
		check(test->status[0] == EINTR && !test->reads && !test->eof,
		      "an interrupted empty read reports EINTR without bytes or fabricated EOF");
out:
	r = release_case(test, !done);
	check(!r, "release the interrupted reader and both pipe endpoints");
	return r;
}

static int pipe_stream_selftest(void)
{
	int r;

	if (retained)
		return EBUSY;
	passed = failed = 0;
	r = blocking_stream();
	if (!r)
		r = nonblocking_stream();
	if (!r)
		r = atomic_nonblocking_write();
	if (!r)
		r = interrupted_reader();
	log_info("pipe stream self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(pipe_stream, "pipe-stream", "Blocking pipe stream progress and cleanup",
			 pipe_stream_selftest, SELFTEST_DEFAULT);
