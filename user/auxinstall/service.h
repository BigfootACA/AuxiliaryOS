/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_SERVICE_INTERNAL_H
#define AUXINSTALL_SERVICE_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <auxinstall/host-api.h>
#include <auxinstall/manifest.h>
#include <auxinstall/events.h>
#include <auxinstall/service.h>

#include "journal.h"

#define AUXINSTALL_SOURCE_ROOT "/run/auxinstall/files"
#define AUXINSTALL_TRUST_DIR "/etc/trust.d"
#define AUXINSTALL_MAX_MODULE (16U * 1024U * 1024U)
#define AUXINSTALL_MAX_HANDLES 8U
#define AUXINSTALL_REPORT_KEY_SIZE 32U
#define AUXINSTALL_ESP_MOUNT "/run/auxinstall/esp"

struct auxinstall_service {
	struct auxinstall_journal journal;
	struct aux_install_manifest manifest;
	uint8_t *manifest_bytes;
	size_t manifest_size;
	uint8_t *module_bytes;
	size_t module_size;
	int command;
	bool have_manifest;
	bool have_install_id;
	bool interrupted;
	bool status_server;
	bool resume;
	bool preflight_only;
	bool floor_valid;
	uint64_t floor;
	uint8_t report_key[AUXINSTALL_REPORT_KEY_SIZE];
	uint8_t board_serial[256];
	size_t board_serial_size;
	uint8_t manifest_sha256[AUX_INSTALL_SHA256_SIZE];
	char device_path[64];
	char active_slot;
	char target_slot;
	int device_fd;
	int target_partition_fd;
	int esp_dir_fd;
	int source_artifact_fd;
	int output_fd;
	uint64_t source_artifact_size;
	uint8_t disk_guid[16];
	uint8_t target_partition_guid[16];
	uint8_t windows_target_partition_guid[16];
	uint8_t esp_partition_guid[16];
	uint32_t esp_partition_number;
	uint64_t esp_start_lba;
	uint64_t esp_size_lba;
	uint64_t target_offset;
	uint64_t target_size;
	void *wasm_context;
	unsigned current_item;
	int exit_code;
	int handles[AUXINSTALL_MAX_HANDLES];
	uint64_t handle_sizes[AUXINSTALL_MAX_HANDLES];
};

void auxinstall_service_init(struct auxinstall_service *service, int output_fd);

int auxinstall_event_install_id(bool have_install_id,
	const uint8_t id[AUX_INSTALL_UUID_SIZE], char *out, size_t capacity);
int auxinstall_parse_install_id(const char *text,
	uint8_t id[AUX_INSTALL_UUID_SIZE]);
int auxinstall_manifest_key_lookup(void *context,
	const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE]);

int auxinstall_load_manifest(struct auxinstall_service *service,
	const char *name);
int auxinstall_preflight(struct auxinstall_service *service);
int auxinstall_run(struct auxinstall_service *service);
int auxinstall_abort(struct auxinstall_service *service);
int auxinstall_status_command(struct auxinstall_service *service);
int auxinstall_start_status_server(void);
int auxinstall_status_server_loop(void);
void auxinstall_emit_step(struct auxinstall_service *service, const char *id,
	const char *state, unsigned item, bool has_item);
void auxinstall_emit_progress(struct auxinstall_service *service, uint64_t done,
	uint64_t total, unsigned item, bool has_item);
void auxinstall_emit_log(struct auxinstall_service *service, const char *level,
	const char *message);
void auxinstall_emit_result(struct auxinstall_service *service, bool ok,
	int code, const char *message);
int auxinstall_run_module(struct auxinstall_service *service);
int auxinstall_write_item(struct auxinstall_service *service, unsigned item);
int auxinstall_verify_item(struct auxinstall_service *service, unsigned item);
int auxinstall_host_action(struct auxinstall_service *service, unsigned action,
	unsigned item);
int auxinstall_open_target_partition(struct auxinstall_service *service,
	const struct aux_install_artifact *artifact, int *fd);
int auxinstall_attest(struct auxinstall_service *service, unsigned phase,
	int result_code);
int auxinstall_load_report_key(struct auxinstall_service *service);

#endif
