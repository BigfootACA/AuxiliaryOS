/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The gamepad microcontroller's driver state, shared with its selftest. */
#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_MCU_GAMEPAD_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_MCU_GAMEPAD_H
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/tty/serdev.h>
#include"mcu-gamepad-proto.h"

typedef struct mcu_poweroff mcu_poweroff;

typedef struct mcu_gamepad{
	device*dev;
	struct serdev_device*serdev;
	input_dev input;
	/* The node whose default and sleep states power the MCU. */
	of_node power;
	unsigned baud;
	/*
	 * Guards the protocol, the input reports and quiet. A mutex: receive
	 * runs in process context, and reports are dispatched with interrupts on.
	 */
	mutex rx_lock;
	mcu_proto proto;
	completion hello;
	work_struct answer_work;
	/* 100 ms without a valid frame while configured. */
	delayed_work silence;
	/* Made at probe; handed to a failing power-off, or freed by the stop. */
	mcu_poweroff*off;
	/* Quiet: nothing is reported, parsed or answered (stop, suspend). */
	bool quiet,opened,input_registered,configured;
	/* A suspend's close, or its sleep, failed: the next resume retries them first. */
	bool close_pending,sleep_pending;
	/* Counts, for the selftest and the log. */
	uint64_t hellos,reports,silences;
}mcu_gamepad;

/* Every key released, every axis at its neutral value, then a sync; it cannot fail. */
extern void mcu_gamepad_quiesce(mcu_gamepad*pad);
/* AuxOS has no system suspend yet; these are written now and tested. */
extern int mcu_gamepad_suspend(mcu_gamepad*pad);
extern int mcu_gamepad_resume(mcu_gamepad*pad);
#ifdef CONFIG_FULL_SELFTEST
/* Selftest only: bytes straight to the driver's receive, as a report racing a suspend would arrive. */
extern size_t mcu_gamepad_test_receive(mcu_gamepad*pad,const uint8_t*data,size_t count);
/* Selftest only: the probe's power-off allocation fails. */
extern void mcu_gamepad_test_fail_alloc(bool fail);
/* Selftest only: a probe that meets a held client waits there until a power-off finishes. */
extern void mcu_gamepad_test_wait_poweroff(bool wait);
/* Selftest only: such a probe waits after its check instead, so the power-off finishes after it. */
extern void mcu_gamepad_test_wait_after_check(bool wait);
#endif
#endif
