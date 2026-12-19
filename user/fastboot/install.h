/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef FASTBOOT_INSTALL_H
#define FASTBOOT_INSTALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <install-partition.h>
#include <install-stream.h>
#include <writer.h>
#include "../../kernel/drivers/usb/gadget/fastboot/fastboot.h"
#include "bridge.h"
#include "image.h"

#define INSTALL_MANIFEST_PATH "/etc/fastboot/install.conf"
#define INSTALL_NAME_MAX 64U
#define INSTALL_GUID_TEXT 37U
#define INSTALL_MAX_PARTITIONS 32U
#define INSTALL_MAX_DENY_GUIDS 32U
#define INSTALL_PATH_MAX 512U
#define INSTALL_DIGEST_TEXT 65U
#define INSTALL_MAX_TRUSTED_DIGESTS 4U

typedef struct install_partition {
	char name[INSTALL_NAME_MAX];
	char guid[INSTALL_GUID_TEXT];
	bool have_guid;
	uint8_t digests[INSTALL_MAX_TRUSTED_DIGESTS][32];
	size_t digest_count;
} install_partition;

typedef int (*install_manifest_verify_fn)(void *, const uint8_t *, size_t,
					  int *);

typedef struct install_state {
	install_partition partitions[INSTALL_MAX_PARTITIONS];
	size_t partition_count;
	char deny_guids[INSTALL_MAX_DENY_GUIDS][INSTALL_GUID_TEXT];
	size_t deny_guid_count;
	const char *allow_names[INSTALL_MAX_PARTITIONS];
	const char *allow_guids[INSTALL_MAX_PARTITIONS];
	size_t allow_count;
	char manifest_path[INSTALL_PATH_MAX];
	int image_fd;
	uint64_t download_size, download_received;
	uint64_t staged_token, staged_generation;
	bool downloading, downloaded;
	install_stream_hasher *download_hasher;
	uint8_t expected_download[32], expected_image[32];
	uint64_t expected_image_token;
	bool have_expected_download, have_expected_image;
	bool selftest_backend, authorization_verified;
	int active_slot;
	install_manifest_verify_fn verify_manifest;
	void *verify_manifest_private;
	unsigned flashes_ok, flashes_failed, downloads_ok, downloads_failed;
	unsigned erases_ok, erases_failed, commit_failed;
	bool selftest_control, done;
	unsigned test_flash_delay_ms;
	unsigned test_download_delay_ms;
	uint64_t test_workspace_available;
	bool have_test_workspace;
	bool have_test_writer_identity;
	uint8_t test_writer_guid[16];
	void (*progress)(void *);
	void *progress_private;
	bool authorize_pending, committed;
	char event_value[512];
	char last_error[128];
} install_state;

int install_init(install_state *, const char *, bool, bool);
int install_authorize_session(install_state *, int);
void install_reset_session(install_state *);
void install_cleanup(install_state *);
void install_drop_download(install_state *);
void install_abort_download(install_state *, int);
int install_handle_event(install_state *, const fastboot_bridge_event *,
			 const char **value);

int install_tcp_loopback_server(int, int, unsigned, const char *,
				const char *);

#endif
