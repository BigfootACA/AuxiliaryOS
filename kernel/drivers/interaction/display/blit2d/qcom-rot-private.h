/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_BLIT2D_QCOM_ROT_PRIVATE_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_BLIT2D_QCOM_ROT_PRIVATE_H

#include<defines.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/interaction/display/blit2d.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>

typedef struct qcom_sde_rotator{
	device*dev;
	uint8_t*mdp;
	uint8_t*vbif;
	size_t mdp_len;
	size_t vbif_len;
	clk*clocks[5];
	regulator*supply;
	mutex job_lock;
	completion job_done;
	unsigned clock_count;
	unsigned irq;
	bool clocks_on;
	bool supply_on;
	bool ready;
	bool job_error;
}qcom_sde_rotator;

extern qcom_sde_rotator*qcom_sde_rotator_instance(void);
extern bool qcom_sde_rotator_hw_ready(void);
extern int blit2d_qcom_rot_engine_register(void);

#endif
