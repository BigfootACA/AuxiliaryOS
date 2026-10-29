/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_NET_PHY_MOTORCOMM_DATA_MOTORCOMM_DATA_H
#define KERNEL_DRIVERS_NET_PHY_MOTORCOMM_DATA_MOTORCOMM_DATA_H

#include<defines.h>
#include<stdint.h>

#define YT8821_UTP_TUNING_COUNT 17

typedef struct yt_tune{
	uint16_t reg;
	uint16_t clear;
	uint16_t set;
}yt_tune;

extern const yt_tune yt8821_utp_tuning[YT8821_UTP_TUNING_COUNT];

#endif
