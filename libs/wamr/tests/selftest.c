// SPDX-License-Identifier: LGPL-3.0-or-later
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>

#define WAMR_SLICE_SELFTEST 1
#include "../slice.c"

#define RSS_LIMIT_KB (144 * 1024)

static unsigned int checks;
static void check(bool ok)
{
	assert(ok);
	checks++;
}

static size_t peak_rss_kb(void)
{
	char line[256];
	FILE *f = fopen("/proc/self/status", "r");
	unsigned long value;

	assert(f);
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "VmHWM: %lu kB", &value) == 1) {
			fclose(f);
			return value;
		}
	fclose(f);
	return 0;
}

static void touch_pages(void *p, size_t len)
{
	volatile uint8_t *bytes = p;
	size_t offset;

	for (offset = 4096; offset < len; offset += 4096)
		bytes[offset] = 0xa5;
}

static uint8_t *read_fixture(const char *dir, const char *name, size_t *len)
{
	char path[4096];
	FILE *f;
	long size;
	uint8_t *p;

	snprintf(path, sizeof(path), "%s/%s.wasm", dir, name);
	f = fopen(path, "rb");
	assert(f);
	assert(!fseek(f, 0, SEEK_END));
	size = ftell(f);
	assert(size >= 0);
	rewind(f);
	p = malloc(size ? (size_t)size : 1);
	assert(p);
	assert(fread(p, 1, size, f) == (size_t)size);
	fclose(f);
	*len = size;
	return p;
}

static void run_case(const char *dir, const char *name, int expected, const char *message)
{
	char error[WAMR_ERROR_SIZE];
	size_t len;
	uint8_t *p = read_fixture(dir, name, &len);
	struct wamr_slice *s = wamr_slice_load(p, len, error);
	int rc = -2;

	memset(p, 0xa5, len);
	free(p);
	if (s)
		rc = wamr_slice_run(s, error);
	if (rc != expected || (message && !strstr(error, message)))
		fprintf(stderr, "%s: rc=%d expected=%d error=%s\n", name, rc, expected, error);
	check(rc == expected);
	if (message)
		check(strstr(error, message) != NULL);
	wamr_slice_free(s);
	check(!heap_used && !active);
}

static void run_boundary_case(const char *dir, const char *name,
			      bool preflight_expected, bool load_expected)
{
	char error[WAMR_ERROR_SIZE];
	size_t len;
	uint8_t *p = read_fixture(dir, name, &len);
	struct wamr_slice *s;

	if (preflight(p, len) != preflight_expected)
		fprintf(stderr, "%s: unexpected preflight result\n", name);
	check(preflight(p, len) == preflight_expected);
	s = wamr_slice_load(p, len, error);
	if ((s != NULL) != load_expected)
		fprintf(stderr, "%s: load=%d expected=%d error=%s\n", name,
			s != NULL, load_expected, error);
	check((s != NULL) == load_expected);
	if (s && wamr_slice_run(s, error)) {
		fprintf(stderr, "%s: run failed: %s\n", name, error);
		check(false);
	}
	free(p);
	wamr_slice_free(s);
	check(!heap_used && !active);
}

static void run_hostile(const char *dir, const char *name, bool load_expected)
{
	const size_t rss_limit = RSS_LIMIT_KB;
	char error[WAMR_ERROR_SIZE];
	size_t len, after;
	uint8_t *p = read_fixture(dir, name, &len);
	struct wamr_slice *s = wamr_slice_load(p, len, error);

	check((s != NULL) == load_expected);
	if (s && wamr_slice_run(s, error)) {
		fprintf(stderr, "%s: run failed: %s\n", name, error);
		check(false);
	}
	free(p);
	wamr_slice_free(s);
	check(!heap_used && !active);
	after = peak_rss_kb();
	if (after > rss_limit)
		fprintf(stderr, "%s: peak RSS is %zu KiB\n", name, after);
	check(after <= rss_limit);
}

static void run_max_rss(const char *dir)
{
	const size_t rss_limit = RSS_LIMIT_KB;
	void *blocks[2048];
	char error[WAMR_ERROR_SIZE];
	size_t len, peak, n = 0;
	uint8_t *p = read_fixture(dir, "max-module", &len);
	struct wamr_slice *s;

	check(len == WAMR_MODULE_LIMIT);
	touch_pages(p, len);
	s = wamr_slice_load(p, len, error);
	if (!s)
		fprintf(stderr, "max-module: %s\n", error);
	check(s != NULL);
	while (n < sizeof(blocks) / sizeof(*blocks) &&
	       (blocks[n] = slice_alloc(Alloc_For_Runtime, 1024 * 1024))) {
		touch_pages(blocks[n], 1024 * 1024);
		n++;
	}
	while (n < sizeof(blocks) / sizeof(*blocks) &&
	       (blocks[n] = slice_alloc(Alloc_For_Runtime, 64 * 1024))) {
		touch_pages(blocks[n], 64 * 1024);
		n++;
	}
	check(n < sizeof(blocks) / sizeof(*blocks));
	check(heap_used <= WAMR_HEAP_LIMIT);
	check(heap_used > WAMR_HEAP_LIMIT - 128 * 1024);
	peak = peak_rss_kb();
	if (peak > rss_limit)
		fprintf(stderr, "max-module: peak RSS is %zu KiB\n", peak);
	check(peak <= rss_limit);
	while (n--)
		slice_release(Alloc_For_Runtime, blocks[n]);
	wamr_slice_free(s);
	free(p);
	check(!heap_used && !active);
}

static void run_bulk_time(const char *dir)
{
	static const char * const names[] = { "bulk-fill", "bulk-copy" };
	uint64_t elapsed, worst = 0;
	char error[WAMR_ERROR_SIZE];
	double average = 0;
	size_t len;
	int i;

	for (i = 0; i < 8; i++) {
		const char *name = names[i & 1];
		uint8_t *p = read_fixture(dir, name, &len);
		struct wamr_slice *s = wamr_slice_load(p, len, error);
		uint64_t start;

		check(s != NULL);
		start = clock_us(CLOCK_MONOTONIC);
		check(wamr_slice_run(s, error) == 0);
		elapsed = clock_us(CLOCK_MONOTONIC) - start;
		if (elapsed > worst)
			worst = elapsed;
		average += (double)elapsed / 8;
		wamr_slice_free(s);
		free(p);
		check(!heap_used && !active);
	}
	printf("wasm: 32 MiB bulk average %.0f us, worst %llu us\n",
	       average, (unsigned long long)worst);
	check(worst <= WAMR_BULK_LIMIT_US);
}

static volatile sig_atomic_t signals_seen;

static void count_signal(int sig)
{
	(void)sig;
	signals_seen++;
}

static void run_signal_isolation(const char *dir)
{
	struct itimerval timer = { .it_interval = { .tv_usec = 20000 },
				   .it_value = { .tv_usec = 20000 } };
	struct itimerval disabled = { 0 };
	struct sigaction action = { 0 }, old_alarm, old_usr1;

	action.sa_handler = count_signal;
	sigemptyset(&action.sa_mask);
	check(!sigaction(SIGALRM, &action, &old_alarm));
	check(!sigaction(SIGUSR1, &action, &old_usr1));
	signals_seen = 0;
	check(!raise(SIGALRM));
	check(!raise(SIGUSR1));
	check(signals_seen == 2);
	check(!setitimer(ITIMER_REAL, &timer, NULL));
	run_case(dir, "ok", 0, NULL);
	run_case(dir, "bulk-loop", -1, "deadline exceeded");
	check(!setitimer(ITIMER_REAL, &disabled, NULL));
	check(signals_seen > 2);
	check(!sigaction(SIGALRM, &old_alarm, NULL));
	check(!sigaction(SIGUSR1, &old_usr1, NULL));
}

static void run_failed_reload(const char *dir)
{
	char error[WAMR_ERROR_SIZE];
	size_t len;
	uint8_t *p;
	struct wamr_slice *s;

	p = read_fixture(dir, "bad-opcode", &len);
	s = wamr_slice_load(p, len, error);
	check(!s);
	check(!heap_used && !active);
	free(p);
	p = read_fixture(dir, "ok", &len);
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	check(wamr_slice_run(s, error) == 0);
	wamr_slice_free(s);
	free(p);
	check(!heap_used && !active);
}

static void run_deadline_reload(const char *dir)
{
	char error[WAMR_ERROR_SIZE];
	size_t len;
	uint8_t *p;
	struct wamr_slice *s;

	p = read_fixture(dir, "bulk-loop", &len);
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	check(wamr_slice_run(s, error) == -1);
	check(strstr(error, "deadline exceeded") != NULL);
	wamr_slice_free(s);
	free(p);
	check(!heap_used && !active);
	p = read_fixture(dir, "ok", &len);
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	check(wamr_slice_run(s, error) == 0);
	wamr_slice_free(s);
	free(p);
	check(!heap_used && !active);
}

struct run_free {
	struct wamr_slice *slice;
	const void *data;
	size_t len;
	bool free_done, free_entered, loaded;
	int run_rc;
	char load_error[WAMR_ERROR_SIZE], run_error[WAMR_ERROR_SIZE];
};

static void *run_free_runner(void *arg)
{
	struct run_free *test = arg;

	test->slice = wamr_slice_load(test->data, test->len, test->load_error);
	__atomic_store_n(&test->loaded, true, __ATOMIC_RELEASE);
	if (!test->slice) {
		test->run_rc = -2;
		return NULL;
	}
	test->run_rc = wamr_slice_run(test->slice, test->run_error);
	return NULL;
}

static void *run_free_reaper(void *arg)
{
	struct run_free *test = arg;

	__atomic_store_n(&test->free_entered, true, __ATOMIC_RELEASE);
	wamr_slice_free(test->slice);
	__atomic_store_n(&test->free_done, true, __ATOMIC_RELEASE);
	return NULL;
}

static void run_free_race(const char *dir)
{
	struct timespec delay = { .tv_nsec = 1000000 };
	struct run_free test = { 0 };
	pthread_t runner, reaper;
	size_t len;
	uint8_t *p;

	p = read_fixture(dir, "bulk-loop", &len);
	test.data = p;
	test.len = len;
	check(!pthread_create(&runner, NULL, run_free_runner, &test));
	while (!__atomic_load_n(&test.loaded, __ATOMIC_ACQUIRE))
		nanosleep(&delay, NULL);
	free(p);
	check(test.slice != NULL);
	pthread_mutex_lock(&arena_lock);
	while (!test.slice->ran)
		pthread_cond_wait(&arena_cond, &arena_lock);
	check(test.slice->running);
	pthread_mutex_unlock(&arena_lock);
	check(!pthread_create(&reaper, NULL, run_free_reaper, &test));
	while (!__atomic_load_n(&test.free_entered, __ATOMIC_ACQUIRE))
		nanosleep(&delay, NULL);
	delay.tv_nsec = 20000000;
	nanosleep(&delay, NULL);
	check(!__atomic_load_n(&test.free_done, __ATOMIC_ACQUIRE));
	check(!pthread_join(runner, NULL));
	check(!pthread_join(reaper, NULL));
	check(test.run_rc == -1);
	check(strstr(test.run_error, "deadline exceeded") != NULL);
	check(__atomic_load_n(&test.free_done, __ATOMIC_ACQUIRE));
	check(!heap_used && !active);
}

struct other_thread {
	struct wamr_slice *slice;
	const void *data;
	size_t len;
	int load_ok, run_rc, load_errno, run_errno;
	char load_error[WAMR_ERROR_SIZE], run_error[WAMR_ERROR_SIZE];
};

static void *other_thread_main(void *arg)
{
	struct other_thread *t = arg;

	errno = 0;
	t->load_ok = wamr_slice_load(t->data, t->len, t->load_error) != NULL;
	t->load_errno = errno;
	errno = 0;
	t->run_rc = wamr_slice_run(t->slice, t->run_error);
	t->run_errno = errno;
	return NULL;
}

struct load_result {
	struct wamr_slice *slice;
	bool load_ok;
	int load_errno, run_rc;
	char error[WAMR_ERROR_SIZE];
};

struct load_race {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	unsigned int waiting, generation;
	const void *data;
	size_t len;
	struct load_result result[2];
};

struct race_arg {
	struct load_race *race;
	unsigned int index;
};

static void race_wait(struct load_race *t)
{
	unsigned int generation;

	pthread_mutex_lock(&t->lock);
	generation = t->generation;
	if (++t->waiting == 2) {
		t->waiting = 0;
		t->generation++;
		pthread_cond_broadcast(&t->cond);
	} else {
		while (generation == t->generation)
			pthread_cond_wait(&t->cond, &t->lock);
	}
	pthread_mutex_unlock(&t->lock);
}

static void *load_race_main(void *arg)
{
	struct race_arg *item = arg;
	struct load_race *t = item->race;
	struct load_result *result = &t->result[item->index];

	race_wait(t);
	errno = 0;
	result->slice = wamr_slice_load(t->data, t->len, result->error);
	result->load_ok = result->slice != NULL;
	result->load_errno = errno;
	race_wait(t);
	result->run_rc = result->slice ? wamr_slice_run(result->slice, result->error) : -1;
	wamr_slice_free(result->slice);
	return NULL;
}

static void run_load_race(const void *data, size_t len)
{
	struct load_race race = { .data = data, .len = len };
	struct race_arg args[2] = { { .race = &race, .index = 0 }, { .race = &race, .index = 1 } };
	pthread_t threads[2];
	unsigned int i, loaded = 0, busy = 0;

	check(!pthread_mutex_init(&race.lock, NULL));
	check(!pthread_cond_init(&race.cond, NULL));
	for (i = 0; i < 2; i++)
		check(!pthread_create(&threads[i], NULL, load_race_main, &args[i]));
	for (i = 0; i < 2; i++)
		check(!pthread_join(threads[i], NULL));
	for (i = 0; i < 2; i++) {
		if (race.result[i].load_ok) {
			loaded++;
			check(race.result[i].run_rc == 0);
		} else if (race.result[i].load_errno == EBUSY &&
			   strstr(race.result[i].error, "another thread")) {
			busy++;
		}
	}
	check(loaded == 1 && busy == 1);
	check(!heap_used && !active);
	check(!pthread_cond_destroy(&race.cond));
	check(!pthread_mutex_destroy(&race.lock));
}

int main(int argc, char **argv)
{
	static const char * const reject[] = { "missing", "param", "i64", "void", "start", "ctors",
		"post", "initialize", "nul-hook", "import", "large-memory", "shared",
		"memory64", "bad-magic", "garbage", "bad-section", "bad-opcode",
		"duplicate-export", "loop-__wasm_call_ctors", "loop-__post_instantiate",
		"loop-_initialize" };
	char error[WAMR_ERROR_SIZE];
	uint8_t *p;
	size_t len, i;
	struct wamr_slice *s;
	struct other_thread other;
	pthread_t thread;
	void *items[128];
	unsigned int n;

	assert(argc == 2);
	run_case(argv[1], "ok", 0, NULL);
	run_boundary_case(argv[1], "padded-leb", true, true);
	run_boundary_case(argv[1], "custom-between", true, true);
	run_boundary_case(argv[1], "empty-imports", true, true);
	run_boundary_case(argv[1], "import", false, false);
	run_boundary_case(argv[1], "hidden-import", false, false);
	run_boundary_case(argv[1], "memory-over-cap", true, true);
	run_boundary_case(argv[1], "section-order", false, false);
	run_boundary_case(argv[1], "duplicate-type", false, false);
	run_boundary_case(argv[1], "duplicate-memory", false, false);
	run_boundary_case(argv[1], "unknown-section", false, false);
	run_boundary_case(argv[1], "bad-opcode", true, false);
	run_boundary_case(argv[1], "invalid-export-kind", false, false);
	run_boundary_case(argv[1], "invalid-export-index", false, false);
	run_boundary_case(argv[1], "truncated-export-kind", false, false);
	run_boundary_case(argv[1], "truncated-export-index", false, false);
	run_boundary_case(argv[1], "memory-max-below-initial", false, false);
	run_boundary_case(argv[1], "large-memory", false, false);
	run_boundary_case(argv[1], "max-memory", true, true);
	run_boundary_case(argv[1], "start", false, false);
	run_boundary_case(argv[1], "loop-__wasm_call_ctors", false, false);
	run_boundary_case(argv[1], "loop-__post_instantiate", false, false);
	run_boundary_case(argv[1], "loop-_initialize", false, false);
	run_boundary_case(argv[1], "padded-hook", false, false);
	run_case(argv[1], "clang-ok", 0, NULL);
	run_case(argv[1], "clang-loop", -1, "instruction limit exceeded");
	run_case(argv[1], "float-round", 0, NULL);
	run_case(argv[1], "nonzero", -1, "returned 7");
	run_case(argv[1], "loop", -1, "instruction limit exceeded");
	run_case(argv[1], "bulk-loop", -1, "deadline exceeded");
	run_bulk_time(argv[1]);
	run_signal_isolation(argv[1]);
	run_failed_reload(argv[1]);
	run_deadline_reload(argv[1]);
	run_free_race(argv[1]);
	run_case(argv[1], "calls", -1, "instruction limit exceeded");
	run_case(argv[1], "indirect", -1, "instruction limit exceeded");
	run_case(argv[1], "recursive", -1, "stack overflow");
	run_case(argv[1], "trap", -1, "unreachable");
	run_case(argv[1], "grow", 0, NULL);
	run_case(argv[1], "max-memory", 0, NULL);
	run_case(argv[1], "oob", -1, "out of bounds");
	run_case(argv[1], "last-byte", 0, NULL);
	run_case(argv[1], "past-end", -1, "out of bounds");
	run_case(argv[1], "overflow-offset", -1, "out of bounds");
	for (i = 0; i < sizeof(reject) / sizeof(*reject); i++)
		run_case(argv[1], reject[i], -2, NULL);
	run_hostile(argv[1], "big-table", false);
	run_hostile(argv[1], "many-tables", false);
	run_hostile(argv[1], "many-globals", true);
	run_hostile(argv[1], "huge-data", true);
	p = read_fixture(argv[1], "ok", &len);
	run_load_race(p, len);
	for (i = 0; i < len; i++) {
		s = wamr_slice_load(p, i, error);
		check(!s);
		check(!heap_used && !active);
	}
	for (i = 0; i < len; i++) {
		p[i] ^= 0x5a;
		s = wamr_slice_load(p, len, error);
		wamr_slice_free(s);
		check(!heap_used && !active);
		p[i] ^= 0x5a;
	}
	check(!wamr_slice_load(p, WAMR_MODULE_LIMIT + 1, error));
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	check(!wamr_slice_load(p, len, error));
	other = (struct other_thread){ .slice = s, .data = p, .len = len };
	check(!pthread_create(&thread, NULL, other_thread_main, &other));
	check(!pthread_join(thread, NULL));
	check(!other.load_ok && other.load_errno == EBUSY);
	check(strstr(other.load_error, "another thread") != NULL);
	check(other.run_rc == -1 && other.run_errno == EBUSY);
	check(strstr(other.run_error, "another thread") != NULL);
	check(wamr_slice_run(s, error) == 0);
	wamr_slice_free(s);
	check(!heap_used && !active);
	free(p);
	p = read_fixture(argv[1], "grow", &len);
	s = wamr_slice_load(p, len, error);
	check(s != NULL);
	check(wamr_slice_run(s, error) == 0);
	wamr_slice_free(s);
	free(p);
	arena_reset();
	check(!slice_alloc(Alloc_For_Runtime, WAMR_HEAP_LIMIT));
	check(!slice_alloc(Alloc_For_LinearMemory, WAMR_MEMORY_LIMIT + 1));
	check(!heap_used);
	check(!slice_alloc(Alloc_For_Runtime, UINT_MAX));
	{
		void *edge = slice_alloc(Alloc_For_Runtime, 0), *larger;

		check(edge && heap_used >= sizeof(struct block) && heap_used <= WAMR_HEAP_LIMIT);
		edge = slice_realloc(Alloc_For_Runtime, false, edge, 32);
		check(edge && heap_used >= 32 && heap_used <= WAMR_HEAP_LIMIT);
		check(!slice_realloc(Alloc_For_Runtime, false, edge, UINT_MAX));
		check(heap_used >= 32 && heap_used <= WAMR_HEAP_LIMIT);
		larger = slice_alloc(Alloc_For_LinearMemory, WAMR_MEMORY_LIMIT);
		check(larger != NULL && heap_used <= WAMR_HEAP_LIMIT);
		slice_release(Alloc_For_LinearMemory, larger);
		edge = slice_realloc(Alloc_For_Runtime, false, edge, 0);
		check(!edge && !heap_used);
	}
	arena_reset();
	for (n = 0; n < sizeof(items) / sizeof(*items); n++)
		if (!(items[n] = slice_alloc(Alloc_For_Runtime, 1024 * 1024)))
			break;
		else
			touch_pages(items[n], 1024 * 1024);
	check(n > 0 && n < sizeof(items) / sizeof(*items));
	check(heap_used <= WAMR_HEAP_LIMIT);
	while (n--)
		slice_release(Alloc_For_Runtime, items[n]);
	check(!heap_used);
	run_max_rss(argv[1]);
	{
		size_t before = peak_rss_kb(), peak;

		check(!wamr_slice_load(NULL, 0, error));
		peak = peak_rss_kb();
		check(peak <= before + 1024);
	}
	run_case(argv[1], "ok", 0, NULL);
	printf("wasm: %u checks passed; %zu KiB peak RSS\n", checks,
		peak_rss_kb());
	return 0;
}
