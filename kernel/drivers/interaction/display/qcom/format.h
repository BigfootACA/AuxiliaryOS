/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_FORMAT_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_FORMAT_H

#include<kernel/video/color.h>

typedef struct qcom_mdp_format{
	uint32_t src_format;
	uint32_t unpack;
	uint8_t bytes;
	bool alpha;
}qcom_mdp_format;

extern int qcom_mdp_format_from_color(color_format format,qcom_mdp_format*result);
extern uint32_t qcom_mdp_size(uint32_t width,uint32_t height);

#endif
