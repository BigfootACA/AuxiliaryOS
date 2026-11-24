/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../../kernel/drivers/usb/gadget/fastboot/fastboot.h"

struct test_backend {
	uint64_t size, received;
	char response[128], partition[64];
	unsigned begins, ends, flashes, erases, reboots, oems;
	unsigned aborts;
	uint64_t token, flash_token, oem_token, end_size;
	int oem_error;
	int data_error;
	int abort_error;
	bool ready_at_manifest;
	fastboot_session *session;
};
static int send(void *p, const char *data, size_t len)
{
	struct test_backend *b = p;
	assert(len < sizeof(b->response));
	memcpy(b->response, data, len);
	b->response[len] = 0;
	return 0;
}
static int begin(void *p, uint64_t size, uint64_t token) { struct test_backend *b = p; b->size=size; b->token=token; b->begins++; return 0; }
static int data(void *p, const void *d, size_t n, uint64_t token) { struct test_backend *b=p; (void)d; if (b->data_error) return b->data_error; b->token=token; b->received+=n; return 0; }
static int end(void *p, uint64_t token, uint64_t size) { struct test_backend *b=p; b->token=token; b->end_size=size; b->ends++; return 0; }
static int abort_download(void *p, uint64_t token) { struct test_backend *b=p; b->token=token; b->aborts++; return b->abort_error; }
static const char *last_error(void *p) { (void)p; return "write failed"; }
static int flash(void *p, const char *name, uint64_t token, uint64_t size) { struct test_backend *b=p; (void)size; strcpy(b->partition,name); b->flash_token=token; b->flashes++; return 0; }
static int erase(void *p, const char *name) { (void)name; ((struct test_backend *)p)->erases++; return 0; }
static int reboot(void *p, const char *target) { (void)target; ((struct test_backend *)p)->reboots++; return 0; }
static int oem(void *p, const char *command, char *value, size_t length,
	       uint64_t token)
{
	struct test_backend *b = p;
	b->oems++;
	b->oem_token = token;
	if (!strcmp(command, "install-manifest")) {
		static const char *const allowlist[] = { "system" };
		b->ready_at_manifest = b->session && b->session->ready;
		if (b->session)
			fastboot_session_authorize(b->session, allowlist, 1);
	}
	if (!strcmp(command, "install-commit")) {
		if (b->oem_error) {
			snprintf(value, length, "slot write refused");
			return b->oem_error;
		}
		snprintf(value, length, "committed");
	}
	return 0;
}

int main(void)
{
	struct test_backend b = {0};
	unsigned aborts;
	const fastboot_backend backend = {
		.download_begin = begin, .download_data = data, .download_end = end,
		.download_abort = abort_download, .last_error = last_error,
		.flash = flash, .erase = erase, .reboot = reboot, .oem = oem,
		.private = &b
	};
	fastboot_session s;
	b.session = &s;
	fastboot_session_init(&s, &backend, true, send, &b);
	const char *allowlist[] = { "system", "userdata" };
	fastboot_session_authorize(&s, allowlist, 2);
	assert(!fastboot_command(&s, "getvar:version", 14) && !strcmp(b.response,"OKAY0.4"));
	assert(!fastboot_command(&s, "download:00000004", 17) && !strcmp(b.response,"DATA00000004"));
	assert(!fastboot_data(&s, "abcd", 4) && b.received == 4 && b.ends == 1 &&
	       b.end_size == 4 && b.token == s.staged_token &&
	       !strcmp(b.response, "OKAY"));
	assert(!fastboot_command(&s, "flash:system", 12) && b.flashes == 1);
	assert(b.flash_token == b.token);
	assert(!fastboot_command(&s, "erase:userdata", 14) && b.erases == 1);
	assert(fastboot_command(&s, "erase:persist", 13) == 0 &&
	       !strcmp(b.response, "FAILprotected partition"));
	assert(!fastboot_command(&s, "reboot", 6) && b.reboots == 1);
	assert(!fastboot_command(&s, "oem install-commit", 18) &&
	       b.oems == 1 && !strcmp(b.response, "OKAYcommitted"));
	assert(fastboot_command(&s, "getvar:version\0x", 16) == 0 &&
	       !strcmp(b.response, "FAILinvalid command"));
	b.oem_error = EACCES;
	assert(!fastboot_command(&s, "oem install-commit", 18) &&
	       b.oems == 2 && !strcmp(b.response, "FAILslot write refused"));
	b.oem_error = 0;
	assert(!fastboot_command(&s, "download:00000004", 17));
	assert(!fastboot_data(&s, "manf", 4));
	assert(!fastboot_command(&s, "oem install-manifest", 20));
	assert(!b.ready_at_manifest && !s.ready);
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!fastboot_data(&s, "x", 1));
	assert(!fastboot_command(&s, "flash:system", 12) && b.flashes == 2);
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!fastboot_data(&s, "x", 1));
	assert(!fastboot_command(&s, "flash:userdata", 14) &&
	       !strcmp(b.response, "FAILpartition not authorized") &&
	       b.flashes == 2);
	fastboot_session_init(&s, &backend, false, send, &b);
	b.session = &s;
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!strcmp(b.response,"FAILinstallation mode required"));
	assert(fastboot_partition_allowed("system", (const char *[]) { "system" }, 1));
	assert(!fastboot_partition_allowed("persist", (const char *[]) { "persist" }, 1));
	fastboot_session_init(&s, &backend, true, send, &b);
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!fastboot_data(&s, "x", 1));
	assert(!fastboot_command(&s, "flash:system", 12) &&
	       !strcmp(b.response, "FAILpartition not authorized") &&
	       b.flashes == 2);
	fastboot_session_authorize(&s, (const char *[]) { "userdata" }, 1);
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!fastboot_data(&s, "x", 1));
	assert(!fastboot_command(&s, "flash:system", 12) &&
	       !strcmp(b.response, "FAILpartition not authorized") &&
	       b.flashes == 2);
	fastboot_session_authorize(&s, (const char *[]) { "system" }, 1);
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!fastboot_data(&s, "x", 1));
	assert(!fastboot_command(&s, "flash:system", 12) && b.flashes == 3);
	assert(!fastboot_command(&s, "download:00000004", 17));
	aborts = b.aborts;
	assert(!fastboot_data(&s, "12345", 5) &&
	       !strcmp(b.response, "FAILdownload overrun") &&
	       b.aborts == aborts + 1 &&
	       !s.downloading);
	assert(!fastboot_command(&s, "download:00000004", 17));
	b.data_error = EIO;
	aborts = b.aborts;
	assert(!fastboot_data(&s, "1234", 4) &&
	       !strcmp(b.response, "FAILwrite failed") &&
	       b.aborts == aborts + 1 &&
	       !s.downloading);
	b.data_error = 0;
	assert(!fastboot_command(&s, "download:00000001", 17));
	assert(!fastboot_data(&s, "z", 1) && s.ready);
	fastboot_session_init(&s, &backend, true, send, &b);
	b.session = &s;
	fastboot_session_authorize(&s, (const char *[]) { "system" }, 1);
	b.abort_error = 0;
	assert(!fastboot_command(&s, "download:00000004", 17) &&
	       !strcmp(b.response, "DATA00000004"));
	assert(!fastboot_data(&s, "abcd", 4) && s.ready);
	uint64_t cleanup_token = s.staged_token;
	b.abort_error = EIO;
	assert(fastboot_session_discard(&s) == EIO);
	assert(s.cleanup_token == cleanup_token && !s.staged_token && !s.ready);
	aborts = b.aborts;
	assert(!fastboot_command(&s, "download:00000004", 17) &&
	       !strcmp(b.response, "FAILcleanup pending"));
	assert(s.cleanup_token == cleanup_token && !s.staged_token &&
	       b.aborts == aborts + 1);
	b.abort_error = 0;
	assert(!fastboot_command(&s, "download:00000004", 17) &&
	       !strcmp(b.response, "DATA00000004"));
	assert(!s.cleanup_token && s.staged_token &&
	       s.staged_token != cleanup_token);
	assert(!fastboot_data(&s, "abcd", 4) && s.ready);
	const uint8_t guid[16] = { 1, 2, 3 };
	assert(fastboot_guid_denied(guid, guid, 1));
	puts("fastboot protocol and protected partition policy passed");
}
