/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "color-bench"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/boot.h>
#include <kernel/core/log.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/soc/cpu.h>
#include <kernel/task/sync.h>
#include <kernel/task/task-api.h>
#include <kernel/task/workqueue.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/video/color.h>

#define COLOR_BENCH_W 256U
#define COLOR_BENCH_H 256U
#define COLOR_BENCH_PIXELS ((size_t)COLOR_BENCH_W * (size_t)COLOR_BENCH_H)
#define COLOR_BENCH_ITERS 16U
#define COLOR_BENCH_MIN_THR 2U
#define COLOR_BENCH_MAX_THR 4U
#define COLOR_BENCH_PRIO_BASE 0x1100ULL
#define COLOR_BENCH_PRIO_STEP 0x0100ULL
#define COLOR_BENCH_PRIO_SKIP 0x9000ULL
#define COLOR_BENCH_PRIO_BAD (UINT64_MAX - 1ULL)
#define COLOR_BENCH_MAX_CANDS 32U

struct bench_case {
	const char *label;
	color_format from;
	color_format to;
	color_convertor_arg arg;
	bool has_arg;
};

static const struct bench_case bench_cases[] = {
	{
		.label = "RGBA8888->BGRA8888",
		.from = FORMAT_RGBA8888,
		.to = FORMAT_BGRA8888,
	},
	{
		.label = "RGB565->BGRA8888",
		.from = FORMAT_RGB565,
		.to = FORMAT_BGRA8888,
		.arg = { .add_alpha = true, .alpha = UINT8_MAX },
		.has_arg = true,
	},
	{
		.label = "RGBA8888->RGB565",
		.from = FORMAT_RGBA8888,
		.to = FORMAT_RGB565,
	},
};

struct bench_shared {
	color_convertor *conv;
	const struct bench_case *tc;
	unsigned nthreads;
	unsigned ready;
	unsigned done;
	int error;
	completion all_ready;
	completion go;
	completion all_done;
};

struct bench_worker_arg {
	struct bench_shared *shared;
	uint8_t *src;
	uint8_t *dst;
};

struct bench_result {
	color_convertor *conv;
	uint64_t mpix_per_sec;
	uint64_t total_ns;
	uint64_t total_pixels;
	unsigned cases_ok;
	bool failed;
};

static mutex color_bench_lock = mutex_initiator("color-bench");
static bool color_bench_work_ready;
static delayed_work color_bench_work;
static ipcbus_kproperty *color_bench_prop;

static void color_bench_publish_results(const struct bench_result *results,
					size_t count, unsigned nthreads)
{
	ipcbus_writer w;
	const void *data = NULL;
	size_t len = 0;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "threads");
	ipcbus_write_int(&w, nthreads);
	ipcbus_write_key(&w, "backends");
	ipcbus_write_array_begin(&w);
	for (size_t i = 0; i < count; i++) {
		const struct bench_result *res = &results[i];
		uint64_t prio = UINT64_MAX;
		(void)color_convertor_get_priority(res->conv, &prio);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w, "name");
		ipcbus_write_string(&w, res->conv->name ?: "unknown");
		ipcbus_write_key(&w, "status");
		const char *status = "skip";
		if (res->failed)
			status = "fail";
		else if (res->cases_ok)
			status = "pass";
		ipcbus_write_string(&w, status);
		ipcbus_write_key(&w, "mpix_per_sec");
		ipcbus_write_int(&w, (int64_t)res->mpix_per_sec);
		ipcbus_write_key(&w, "cases_ok");
		ipcbus_write_int(&w, res->cases_ok);
		ipcbus_write_key(&w, "total_us");
		ipcbus_write_int(&w, (int64_t)(res->total_ns / 1000ULL));
		ipcbus_write_key(&w, "priority");
		ipcbus_write_int(&w, (int64_t)prio);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if (ipcbus_writer_finish(&w, &data, &len) == 0) {
		if (!color_bench_prop) {
			if (ipcbus_kproperty_create(
				    "/kernel/video/color", "Backends",
				    IPCBUS_PROP_READONLY, data, len, NULL, NULL,
				    &color_bench_prop) == 0) {
				(void)ipcbus_kproperty_set_perm(
					color_bench_prop, 0, 0, 0444, NULL, 0);
			}
		} else {
			(void)ipcbus_kproperty_set(color_bench_prop, data, len);
		}
	}
	ipcbus_writer_fini(&w);
}

static unsigned bench_thread_count(void)
{
	unsigned online = 0;
	for (size_t i = 0; i < CPU_MAX_COUNT; i++) {
		cpu *c = cpus_virt_map[i];
		if (c && c->status == CPU_RUNNING)
			online++;
	}
	if (online < COLOR_BENCH_MIN_THR)
		return COLOR_BENCH_MIN_THR;
	if (online > COLOR_BENCH_MAX_THR)
		return COLOR_BENCH_MAX_THR;
	return online;
}

static void bench_fill_pattern(uint8_t *buf, size_t len, unsigned seed)
{
	uint32_t x = 0x9e3779b9U ^ (seed * 0x45d9f3bU);
	for (size_t i = 0; i < len; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		buf[i] = (uint8_t)x;
	}
}

static int bench_worker_fn(void *arg)
{
	struct bench_worker_arg *w = arg;
	struct bench_shared *s = w->shared;
	color_convertor_arg *carg =
		s->tc->has_arg ? (color_convertor_arg *)&s->tc->arg : NULL;
	int r = 0;
	/* Warm up caches and persistent hardware mappings before synchronized timing. */
	r = color_convertor_call_direct(s->conv, COLOR_BENCH_W, COLOR_BENCH_H,
					s->tc->from, w->src, s->tc->to, w->dst,
					carg);
	if (r)
		__atomic_compare_exchange_n(&s->error, &(int){ 0 }, r, false,
					    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
	if (__atomic_add_fetch(&s->ready, 1U, __ATOMIC_ACQ_REL) == s->nthreads)
		complete(&s->all_ready);
	(void)wait_for_completion_uninterruptible(&s->go);
	if (!__atomic_load_n(&s->error, __ATOMIC_ACQUIRE)) {
		for (unsigned iter = 0; iter < COLOR_BENCH_ITERS; iter++) {
			r = color_convertor_call_direct(
				s->conv, COLOR_BENCH_W, COLOR_BENCH_H,
				s->tc->from, w->src, s->tc->to, w->dst, carg);
			if (r) {
				int zero = 0;
				__atomic_compare_exchange_n(&s->error, &zero, r,
							    false,
							    __ATOMIC_ACQ_REL,
							    __ATOMIC_RELAXED);
				break;
			}
		}
	}
	if (__atomic_add_fetch(&s->done, 1U, __ATOMIC_ACQ_REL) == s->nthreads)
		complete(&s->all_done);
	return 0;
}

static uint64_t ticks_to_ns(uint64_t ticks)
{
	uint64_t freq = timer_read_freq();
	if (!freq)
		return 0;
	return (ticks / freq) * 1000000000ULL +
	       ((ticks % freq) * 1000000000ULL) / freq;
}

static int bench_verify_case(color_convertor *conv, const struct bench_case *tc,
			     uint8_t *src, uint8_t *dst, uint8_t *ref)
{
	size_t slen, dlen;
	color_convertor_arg *carg =
		tc->has_arg ? (color_convertor_arg *)&tc->arg : NULL;
	int r;
	if (!color_image_size(tc->from, COLOR_BENCH_W, COLOR_BENCH_H, &slen) ||
	    !color_image_size(tc->to, COLOR_BENCH_W, COLOR_BENCH_H, &dlen))
		return EOVERFLOW;
	bench_fill_pattern(src, slen, 0x100U + (unsigned)tc->from);
	memset(dst, 0xa5, dlen);
	memset(ref, 0x5a, dlen);
	r = color_convert_reference(COLOR_BENCH_W, COLOR_BENCH_H, tc->from, src,
				    tc->to, ref, carg);
	if (r)
		return r;
	r = color_convertor_call_direct(conv, COLOR_BENCH_W, COLOR_BENCH_H,
					tc->from, src, tc->to, dst, carg);
	if (r)
		return r;
	if (memcmp(dst, ref, dlen) != 0)
		return EIO;
	return 0;
}

static int bench_measure_case(color_convertor *conv,
			      const struct bench_case *tc, unsigned nthreads,
			      uint8_t *srcs[COLOR_BENCH_MAX_THR],
			      uint8_t *dsts[COLOR_BENCH_MAX_THR],
			      uint64_t *elapsed_ns)
{
	struct bench_shared shared = {
		.conv = conv,
		.tc = tc,
		.nthreads = nthreads,
		.all_ready = completion_initiator("color-bench-ready"),
		.go = completion_initiator("color-bench-go"),
		.all_done = completion_initiator("color-bench-done"),
	};
	struct bench_worker_arg wargs[COLOR_BENCH_MAX_THR];
	struct task *threads[COLOR_BENCH_MAX_THR] = { 0 };
	unsigned started = 0;
	uint64_t t0, t1;
	int err;
	for (unsigned i = 0; i < nthreads; i++) {
		wargs[i] = (struct bench_worker_arg){
			.shared = &shared,
			.src = srcs[i],
			.dst = dsts[i],
		};
		threads[i] = task_create_kernel_ex("color-bench",
						   bench_worker_fn, &wargs[i],
						   TASK_PRIORITY_DEFAULT,
						   false);
		if (!threads[i])
			break;
		if (task_start(threads[i]) != 0) {
			threads[i] = NULL;
			break;
		}
		started++;
	}
	if (started != nthreads) {
		int fail = ENOMEM;
		__atomic_store_n(&shared.error, fail, __ATOMIC_RELEASE);
		complete_all(&shared.go);
		for (unsigned i = 0; i < started; i++) {
			int code = 0;
			(void)task_join(threads[i], &code);
		}
		return ENOMEM;
	}
	(void)wait_for_completion_uninterruptible(&shared.all_ready);
	t0 = timer_read_tick();
	complete_all(&shared.go);
	(void)wait_for_completion_uninterruptible(&shared.all_done);
	t1 = timer_read_tick();
	for (unsigned i = 0; i < nthreads; i++) {
		int code = 0;
		(void)task_join(threads[i], &code);
	}
	err = __atomic_load_n(&shared.error, __ATOMIC_ACQUIRE);
	if (err)
		return err;
	*elapsed_ns = ticks_to_ns(t1 >= t0 ? t1 - t0 : 0);
	if (*elapsed_ns == 0)
		*elapsed_ns = 1;
	return 0;
}

static int color_convertor_benchmark_locked(void)
{
	color_convertor *all[64];
	struct bench_result results[COLOR_BENCH_MAX_CANDS];
	size_t total, cand_count = 0;
	unsigned nthreads;
	uint8_t *srcs[COLOR_BENCH_MAX_THR] = { 0 };
	uint8_t *dsts[COLOR_BENCH_MAX_THR] = { 0 };
	uint8_t *ref = NULL;
	size_t buf_bytes = COLOR_BENCH_PIXELS * 4U;
	int r = 0;

	if (!sched_can_block())
		return EAGAIN;
	color_convertor_init();
	total = color_convertor_list(all, NULL, ARRAYLEN(all));
	for (size_t i = 0; i < total && cand_count < COLOR_BENCH_MAX_CANDS;
	     i++) {
		if (!all[i] || !(all[i]->flags & COLOR_CONVERTOR_FLAG_BENCH))
			continue;
		results[cand_count++] = (struct bench_result){ .conv = all[i] };
	}
	if (!cand_count)
		return 0;

	nthreads = bench_thread_count();
	ref = malloc(buf_bytes);
	if (!ref)
		return ENOMEM;
	for (unsigned i = 0; i < nthreads; i++) {
		srcs[i] = malloc(buf_bytes);
		dsts[i] = malloc(buf_bytes);
		if (!srcs[i] || !dsts[i]) {
			r = ENOMEM;
			goto out;
		}
		bench_fill_pattern(srcs[i], buf_bytes, i + 1U);
	}

	for (size_t c = 0; c < cand_count; c++) {
		struct bench_result *res = &results[c];
		for (size_t k = 0; k < ARRAYLEN(bench_cases); k++) {
			const struct bench_case *tc = &bench_cases[k];
			uint64_t ns = 0;
			int vr;
			if (res->conv->is_accept &&
			    !res->conv->is_accept(res->conv, tc->from, tc->to))
				continue;
			vr = bench_verify_case(res->conv, tc, srcs[0], dsts[0],
					       ref);
			if (vr == ENOTSUP || vr == EBUSY)
				continue;
			if (vr != 0) {
				log_error("%s failed correctness on %s (%s)",
					  res->conv->name ?: "unknown",
					  tc->label, strerror(vr));
				res->failed = true;
				break;
			}
			vr = bench_measure_case(res->conv, tc, nthreads, srcs,
						dsts, &ns);
			if (vr == ENOTSUP || vr == EBUSY)
				continue;
			if (vr != 0) {
				log_error("%s failed timing on %s (%s)",
					  res->conv->name ?: "unknown",
					  tc->label, strerror(vr));
				res->failed = true;
				break;
			}
			res->total_ns += ns;
			res->total_pixels += (uint64_t)nthreads *
					     COLOR_BENCH_ITERS *
					     COLOR_BENCH_PIXELS;
			res->cases_ok++;
		}
		if (!res->failed && res->cases_ok > 0 && res->total_ns > 0)
			res->mpix_per_sec =
				(res->total_pixels * 1000ULL) / res->total_ns;
	}

	/* Sort passing backends descending by multi-threaded throughput (MPix/s). */
	for (size_t i = 1; i < cand_count; i++) {
		struct bench_result key = results[i];
		size_t j = i;
		while (j > 0) {
			bool prev_ok = !results[j - 1].failed &&
				       results[j - 1].cases_ok > 0;
			bool key_ok = !key.failed && key.cases_ok > 0;
			bool swap = (!prev_ok && key_ok) ||
				    (prev_ok && key_ok &&
				     results[j - 1].mpix_per_sec <
					     key.mpix_per_sec);
			if (!swap)
				break;
			results[j] = results[j - 1];
			j--;
		}
		results[j] = key;
	}

	log_info("ranked %zu backends (%u threads, %ux%u x %u iters)",
		 cand_count, nthreads, COLOR_BENCH_W, COLOR_BENCH_H,
		 COLOR_BENCH_ITERS);
	uint64_t next_prio = COLOR_BENCH_PRIO_BASE;
	uint64_t skip_prio = COLOR_BENCH_PRIO_SKIP;
	for (size_t i = 0; i < cand_count; i++) {
		struct bench_result *res = &results[i];
		const char *name = res->conv->name ?: "unknown";
		uint64_t prio;
		if (res->failed) {
			prio = COLOR_BENCH_PRIO_BAD;
			(void)color_convertor_set_priority(res->conv, prio);
			log_warn("  %-8s FAIL -> prio 0x%llx", name,
				 (unsigned long long)prio);
		} else if (res->cases_ok == 0) {
			prio = skip_prio;
			skip_prio += 0x10ULL;
			(void)color_convertor_set_priority(res->conv, prio);
			log_debug("  %-8s SKIP (unsupported) -> prio 0x%llx",
				  name, (unsigned long long)prio);
		} else {
			prio = next_prio;
			next_prio += COLOR_BENCH_PRIO_STEP;
			(void)color_convertor_set_priority(res->conv, prio);
			log_debug(
				"  %-8s PASS %4llu MPix/s (%u/%zu cases, %llu us) -> prio 0x%llx",
				name, (unsigned long long)res->mpix_per_sec,
				res->cases_ok, ARRAYLEN(bench_cases),
				(unsigned long long)(res->total_ns / 1000ULL),
				(unsigned long long)prio);
		}
	}
	color_bench_publish_results(results, cand_count, nthreads);

out:
	free(ref);
	for (unsigned i = 0; i < nthreads; i++) {
		free(srcs[i]);
		free(dsts[i]);
	}
	return r;
}

int color_convertor_benchmark_now(void)
{
	int r;
	if (!sched_can_block())
		return EAGAIN;
	(void)mutex_lock_uninterruptible(&color_bench_lock);
	r = color_convertor_benchmark_locked();
	mutex_unlock(&color_bench_lock);
	return r;
}

static void color_bench_work_fn(work_struct *work)
{
	(void)work;
	(void)color_convertor_benchmark_now();
}

void color_convertor_schedule_benchmark(void)
{
	if (!sched_is_enabled() || !timer_is_initialized())
		return;
	if (selftest_requested() || !kernel_boot_completed())
		return;
	if (!__atomic_load_n(&color_bench_work_ready, __ATOMIC_ACQUIRE))
		return;
	(void)schedule_delayed_work(&color_bench_work, 200);
}

static void color_convertor_probe_init(void)
{
	if (selftest_requested())
		return;
	INIT_DELAYED_WORK(&color_bench_work, color_bench_work_fn);
	__atomic_store_n(&color_bench_work_ready, true, __ATOMIC_RELEASE);
	(void)schedule_delayed_work(&color_bench_work, 200);
}
REGISTER_PROBE_INIT(color_convertor_probe_init);
