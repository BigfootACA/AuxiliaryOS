/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Qualcomm SDE rotator platform driver and blit2d backend glue.
 */

#define TAG "qcom-sde-rot"
#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task-api.h>
#include"qcom-rot-hw.h"
#include"qcom-rot-private.h"

static qcom_sde_rotator*rot_singleton;

qcom_sde_rotator*qcom_sde_rotator_instance(void){
	return rot_singleton;
}

bool qcom_sde_rotator_hw_ready(void){
	return rot_singleton&&rot_singleton->ready;
}

/* Guards rot_singleton against removal, and every rotator's users. */
static spinlock rot_users_lock=spinlock_initiator;

static bool qcom_rot_hold_locked(qcom_sde_rotator*rot){
	if(!rot||!rot->ready)return false;
	rot->users++;
	return true;
}

bool qcom_sde_rotator_hold(qcom_sde_rotator*rot){
	uintn_t flags=spinlock_lock_irqsave(&rot_users_lock);
	bool held=qcom_rot_hold_locked(rot);
	spinlock_unlock_irqrestore(&rot_users_lock,flags);
	return held;
}

qcom_sde_rotator*qcom_sde_rotator_get(void){
	uintn_t flags=spinlock_lock_irqsave(&rot_users_lock);
	qcom_sde_rotator*rot=qcom_rot_hold_locked(rot_singleton)?rot_singleton:NULL;
	spinlock_unlock_irqrestore(&rot_users_lock,flags);
	return rot;
}

void qcom_sde_rotator_put(qcom_sde_rotator*rot){
	if(!rot)return;
	uintn_t flags=spinlock_lock_irqsave(&rot_users_lock);
	/* Woken under the lock: the rotator may be freed once it is let go. */
	if(!--rot->users)wait_queue_wake_all(&rot->idle);
	spinlock_unlock_irqrestore(&rot_users_lock,flags);
}

void qcom_sde_rotator_drain(qcom_sde_rotator*rot){
	uintn_t flags=spinlock_lock_irqsave(&rot_users_lock);
	if(rot_singleton==rot)rot_singleton=NULL;
	rot->ready=false;
	if(rot->users){
		(void)wait_queue_wait_guarded_irqsave_timeout(&rot->idle,&rot_users_lock,&flags,1000);
		if(rot->users){
			spinlock_unlock_irqrestore(&rot_users_lock,flags);
			log_error("removal waits for a job the rotator has not finished");
			flags=spinlock_lock_irqsave(&rot_users_lock);
		}
		while(rot->users)(void)wait_queue_wait_guarded_irqsave_uninterruptible(&rot->idle,&rot_users_lock,&flags);
	}
	spinlock_unlock_irqrestore(&rot_users_lock,flags);
}

static void qcom_rot_disable_clocks(qcom_sde_rotator*rot){
	if(unlikely(!rot||!rot->clocks_on))return;
	for(unsigned i=rot->clock_count;i;i--)
		clk_disable_unprepare(rot->clocks[i-1]);
	rot->clocks_on=false;
}

static bool qcom_rot_irq_handler(unsigned irq,void*arg){
	qcom_sde_rotator*rot=arg;
	uintn_t flags;
	uint32_t status;
	(void)irq;
	if(unlikely(!rot))return false;
	/* Read under the lock: a late handler then sees the status of no job but the one awaited. */
	flags=spinlock_lock_irqsave(&rot->irq_lock);
	status=mmio_read32(rot->mdp+QCOM_ROT_REG_INTR_STATUS);
	if(status&QCOM_ROT_INTR_WB0_DONE){
		mmio_write32(rot->mdp+QCOM_ROT_REG_INTR_CLEAR,QCOM_ROT_INTR_WB0_DONE);
		/* Cleared here, the status no longer tells a job given up on that it ended. */
		__atomic_store_n(&rot->ended,true,__ATOMIC_RELEASE);
		if(rot->active){
			rot->active=false;
			rot->job_error=false;
			complete(&rot->job_done);
		}
	}
	spinlock_unlock_irqrestore(&rot->irq_lock,flags);
	return status&QCOM_ROT_INTR_WB0_DONE;
}

#ifdef CONFIG_SELFTEST
void qcom_rot_test_irq(qcom_sde_rotator*rot){
	(void)qcom_rot_irq_handler(0,rot);
}
#endif

static int qcom_rot_release(qcom_sde_rotator*rot){
	int r=0;
	if(!rot)return 0;
	qcom_sde_rotator_drain(rot);
	if(rot->irq)(void)irq_unregister_handler(rot->irq,qcom_rot_irq_handler,rot);
	if(rot->supply&&rot->supply_on){
		if((r=regulator_disable(rot->supply))!=0)return r;
		rot->supply_on=false;
	}
	qcom_rot_disable_clocks(rot);
	for(unsigned i=0;i<rot->clock_count;i++)clk_put(rot->clocks[i]);
	rot->clock_count=0;
	if(rot->supply)regulator_put(rot->supply),rot->supply=NULL;
	return r;
}

static int qcom_rot_probe(device*dev){
	/*
	 * qcom-rot-hw.c programs the r1 layout (sde_rotator_r1_hwio.h), which downstream
	 * uses for mdss 1.0.7 only. From mdss 3.0 on it drives the r3 block at another
	 * offset, and there these writes land in the display controller. Touch nothing
	 * until r3 is implemented.
	 */
	dev_warn(dev,"rotator hardware version not supported");
	RET(ENODEV);
}

#ifdef CONFIG_SELFTEST
int qcom_rot_test_probe(device*dev){
	return qcom_rot_probe(dev);
}
#endif

static int qcom_rot_remove(device*dev){
	qcom_sde_rotator*rot=dev?dev->data:NULL;
	if(!rot)return EINVAL;
	return qcom_rot_release(rot);
}

static const of_match qcom_sde_rot_of_match[]={
	{"qcom,sde_rotator",NULL},
	{NULL,NULL},
};

static driver qcom_sde_rot_driver={
	.id="qcom-sde-rot",
	.name="Qualcomm SDE rotator",
	.type=DRIVER_INTC,
	.data_size=sizeof(qcom_sde_rotator),
	.probe=qcom_rot_probe,
	.remove=qcom_rot_remove,
	.of=(of_match*)qcom_sde_rot_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_sde_rot_driver);
