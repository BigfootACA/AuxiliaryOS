/* SPDX-License-Identifier: GPL-2.0-only */
/* The read-only Android userdata's CE unlock, as /system/storage/AndroidData publishes it. */
#ifndef KERNEL_QCOM_QTEE_FBE_H
#define KERNEL_QCOM_QTEE_FBE_H
#include<stdbool.h>
#include<kernel/ipc/ipcbus.h>

#define FBE_IPCBUS_PATH "/system/storage/AndroidData"

/* What this boot may do with userdata beyond reading it; every one is off by default. */
typedef enum qcom_fbe_option{
	QCOM_FBE_VHDX_SCAN,     /* map the VHDX files on it as disks */
	QCOM_FBE_KEY_HANDOFF,   /* hand its wrapped keys to the next OS */
	QCOM_FBE_NEXT_OS_WRITE, /* let that OS write the blocks of the mapped VHDX files */
	QCOM_FBE_OPTIONS,
}qcom_fbe_option;
/* Who decided: nobody, the boot parameter, the saved setting or an administrator. */
typedef enum qcom_fbe_source{
	QCOM_FBE_OFF,
	QCOM_FBE_BOOT,
	QCOM_FBE_CONFIG,
	QCOM_FBE_RUNTIME,
}qcom_fbe_source;
/*
 * by is QCOM_FBE_CONFIG or QCOM_FBE_RUNTIME, and the caller checked who asks. EPERM where the boot
 * parameter says 0 or next-os-write lacks key-handoff, EBUSY once a handoff started or while dm changes.
 */
extern int qcom_fbe_option_set(qcom_fbe_option which,bool on,qcom_fbe_source by);
extern bool qcom_fbe_option_get(qcom_fbe_option which,qcom_fbe_source*source);
/* Options, Enable, Disable, Scan and Changed at FBE_IPCBUS_PATH. */
extern int qcom_fbe_options_register(void);
extern void qcom_fbe_options_unregister(void);
/* Take part in every handoff from now on, to fill or clear the key page; Options shows a failure. */
extern int qcom_fbe_handoff_register(void);
/* A handoff has the keys: no unlock and no other choice until it is over. */
extern bool qcom_fbe_frozen(void);
/* The userdata was mounted or unlocked. */
extern void qcom_fbe_state_changed(void);
/* It went away: wipes the key page and fails a handoff under way. Called with the userdata lock. */
extern void qcom_fbe_keys_gone(void);
/* From the userdata view, for the options. fill_keys() answers EBUSY while an unlock runs. */
extern bool qcom_fbe_mounted(void);
extern int qcom_fbe_fill_keys(void);
extern void qcom_fbe_writable_clear(void);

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
/* Every option off again; those in boot_off (1<<option) as with the boot parameter 0. */
extern void qcom_fbe_test_options(unsigned boot_off);
/* The key page's part of a handoff: prepare and drain it, or give it up. */
extern int qcom_fbe_test_handoff(bool begin);
/* Fills the page in place of the userdata view; NULL uses the view. */
extern int(*qcom_fbe_test_fill)(void);
/* Nonzero: what taking part in the handoffs fails with. */
extern int qcom_fbe_test_join;
#endif
#endif
