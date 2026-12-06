/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_HOST_API_H
#define AUXINSTALL_HOST_API_H

#include <stdint.h>

#define AUX_INSTALL_HOST_ABI_VERSION 1U
#define AUX_INSTALL_HOST_MODULE "auxinstall"
#define AUX_INSTALL_HOST_MAX_IO (1024U * 1024U)
#define AUX_INSTALL_HOST_MAX_TEXT 4096U

enum aux_install_host_result {
	AUX_INSTALL_HOST_OK = 0,
	AUX_INSTALL_HOST_E_ARGUMENT = -1,
	AUX_INSTALL_HOST_E_VERSION = -2,
	AUX_INSTALL_HOST_E_POLICY = -3,
	AUX_INSTALL_HOST_E_IO = -4,
	AUX_INSTALL_HOST_E_VERIFY = -5,
	AUX_INSTALL_HOST_E_STATE = -6,
	AUX_INSTALL_HOST_E_BUSY = -7,
	AUX_INSTALL_HOST_E_UNSUPPORTED = -8,
	AUX_INSTALL_HOST_E_ABORTED = -9,
	AUX_INSTALL_HOST_E_INTERNAL = -10,
};

enum aux_install_host_command {
	AUX_INSTALL_HOST_PREFLIGHT = 1,
	AUX_INSTALL_HOST_INSTALL = 2,
	AUX_INSTALL_HOST_RESUME = 3,
};

enum aux_install_host_action {
	AUX_INSTALL_HOST_PARTITION = 1,
	AUX_INSTALL_HOST_WRITE_IMAGE = 2,
	AUX_INSTALL_HOST_VERIFY_IMAGE = 3,
	AUX_INSTALL_HOST_WIPE_USERDATA = 4,
	AUX_INSTALL_HOST_SHRINK_USERDATA = 5,
	AUX_INSTALL_HOST_APPLY_WINDOWS = 6,
	AUX_INSTALL_HOST_WRITE_ESP = 7,
	AUX_INSTALL_HOST_INSTALL_DRIVERS = 8,
	AUX_INSTALL_HOST_WRITE_BOOT_ENTRY = 9,
};

#define AUX_INSTALL_HOST_ACTION_EXTENSION_MIN AUX_INSTALL_HOST_APPLY_WINDOWS

struct auxinstall_service;
struct aux_install_host_action_context;

struct aux_install_host_boot_metadata {
	uint8_t disk_guid[16];
	uint8_t target_partition_guid[16];
	uint8_t esp_partition_guid[16];
	uint32_t esp_partition_number;
	uint64_t esp_start_lba;
	uint64_t esp_size_lba;
	int target_partition_fd;
};

typedef int (*aux_install_host_boot_metadata_getter)(
	const struct aux_install_host_action_context *context,
	struct aux_install_host_boot_metadata *metadata);

typedef int (*aux_install_host_source_getter)(
	const struct aux_install_host_action_context *context, int *fd,
	uint64_t *plain_size);

struct aux_install_host_action_context {
	struct auxinstall_service *service;
	unsigned item;
	/* Borrowed directory and partition descriptors; the handler cannot close. */
	int esp_dir_fd;
	int target_partition_fd;
	/* For INSTALL_DRIVERS, this is the signed windows-image target. */
	int windows_target_partition_fd;
	aux_install_host_boot_metadata_getter get_boot_metadata;
	aux_install_host_source_getter get_source_artifact;
};

/* All descriptors in this context are borrowed and remain service-owned. */

typedef int (*aux_install_host_action_handler)(
	const struct aux_install_host_action_context *context);

struct aux_install_host_action_registration {
	unsigned action;
	aux_install_host_action_handler handler;
};

int aux_install_host_action_register(
	const struct aux_install_host_action_registration *registration);
int aux_install_host_action_registered(unsigned action);
int aux_install_host_action_dispatch(
	const struct aux_install_host_action_context *context, unsigned action);

enum aux_install_host_event_kind {
	AUX_INSTALL_HOST_EVENT_STEP = 1,
	AUX_INSTALL_HOST_EVENT_PROGRESS = 2,
	AUX_INSTALL_HOST_EVENT_LOG = 3,
};

enum aux_install_host_step_state {
	AUX_INSTALL_HOST_STEP_PENDING = 1,
	AUX_INSTALL_HOST_STEP_RUNNING = 2,
	AUX_INSTALL_HOST_STEP_DONE = 3,
	AUX_INSTALL_HOST_STEP_FAILED = 4,
};

enum aux_install_host_log_level {
	AUX_INSTALL_HOST_LOG_DEBUG = 1,
	AUX_INSTALL_HOST_LOG_INFO = 2,
	AUX_INSTALL_HOST_LOG_WARN = 3,
	AUX_INSTALL_HOST_LOG_ERROR = 4,
};

#if defined(__wasm__)
#define AUX_INSTALL_IMPORT(name) __attribute__((import_module(AUX_INSTALL_HOST_MODULE), import_name(name)))

extern int32_t aux_install_host_version(void) AUX_INSTALL_IMPORT("version");
extern int32_t aux_install_host_command(void) AUX_INSTALL_IMPORT("command");
extern int32_t aux_install_host_file_open(uint32_t name, uint32_t name_len,
	uint32_t handle_out, uint32_t size_out) AUX_INSTALL_IMPORT("file_open");
extern int32_t aux_install_host_file_read(uint32_t handle, uint64_t offset,
	uint32_t buffer, uint32_t capacity, uint32_t length_out) AUX_INSTALL_IMPORT("file_read");
extern int32_t aux_install_host_file_close(uint32_t handle) AUX_INSTALL_IMPORT("file_close");
extern int32_t aux_install_host_action(uint32_t action, uint32_t plan_item)
	AUX_INSTALL_IMPORT("action");
extern int32_t aux_install_host_action_state(uint32_t plan_item, uint32_t state_out)
	AUX_INSTALL_IMPORT("action_state");
extern int32_t aux_install_host_request_set_active(void) AUX_INSTALL_IMPORT("request_set_active");
extern int32_t aux_install_host_event(uint32_t kind, uint32_t subtype,
	uint32_t text, uint32_t text_len, uint64_t done, uint64_t total)
	AUX_INSTALL_IMPORT("event");
#undef AUX_INSTALL_IMPORT
#endif

#endif
