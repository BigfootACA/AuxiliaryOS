/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USB_FASTBOOT_H
#define USB_FASTBOOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FASTBOOT_COMMAND_MAX 256
#define FASTBOOT_DOWNLOAD_MAX (256U * 1024U * 1024U)
#define FASTBOOT_REPLY_MAX 512

typedef int (*fastboot_reply_fn)(void *, const char *, size_t);
typedef struct fastboot_backend {
	int (*getvar)(void *, const char *, char *, size_t);
	int (*download_begin)(void *, uint64_t, uint64_t);
	int (*download_data)(void *, const void *, size_t, uint64_t);
	int (*download_end)(void *, uint64_t, uint64_t);
	int (*flash)(void *, const char *, uint64_t, uint64_t);
	int (*erase)(void *, const char *);
	int (*reboot)(void *, const char *);
	int (*oem)(void *, const char *, char *, size_t, uint64_t);
	int (*download_abort)(void *, uint64_t);
	const char *(*last_error)(void *);
	void *private;
} fastboot_backend;

typedef struct fastboot_session {
	const fastboot_backend *backend;
	fastboot_reply_fn reply;
	void *reply_private;
	uint64_t expected, received;
	uint64_t staged_token;
	uint64_t cleanup_token;
	char partition[FASTBOOT_COMMAND_MAX];
	const char *const *allowlist;
	size_t allowlist_count;
	void (*lock)(void *), (*unlock)(void *);
	void *lock_private;
	bool install_mode, allowlist_set, downloading, ready, disconnecting;
} fastboot_session;

void fastboot_session_init(fastboot_session *, const fastboot_backend *,
			    bool, fastboot_reply_fn, void *);
void fastboot_session_authorize(fastboot_session *, const char *const *, size_t);
int fastboot_session_abort(fastboot_session *);
int fastboot_session_discard(fastboot_session *);
void fastboot_session_clear(fastboot_session *);
bool fastboot_session_partition_allowed(fastboot_session *, const char *);
int fastboot_command(fastboot_session *, const void *, size_t);
int fastboot_data(fastboot_session *, const void *, size_t);

#endif
bool fastboot_partition_allowed(const char *, const char *const *, size_t);
bool fastboot_partition_protected(const char *);
bool fastboot_guid_denied(const uint8_t *, const uint8_t *, size_t);
const fastboot_backend *fastboot_bridge_backend(void);
bool fastboot_bridge_claimed(void);
int fastboot_bridge_bind_session(fastboot_session *);
void fastboot_bridge_unbind_session(fastboot_session *);
void fastboot_bridge_cancel_session(fastboot_session *);
void fastboot_bridge_test_set_backend(const fastboot_backend *);
void fastboot_bridge_test_authorize(const char *const *, size_t);
#ifdef CONFIG_SELFTEST
int fastboot_driver_selftest(void);
#endif
