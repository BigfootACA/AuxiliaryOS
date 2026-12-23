/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_DRIVERS_USB_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_DRIVERS_USB_SELFTEST_PRIVATE_H

extern void test_usb_adb_shell(void);

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/fs/filesystem.h>
#include<kernel/usb/usb.h>

extern const uint8_t test_device_descriptor[18];
extern const uint8_t test_second_config_descriptor[25];
extern const uint8_t test_config_descriptor[73];
extern const uint8_t test_report_descriptor[6];

typedef struct usb_test_state{
	usb_hcd hcd;
	uint8_t bulk_data[64];
	size_t bulk_length;
	uint8_t address;
	uint8_t configuration;
	uint8_t alternate;
	bool fail_next;
	int next_status;
	unsigned starts;
	unsigned stops;
	unsigned resets;
	unsigned device_allocs;
	unsigned device_frees;
	unsigned controls;
	unsigned clear_halts;
	unsigned bulks;
	unsigned interrupts;
	unsigned isochronous;
	bool iso_overflow;
	uint16_t string_langid;
	unsigned language_requests;
	int string_error;
	bool malformed_language;
	bool empty_language;
	bool hold_submit;
	completion submit_entered;
	completion submit_release;
}usb_test_state;

extern size_t usb_passed;
extern size_t usb_failed;
extern unsigned probes[2];
extern unsigned disconnects[2];
extern bool probe_lifecycle_test;
extern int probe_unregister_result;
extern int probe_device_remove_result;
extern const usb_hcd_ops test_hcd_ops;
extern usb_driver vendor_driver;
extern usb_driver hid_driver;
extern void usb_check(bool ok,const char*what);
#define passed usb_passed
#define failed usb_failed
#define check usb_check
extern void completed(usb_urb*urb);
extern void test_gadget_framework(void);
extern void test_usb_composite_functions(void);
extern void test_usb_fastboot_bridge(void);
extern void test_usb_adb_protocol(void);
struct adb_state;
extern int adb_test_authorize(struct adb_state *state, uint64_t id, bool allow);
extern void test_usb_adb_auth_retry(void);
extern void test_usb_adb_halt(void);
#ifndef CONFIG_AUXINSTALL_ENFORCING
extern void test_usb_adb_unroot(void);
#endif
extern void test_usb_rndis_protocol(void);
extern void test_usb_rndis_lifecycle(void);
extern void test_usb_ncm_lifecycle(void);
extern void test_usb_cdc_tx(void);
extern void test_dwc3_run_stop_preserves_speed(void);
extern void test_dwc3_restart_preserves_speed(void);
extern void test_dwc3_restart_caps_speed(void);
extern void test_dwc3_reset_setup_transfer(void);
extern void test_dwc3_qcom_glue(void);
extern void test_dwc3_usb2_lpm_create(void);
extern void test_dwc3_core_reset_clocks(void);
extern void test_dwc3_command_recovery(void);
extern void dwc3_test_role_gadget_regs(uint8_t*regs);
extern int dwc3_test_role_gadget_bind(usb_gadget*gadget,usb_gadget_driver*driver);
extern void test_dwc3_ep0_zlp(void);
extern void test_dwc3_setup_watch(void);
extern void test_usb_role_binding(void);
#ifdef CONFIG_FULL_SELFTEST
extern void test_usb_hcd_release_lifetime(void);
#endif
extern void test_usb_urb_lifecycle(usb_test_state*state,usb_device*udev);
extern file*test_usbfs_abi(usb_test_state*state,usb_device*udev);

#endif
