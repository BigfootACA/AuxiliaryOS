/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USER_LVGL_BENCHMARK_BENCH_H
#define _USER_LVGL_BENCHMARK_BENCH_H
#include<stdbool.h>
#include<stdint.h>

typedef struct lvgl_bench_scene_result{
	unsigned index;
	const char*name;
	bool opa;
	bool valid;
	uint32_t weight;
	uint32_t effective_weight;
	uint32_t samples;
	uint32_t cpu_percent;
	uint32_t fps;
	uint64_t render_us;
	uint64_t flush_us;
	uint64_t total_us;
	uint64_t cpu_us_per_frame;
	uint64_t runtime_us;
	uint64_t frames;
}lvgl_bench_scene_result;

typedef enum{
	LVGL_BENCH_MODE_ALL,
	LVGL_BENCH_MODE_SLOW,
}lvgl_bench_mode;

typedef struct lvgl_bench_report{
	const char*backend;
	const char*requested_backend;
	const char*mode;
	unsigned draw_units;
	unsigned width;
	unsigned height;
	unsigned repeats;
	const lvgl_bench_scene_result*scenes;
	unsigned count;
	bool valid;
	uint32_t cpu_percent;
	uint32_t fps;
	uint32_t weighted_fps;
	uint32_t opa_speed_percent;
	uint64_t render_us;
	uint64_t flush_us;
	uint64_t total_us;
	uint64_t elapsed_ms;
	uint64_t cpu_us_per_frame;
}lvgl_bench_report;

typedef void(*lvgl_bench_done_fn)(const lvgl_bench_report*report,void*opaque);

extern unsigned lvgl_bench_scene_count(void);
extern const char*lvgl_bench_scene_name(unsigned index);
extern int lvgl_bench_scene_find(const char*name);
extern const char*lvgl_bench_backend(void);
extern const char*lvgl_bench_requested_backend(void);
extern unsigned lvgl_bench_draw_units(void);
extern void lvgl_bench_freeze(void);
extern int lvgl_bench_start(unsigned first,unsigned count,unsigned repeats,
	lvgl_bench_mode mode,lvgl_bench_done_fn done,void*opaque);
#endif
