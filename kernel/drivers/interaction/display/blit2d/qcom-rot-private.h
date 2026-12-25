/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_BLIT2D_QCOM_ROT_PRIVATE_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_BLIT2D_QCOM_ROT_PRIVATE_H

#include<defines.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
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
	spinlock irq_lock;
	bool active;                    /* a job's interrupt is awaited (irq_lock) */
	bool ended;                     /* the handler saw the last started job end (irq_lock) */
	unsigned users;                 /* operations a removal waits for */
	wait_queue idle;
}qcom_sde_rotator;

/* Hold a rotator while using it: false or NULL once it takes no new work. */
extern bool qcom_sde_rotator_hold(qcom_sde_rotator*rot);
extern qcom_sde_rotator*qcom_sde_rotator_get(void);
extern void qcom_sde_rotator_put(qcom_sde_rotator*rot);
/* Takes no new work, and returns once the last holder is gone. */
extern void qcom_sde_rotator_drain(qcom_sde_rotator*rot);

#ifdef CONFIG_SELFTEST
/* Runs once a job's wait has given up, before the status is looked at. */
extern void(*qcom_rot_test_timeout_hook)(qcom_sde_rotator*rot);
/* Runs once a job is taken for still running, before the rotator is given up on. */
extern void(*qcom_rot_test_abandon_hook)(qcom_sde_rotator*rot);
extern int qcom_rot_test_run(qcom_sde_rotator*rot);
extern void qcom_rot_test_irq(qcom_sde_rotator*rot);
extern int qcom_rot_test_probe(device*dev);
#endif

extern qcom_sde_rotator*qcom_sde_rotator_instance(void);
extern bool qcom_sde_rotator_hw_ready(void);
extern int blit2d_qcom_rot_engine_register(void);

#endif
