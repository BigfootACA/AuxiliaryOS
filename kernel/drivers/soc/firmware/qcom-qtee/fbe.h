/* SPDX-License-Identifier: GPL-2.0-only */
/* The read-only Android userdata's CE unlock, as /system/storage/AndroidData publishes it. */
#ifndef KERNEL_QCOM_QTEE_FBE_H
#define KERNEL_QCOM_QTEE_FBE_H
#include<stdbool.h>
#include<kernel/ipc/ipcbus.h>

/* "uninitialized", "locked", "unlocked", "error" or "stopped": the State property. */
extern const char*qcom_fbe_state(void);
/* Whether a caller may Unlock: root, the kernel, or a member of the mount group. */
extern bool qcom_fbe_unlock_allowed(const ipcbus_kread*caller);
/* Unlock CE with a decimal PIN; EBUSY while another unlock runs, EALREADY once unlocked. */
extern int qcom_fbe_unlock(const char*pin);
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Replaces the TEE unlock for tests; NULL uses the TEE. */
extern int(*qcom_fbe_test_unlock)(const char*pin);
/* Called first thing in the unlock, on the task that runs it. */
extern void(*qcom_fbe_test_unlock_enter)(void);
/* Publish or withdraw the ipcbus interface without a userdata mount; EBUSY when one owns it. */
extern int qcom_fbe_test_bus(bool publish);
struct gendisk;
extern int qcom_fbe_test_stage(struct gendisk*disk,int(*unlock_fn)(const char*pin));
extern void qcom_fbe_test_reset(void);
#endif
#endif
