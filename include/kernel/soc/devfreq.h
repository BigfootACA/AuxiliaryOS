/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SOC_DEVFREQ_H
#define _KERNEL_SOC_DEVFREQ_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/soc/dvfs.h>

typedef struct device device;
typedef struct devfreq devfreq;
typedef struct thermal_cooling_device thermal_cooling_device;

typedef struct devfreq_dev_status{
	uint64_t busy_time,total_time,current_frequency;
}devfreq_dev_status;

typedef struct devfreq_dev_profile{
	const uint64_t*freq_table;
	size_t max_state;
	unsigned polling_ms;
	/* Target receives an exact OPP in Hz; all callbacks may sleep. */
	int(*target)(devfreq*df,uint64_t frequency);
	int(*get_cur_freq)(devfreq*df,uint64_t*frequency);
	int(*get_dev_status)(devfreq*df,devfreq_dev_status*status);
}devfreq_dev_profile;

typedef struct devfreq_governor{
	const char*name;
	int(*get_target_freq)(devfreq*df,uint64_t*frequency);
	bool polling;
}devfreq_governor;

extern devfreq*devfreq_add_device(device*dev,const devfreq_dev_profile*profile,
	const char*governor,void*data);
extern int devfreq_remove_device(devfreq*df);
extern void*devfreq_get_drvdata(devfreq*df);
extern int devfreq_set_governor(devfreq*df,const char*name);
extern int devfreq_set_limits(devfreq*df,uint64_t min,uint64_t max);
extern int devfreq_update(devfreq*df);
extern int devfreq_get_status(devfreq*df,dvfs_status*status);
extern const char*devfreq_path(devfreq*df);
extern thermal_cooling_device*devfreq_cooling_device(devfreq*df);
#endif
