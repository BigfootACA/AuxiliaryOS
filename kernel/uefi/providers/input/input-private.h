/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_INPUT_PRIVATE_H
#define KERNEL_UEFI_INPUT_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../domain/key-notification.h"
#include"input-method.h"
#include<kernel/interaction/input/input-stream.h>
#include<efi/protocols/simple_pointer.h>
#include<efi/protocols/absolute_pointer.h>

#define EFI_INPUT_DEVICE_LIMIT 256U
#define EFI_INPUT_EVENT_CAPACITY 1024U
#define EFI_INPUT_KEY_CAPACITY 128U
#define EFI_INPUT_POINTER_CAPACITY 64U

typedef struct efi_input_state efi_input_state;
typedef struct efi_input_device efi_input_device;

typedef struct efi_input_relative_frame{
	int64_t delta[3];
	bool left;
	bool right;
}efi_input_relative_frame;

typedef struct efi_input_backing{
	efi_simple_text_input_protocol basic;
	efi_simple_text_input_ex_protocol extended;
	efi_simple_pointer_protocol relative;
	efi_simple_pointer_mode relative_mode;
	efi_absolute_pointer_protocol absolute;
	efi_absolute_pointer_mode absolute_mode;
	uint8_t path[128];
}efi_input_backing;

struct efi_input_device{
	list node;
	efi_input_state*state;
	input_record record;
	input_endpoint*endpoint;
	input_subscription*subscription;
	input_stream_state sample;
	input_stream_state reset_sample;
	uintn_t backing;
	uintn_t handle;
	uintn_t addresses[EFI_INPUT_INTERFACE_COUNT];
	uintn_t wait_handles[EFI_INPUT_INTERFACE_COUNT];
	efi_domain_event*wait_events[EFI_INPUT_INTERFACE_COUNT];
	uint64_t reset_sequence[EFI_INPUT_INTERFACE_COUNT];
	mutex lock;
	efi_key_notifications notifications;
	efi_key_data keys[EFI_INPUT_KEY_CAPACITY];
	unsigned key_head;
	unsigned key_count;
	unsigned basic_count;
	efi_key_toggle_state toggle;
	uint32_t modifiers;
	uint64_t layout_generation;
	uint8_t compose_next;
	efi_simple_pointer_mode relative_mode;
	efi_absolute_pointer_mode absolute_mode;
	efi_input_relative_frame relative_frames[EFI_INPUT_POINTER_CAPACITY];
	efi_absolute_pointer_state absolute_frames[EFI_INPUT_POINTER_CAPACITY];
	unsigned relative_head;
	unsigned relative_count;
	unsigned absolute_head;
	unsigned absolute_count;
	int64_t relative_pending[3];
	efi_absolute_pointer_state absolute_previous;
	int32_t touchpad_previous[2];
	unsigned primary_slot;
	int primary_tracking_id;
	unsigned touchpad_primary_slot;
	int touchpad_tracking_id;
	bool primary_valid;
	bool touchpad_primary_valid;
	bool previous_left;
	bool previous_right;
	bool touchpad_contact;
	bool keyboard;
	bool relative;
	bool absolute;
	bool touchpad_relative;
	bool absolute_multitouch;
	bool keyboard_error;
	bool relative_error;
	bool absolute_error;
	bool present;
};

struct efi_input_state{
	efi_domain*domain;
	list*devices;
	mutex devices_lock;
	uintn_t stubs;
	uint64_t inventory_generation;
	uint64_t key_generation;
	spinlock worker_lock;
	wait_queue worker_wait;
	task*worker;
	bool worker_present;
	bool worker_stopping;
	bool worker_pending;
#ifdef CONFIG_SELFTEST
	task*worker_test_owner;
	int worker_test_error;
	completion test_keyboard_ready;
#endif
};

static inline uintn_t efi_input_stub(efi_input_state*state,efi_input_method method){
	return state->stubs+(uintn_t)method*EFI_PROVIDER_STUB_SIZE;
}

static inline bool efi_input_record_key(const input_record*record,unsigned code){
	return code<=KEY_MAX&&(record->keybit[code/64U]&BIT(code%64U));
}

static inline bool efi_input_record_rel(const input_record*record,unsigned code){
	return code<=REL_MAX&&(record->relbit[code/64U]&BIT(code%64U));
}

static inline bool efi_input_record_abs(const input_record*record,unsigned code){
	return code<=ABS_MAX&&(record->absbit[code/64U]&BIT(code%64U));
}

static inline bool efi_input_pressed(const efi_input_device*device,unsigned code){
	return code<=KEY_MAX&&(device->sample.keys[code/64U]&BIT(code%64U));
}

extern int efi_input_publish(efi_input_state*state,const input_record*record,efi_input_device**out);
extern void efi_input_destroy_device(efi_input_device*device);
extern bool efi_input_ready_basic(void*context);
extern bool efi_input_ready_extended(void*context);
extern bool efi_input_ready_relative(void*context);
extern bool efi_input_ready_absolute(void*context);
extern void efi_input_signal(efi_input_device*device,efi_input_interface interface);
extern void efi_input_mark_removed(efi_input_device*device);
extern void efi_input_mirror(efi_input_device*device);
extern int efi_input_worker_start(efi_input_state*state);
extern int efi_input_worker_start_refresh(efi_input_state*state);
extern efi_status efi_input_worker_ensure(efi_input_state*state);
#ifdef CONFIG_SELFTEST
extern void efi_input_test_worker_start_error(efi_input_state*state,task*owner,int error);
#endif
extern void efi_input_worker_stop(efi_input_state*state);
extern void efi_input_wake(void*context);
extern void efi_input_process(efi_input_device*device);
extern efi_status efi_input_reset_interface(efi_input_device*device,efi_input_interface interface);
extern bool efi_input_keyboard_initialize(efi_input_device*device);
extern void efi_input_keyboard_event(efi_input_device*device,const input_event_data*event);
extern bool efi_input_layout_key(efi_input_device*device,unsigned code,bool repeat,efi_input_key*key);
extern void efi_input_keyboard_resync(efi_input_device*device);
extern efi_status efi_input_keyboard(efi_input_device*device,efi_input_method method,const uint64_t*args);
extern bool efi_input_keyboard_present(efi_input_state*state);
extern efi_status efi_input_keyboard_pop(efi_input_state*state,efi_key_data*key);
extern void efi_input_keyboard_flush(efi_input_state*state);
extern void efi_input_wake_waiters(efi_input_state*state);
/* Pointer methods/event helpers run with device->lock held; readiness predicates read release-published fields. */
extern void efi_input_pointer_initialize(efi_input_device*device);
extern void efi_input_pointer_event(efi_input_device*device,const input_event_data*event);
extern void efi_input_pointer_resync(efi_input_device*device);
extern void efi_input_pointer_reset(efi_input_device*device,efi_input_interface interface,const input_stream_state*sample);
extern efi_status efi_input_pointer(efi_input_device*device,efi_input_method method,const uint64_t*args);

#endif
