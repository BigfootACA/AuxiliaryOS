/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef FASTBOOT_INSTALL_H
#define FASTBOOT_INSTALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <install-partition.h>
#include <install-stream.h>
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

typedef struct install_partition {
	char name[INSTALL_NAME_MAX];
	char guid[INSTALL_GUID_TEXT];
	bool have_guid;
} install_partition;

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
	bool downloading, downloaded;
	install_stream_hasher *download_hasher;
	uint8_t expected_download[32], expected_image[32];
	bool have_expected_download, have_expected_image;
	unsigned flashes_ok, flashes_failed, downloads_ok, downloads_failed;
	unsigned erases_ok, erases_failed;
	bool test_mode, done, reboot_pending;
	bool authorize_pending, committed;
	char reboot_target[32];
	char bridge_value[512];
	char last_error[128];
	fastboot_backend backend;
} install_state;

int install_init(install_state *, const char *, bool);
void install_cleanup(install_state *);
fastboot_backend *install_backend(install_state *);
void install_drop_download(install_state *);
bool install_take_reboot(install_state *, char *, size_t);
int install_handle_event(install_state *, const fastboot_bridge_event *,
			 const char **, const char **);

int install_tcp_server(install_state *, int, unsigned);

#endif
