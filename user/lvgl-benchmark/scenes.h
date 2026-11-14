/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USER_LVGL_BENCHMARK_SCENES_H
#define _USER_LVGL_BENCHMARK_SCENES_H
#include<stdbool.h>
#include<stdint.h>

typedef struct lvgl_bench_case{
	const char*name;
	int(*create)(void);
	uint32_t time_ms;
	uint32_t weight;
}lvgl_bench_case;

extern const lvgl_bench_case lvgl_bench_cases[];

unsigned lvgl_bench_case_count(void);
int lvgl_bench_case_load(unsigned index,bool opa);
#endif
