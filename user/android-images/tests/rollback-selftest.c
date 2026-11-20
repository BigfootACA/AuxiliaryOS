/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../android-images.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct fixture {
	uint64_t stored;
	int unavailable;
};

struct source_fixture {
	int active_error;
	unsigned int active_slot;
	int vbmeta_error;
	uint64_t stored;
};

struct slot_callback_fixture {
	int observed;
};

static int read_index(void *context, uint32_t location, uint64_t *stored)
{
	struct fixture *fixture = context;

	if (location > 1)
		return -ERANGE;
	if (fixture->unavailable)
		return 1;
	*stored = fixture->stored;
	return 0;
}

static int read_active_slot(void *context, unsigned int *slot)
{
	struct source_fixture *fixture = context;

	if (fixture->active_error)
		return fixture->active_error;
	*slot = fixture->active_slot;
	return 0;
}

static int read_active_vbmeta(void *context, unsigned int slot,
			      uint32_t location, uint64_t *stored)
{
	struct source_fixture *fixture = context;

	if (fixture->vbmeta_error)
		return fixture->vbmeta_error;
	if (slot != fixture->active_slot || location > 1)
		return ERANGE;
	*stored = fixture->stored;
	return 0;
}

static int open_context(void *context, unsigned int slot)
{
	struct slot_callback_fixture *fixture = context;

	if (slot != 1)
		return -ERANGE;
	fixture->observed = 1;
	return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

static int read_callback_context(void *context, unsigned int slot,
				 uint32_t location, uint64_t *stored)
{
	struct slot_callback_fixture *fixture = context;

	if (context != fixture || slot != 1 || location != 0)
		return ERANGE;
	fixture->observed = 1;
	*stored = 4;
	return 0;
}

static int active_context(void *context, unsigned int *slot)
{
	struct slot_callback_fixture *fixture = context;

	if (!fixture)
		return ERANGE;
	*slot = 1;
	return 0;
}

static int check(int condition, const char *message)
{
	if (!condition) {
		printf("FAIL: %s\n", message);
		return 1;
	}
	return 0;
}

int main(void)
{
	uint32_t locations[] = {0, 1};
	uint64_t image[] = {9, 9};
	uint64_t stored[] = {0, 0};
	uint8_t unprotected[] = {0, 0};
	enum rollback_location_verdict verdicts[] = {ROLLBACK_PASS, ROLLBACK_PASS};
	struct fixture fixture = {.stored = 7};
	struct source_fixture source = {.active_slot = 1, .stored = 4};
	struct slot_callback_fixture callback = {};
	struct rollback_request request = {
		.locations = locations,
		.image_indexes = image,
		.unprotected = unprotected,
		.count = 2,
		.stored_indexes = stored,
		.verdicts = verdicts,
		.read = read_index,
		.context = &fixture,
	};
	uint64_t rollback_stored[2] = {4, 4};
	enum rollback_location_verdict rollback_verdicts[2] = {
		ROLLBACK_PASS, ROLLBACK_PASS,
	};
	struct rollback_request rollback_request = {
		.locations = locations,
		.image_indexes = image,
		.unprotected = unprotected,
		.count = 2,
		.stored_indexes = rollback_stored,
		.verdicts = rollback_verdicts,
	};
	const char *rollback_source = NULL;
	struct rollback_source default_source;
	struct vbmeta_slot callback_slot = {
		.open = open_context,
		.context = &callback,
	};
	int failed = 0;

	failed |= check(!android_rollback(&request) &&
			stored[0] == 7 && stored[1] == 7 &&
			verdicts[0] == ROLLBACK_REJECT &&
			verdicts[1] == ROLLBACK_REJECT,
			"stored above image rejects activation");
	image[0] = image[1] = 4;
	failed |= check(!android_rollback(&request) &&
			verdicts[0] == ROLLBACK_PASS &&
			verdicts[1] == ROLLBACK_PASS,
			"stored at image boundary permits activation");
	fixture.unavailable = 1;
	failed |= check(!android_rollback(&request) &&
			stored[0] == UINT64_MAX &&
			verdicts[0] == ROLLBACK_UNKNOWN &&
			verdicts[0] != ROLLBACK_PASS,
			"unavailable stored index reports unknown and rejects");
	fixture.unavailable = 0;
	fixture.stored = 4;
	image[0] = image[1] = 9;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
			!strcmp(rollback_source, "active_slot_vbmeta") &&
			stored[0] == 4 && verdicts[0] == ROLLBACK_PASS,
			"active slot vbmeta source permits equal index");
	image[0] = image[1] = 3;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
			verdicts[0] == ROLLBACK_REJECT,
			"active slot vbmeta above image rejects activation");
	source.active_error = ENOENT;
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) == ENOENT &&
			stored[0] == UINT64_MAX &&
			verdicts[0] == ROLLBACK_UNKNOWN,
			"missing active slot reports unknown");
	source.active_error = 0;
	source.vbmeta_error = EBADMSG;
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) == EBADMSG &&
			verdicts[0] == ROLLBACK_UNKNOWN,
			"corrupt active vbmeta reports unknown");
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, NULL) == EINVAL,
			"rollback source output is required");
	failed |= check(!android_rollback_source_init(&default_source,
						      &callback_slot,
						      read_callback_context) &&
			android_rollback_read(&(struct rollback_source){
					      .active_slot = active_context,
					      .vbmeta_read = default_source.vbmeta_read,
					      .vbmeta_context = default_source.vbmeta_context,
					      .context = default_source.vbmeta_context,
					      }, &request,
					      &rollback_source) == 0 &&
			callback.observed,
			"injected reader forwards caller vbmeta context");
	failed |= check(!android_rollback_source_init(&default_source,
						      &callback_slot, NULL) &&
			default_source.vbmeta_context == &callback,
			"default fd reader forwards caller vbmeta context");
	source.active_error = 0;
	source.vbmeta_error = 0;
	image[0] = image[1] = 9;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
			verdicts[0] == ROLLBACK_REJECT,
			"low image index is explicit reject, not unknown");
	source.active_error = ENOENT;
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) == ENOENT &&
			verdicts[0] == ROLLBACK_UNKNOWN,
			"read failure alone is unknown");
	failed |= check(!android_rollback_source_init(&default_source,
						      &callback_slot, NULL) &&
			default_source.vbmeta_context == &callback,
			"default reader preserves vbmeta context");
	source.active_error = 0;
	source.vbmeta_error = 0;
	image[0] = image[1] = 9;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
			verdicts[0] == ROLLBACK_REJECT &&
			verdicts[1] == ROLLBACK_REJECT,
			"active slot vbmeta lower index rejects both locations");
	printf("android-images rollback selftest: 14 checks, %d failures\n",
	       failed);
	return !!failed;
}
