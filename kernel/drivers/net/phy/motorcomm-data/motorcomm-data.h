/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_NET_PHY_MOTORCOMM_DATA_MOTORCOMM_DATA_H
#define KERNEL_DRIVERS_NET_PHY_MOTORCOMM_DATA_MOTORCOMM_DATA_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/initdata.h>

typedef struct yt_tune{
	uint16_t reg;
	uint16_t clear;
	uint16_t set;
}yt_tune;

typedef struct yt_tuning{
	const char*name;
	const yt_tune*entries;
	size_t count;
}yt_tuning;

#define REGISTER_YT_TUNING(_tuning) \
	INITDATA(yt_tuning_##_tuning,INITDATA_PHY_TUNING,&(_tuning))

#endif
