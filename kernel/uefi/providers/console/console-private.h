/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_CONSOLE_PRIVATE_H
#define KERNEL_UEFI_CONSOLE_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../domain/key-notification.h"
#include"terminal-key.h"
#include"console-method.h"
#include<kernel/tty/tty-stream.h>
#include<efi/protocols/serial_io.h>
#include<efi/protocols/uart_device_path.h>

#define EFI_CONSOLE_KEY_CAPACITY 128U
#define EFI_CONSOLE_NOTIFY_LIMIT 64U
#define EFI_CONSOLE_DEVICE_LIMIT 256U
#define EFI_CONSOLE_RAW_CAPACITY 4096U
#define EFI_CONSOLE_SERIAL_LOOP_CAPACITY 4096U
#define EFI_CONSOLE_SERIAL_DEFAULT_TIMEOUT 1000000U

typedef enum efi_console_source{
	EFI_CONSOLE_SOURCE_TTY,
	EFI_CONSOLE_SOURCE_STANDARD_INPUT,
	EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,
	EFI_CONSOLE_SOURCE_STANDARD_ERROR,
}efi_console_source;

typedef enum efi_console_wait_kind{
	EFI_CONSOLE_WAIT_BASIC,
	EFI_CONSOLE_WAIT_EXTENDED,
	EFI_CONSOLE_WAIT_COUNT,
}efi_console_wait_kind;

typedef enum efi_console_serial_operation{
	EFI_CONSOLE_SERIAL_GET_CONFIGURATION,
	EFI_CONSOLE_SERIAL_SET_CONFIGURATION,
	EFI_CONSOLE_SERIAL_GET_HARDWARE_CONTROL,
	EFI_CONSOLE_SERIAL_SET_HARDWARE_CONTROL,
}efi_console_serial_operation;

typedef struct cdecl_attr(packed) console_device_path{
	efi_device_path_protocol header;
	efi_guid guid;
	uint64_t endpoint;
	uint64_t backend;
	uint32_t source;
	efi_device_path_protocol end;
}console_device_path;

typedef struct efi_console_state efi_console_state;
typedef struct efi_console_device efi_console_device;

typedef struct efi_console_backing{
	efi_simple_text_input_protocol input;
	efi_simple_text_input_ex_protocol input_ex;
	efi_simple_text_output_protocol output;
	efi_simple_text_output_mode text_mode;
	efi_serial_io_protocol serial;
	efi_serial_io_mode serial_mode;
	uint8_t path[512];
}efi_console_backing;

struct efi_console_device{
	list node;
	efi_console_state*state;
	efi_console_source source;
	uint64_t bound_endpoint;
	uint64_t boot_endpoint;
	tty_record record;
	tty_endpoint*endpoint;
	tty_rx_subscription*keys_rx;
	file*stream;
	tty_rx_subscription*serial_rx;
	uintn_t backing;
	uintn_t handle;
	uintn_t input_address;
	uintn_t input_ex_address;
	uintn_t output_address;
	uintn_t mode_address;
	uintn_t serial_address;
	uintn_t wait_handles[EFI_CONSOLE_WAIT_COUNT];
	efi_domain_event*wait_events[EFI_CONSOLE_WAIT_COUNT];
	mutex text_lock;
	mutex input_lock;
	mutex serial_lock;
	efi_key_notifications notifications;
	spinlock key_lock;
	efi_simple_text_output_mode text_mode;
	efi_serial_io_mode serial_mode;
	efi_terminal_key_decoder decoder;
	efi_key_data keys[EFI_CONSOLE_KEY_CAPACITY];
	unsigned key_head;
	unsigned key_count;
	uint64_t rx_dropped;
	uint64_t key_dropped;
	efi_key_toggle_state toggle_state;
	uint32_t serial_control;
	uint8_t*serial_loop;
	size_t serial_loop_head;
	size_t serial_loop_count;
	size_t serial_path_offset;
	int serial_error;
	bool input_error;
	bool stream_ready;
	bool present;
	bool serial_supported;
	uint64_t input_owner_endpoint;
	unsigned recovery_attempts;
};

struct efi_console_state{
	efi_domain*domain;
	/*
	 * The task that made this Runtime, whose credential decides what its
	 * consoles may be redirected onto; kept for the state's lifetime.
	 */
	task*owner;
	list*devices;
	list*inputs;
	mutex devices_lock;
	uintn_t stubs;
	uint64_t inventory_generation;
	efi_console_device*standard_input;
	efi_console_device*standard_output;
	efi_console_device*standard_error;
	bool standard_ready;
	bool serial_pending;
	spinlock worker_lock;
	wait_queue worker_wait;
	task*worker;
	bool worker_present;
	bool worker_stopping;
	bool worker_pending;
};

static inline uintn_t efi_console_stub(efi_console_state*state,efi_console_method method){
	return state->stubs+(uintn_t)method*EFI_PROVIDER_STUB_SIZE;
}

extern void efi_console_mirror_mode(efi_console_device*device);
extern int efi_console_write_bytes(efi_console_device*device,const void*data,size_t length);
extern efi_status efi_console_text_write(efi_console_device*device,const char16*text);
extern efi_status efi_console_erase_line(efi_console_device*device);
extern void efi_console_mode_save(efi_console_device*device,efi_simple_text_output_mode*mode);
extern efi_status efi_console_mode_restore(efi_console_device*device,const efi_simple_text_output_mode*mode);
extern efi_status efi_console_text(efi_console_device*device,efi_console_method method,const uint64_t*args);
extern efi_status efi_console_input(efi_console_device*device,efi_console_method method,const uint64_t*args);
extern int efi_console_publish_device(efi_console_state*state,const tty_record*record,efi_console_device**output);
extern int efi_console_prepare_standard(efi_console_state*state,const tty_record*record);
extern int efi_console_rebind_standard(efi_console_device*device,tty_endpoint*endpoint,uint64_t bound,const tty_record*target);
extern void efi_console_destroy_device(efi_console_device*device);
extern int efi_console_worker_start(efi_console_state*state);
extern int efi_console_worker_start_locked(efi_console_state*state);
extern void efi_console_worker_stop(efi_console_state*state);
extern void efi_console_quiesce(efi_domain*domain,void*data);
extern void efi_console_rx_wake(void*context);
extern void efi_console_process_input(efi_console_device*device,uint64_t now);
extern bool efi_console_input_ready(void*context);
extern efi_console_device*efi_console_select_input(efi_console_device*device);
extern void efi_console_quiesce_inputs(efi_console_state*state);
extern efi_status efi_console_register_key(efi_console_device*device,const uint64_t*args);
extern efi_status efi_console_unregister_key(efi_console_device*device,uintn_t handle);
extern void efi_console_notify_key(efi_console_device*device,const efi_key_data*key);
extern void efi_console_notifications_clear(efi_console_device*device);
#ifdef CONFIG_SELFTEST
typedef void(*efi_console_route_test_hook)(efi_domain*domain,efi_console_device*device);
extern efi_console_route_test_hook efi_console_test_route_hook;
#endif
/*
 * Console redirection helpers for trusted core callers; EFI images reach them only
 * through the provider EFI_CONSOLE_SELECT and EFI_CONSOLE_BOUND methods, which
 * always act on the calling Runtime. efi_console_bound reports the current
 * binding and returns UINT64_MAX for sources outside the standard console
 * roles.
 */
extern int efi_console_select(efi_domain*domain,efi_console_source source,uint64_t endpoint);
extern uint64_t efi_console_bound(efi_domain*domain,efi_console_source source);
extern int efi_console_serial_publish(efi_console_device*device);
extern int efi_console_serial_refresh(efi_console_device*device);
extern efi_status efi_console_serial(efi_console_device*device,efi_console_method method,const uint64_t*args);
extern void efi_console_serial_mirror(efi_console_device*device);
extern efi_status efi_console_serial_transfer(efi_console_device*device,bool write,const uint64_t*args);
extern uint32_t efi_console_serial_control_from_kernel(uint32_t control);
extern uint32_t efi_console_serial_control_to_kernel(uint32_t control);
extern int efi_console_serial_backend(
	efi_console_device*device,efi_console_serial_operation operation,
	const serial_configuration*requested,serial_configuration*actual,uint32_t*control
);

#endif
