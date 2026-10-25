/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USER_LVGL_BENCHMARK_REPORT_H
#define _USER_LVGL_BENCHMARK_REPORT_H
#include"bench.h"

extern void lvgl_bench_report_text(const lvgl_bench_report*report);
extern int lvgl_bench_report_json(const lvgl_bench_report*report,const char*path);
#endif
