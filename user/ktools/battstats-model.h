/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef BATTSTATS_MODEL_H
#define BATTSTATS_MODEL_H

#include<app-accounting.h>
#include<ipcbus.h>

#define BATTSTATS_MAX_MW 100000U
#define BATTSTATS_MAX_INTERVAL_MS 2500U
#define BATTSTATS_MAX_POWER_UW 1000000000U

typedef struct battstats_sample{
	uint64_t ms,battery_uw,backlight_uw,busy_ms,app_ms[APP_CPU_MAX_UIDS];
}battstats_sample;

typedef struct battstats_energy{
	uint64_t battery_uj,cpu_uj,backlight_uj,other_uj,app_uj[APP_CPU_MAX_UIDS];
	bool capped;
}battstats_energy;

extern int battstats_gauge(ipcbus_view values,uint64_t*power);
extern int battstats_offline(ipcbus_view values);
extern int battstats_backlight(int64_t max,int64_t actual,bool on,unsigned mw,uint64_t*power);
extern int battstats_interval(const battstats_sample*a,const battstats_sample*b,
	size_t count,unsigned cpu_mw,battstats_energy*out);

#endif
