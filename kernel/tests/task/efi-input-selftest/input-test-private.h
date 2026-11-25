/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_EFI_INPUT_PRIVATE_H
#define KERNEL_TESTS_EFI_INPUT_PRIVATE_H

#include"../../../uefi/providers/input/input-private.h"
#include"../../../uefi/providers/input/keyboard-map.h"
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

typedef enum efi_input_test_runtime{
	EFI_INPUT_TEST_A,
	EFI_INPUT_TEST_B,
	EFI_INPUT_TEST_RUNTIME_COUNT,
}efi_input_test_runtime;

typedef enum efi_input_test_device{
	EFI_INPUT_TEST_KEYBOARD,
	EFI_INPUT_TEST_MOUSE,
	EFI_INPUT_TEST_TABLET,
	EFI_INPUT_TEST_TOUCHPAD,
	EFI_INPUT_TEST_MULTITOUCH,
	EFI_INPUT_TEST_PRESSURE_PAD,
	EFI_INPUT_TEST_UNTRACKED_PAD,
	EFI_INPUT_TEST_JOYSTICK,
	EFI_INPUT_TEST_ACCELEROMETER,
	EFI_INPUT_TEST_DEVICE_COUNT,
}efi_input_test_device;

typedef enum efi_input_test_argument{
	EFI_INPUT_TEST_STATE_OFFSET=64,
	EFI_INPUT_TEST_TOGGLE_OFFSET=128,
}efi_input_test_argument;

typedef struct efi_input_test_context{
	efi_domain*domains[EFI_INPUT_TEST_RUNTIME_COUNT];
	uintn_t pages[EFI_INPUT_TEST_RUNTIME_COUNT];
	uintn_t readonly;
	input_dev*devices[EFI_INPUT_TEST_DEVICE_COUNT];
	input_endpoint*endpoints[EFI_INPUT_TEST_DEVICE_COUNT];
	uint64_t ids[EFI_INPUT_TEST_DEVICE_COUNT];
	efi_input_device*views[EFI_INPUT_TEST_RUNTIME_COUNT][EFI_INPUT_TEST_DEVICE_COUNT];
	unsigned led_calls;
	unsigned led_mask;
}efi_input_test_context;

extern bool efi_input_test_check(bool success,const char*description);
extern bool efi_input_test_prepare(efi_input_test_context*context);
extern void efi_input_test_cleanup(efi_input_test_context*context);
extern void efi_input_test_destroy(efi_domain*domain);
extern efi_input_device*efi_input_test_find(efi_domain*domain,uint64_t id,uint64_t generation);
extern bool efi_input_test_settle(efi_input_test_context*context,efi_input_test_device device);
extern bool efi_input_test_sync(efi_input_test_context*context,efi_input_test_device device);
extern void efi_input_test_hold(efi_input_test_context*context,efi_input_test_device device);
extern void efi_input_test_release(efi_input_test_context*context,efi_input_test_device device);
extern efi_input_interface efi_input_test_interface(efi_input_method method);
extern efi_status efi_input_test_call(
	efi_input_test_context*context,efi_input_test_runtime runtime,efi_input_test_device device,efi_input_method method,uintn_t argument
);
extern efi_status efi_input_test_read(
	efi_input_test_context*context,efi_input_test_runtime runtime,efi_input_test_device device,efi_input_method method,void*output,size_t size
);
extern bool efi_input_test_reset(
	efi_input_test_context*context,efi_input_test_runtime runtime,efi_input_test_device device,efi_input_method method
);
extern void efi_input_test_keyboard(efi_input_test_context*context);
extern void efi_input_test_layout(efi_input_test_context*context);
extern void efi_input_test_pointer(efi_input_test_context*context);
extern void efi_input_test_pointer_queues(efi_input_test_context*context);
extern void efi_input_test_multitouch(efi_input_test_context*context);
extern void efi_input_test_isolation(efi_input_test_context*context);
extern void efi_input_test_hotplug(efi_input_test_context*context);

#endif
