/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../android-images.h"
#include "../io.h"
#include "vbmeta-fixture.h"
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
	struct rollback_source forged_source;
	int observed;
};

struct default_slot_fixture {
	const char *path;
	const uint8_t *replacement;
	size_t replacement_size;
	int mutation_count;
};

static int verify_ok(void *context, unsigned int slot)
{
	(void)context;
	(void)slot;
	return 0;
}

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
	return -EACCES;
}

static int wrong_open(void *context, unsigned int slot)
{
	(void)context;
	(void)slot;
	return -EIO;
}

static int open_file_context(void *context, unsigned int slot)
{
	struct default_slot_fixture *fixture = context;

	if (slot != 1)
		return -ERANGE;
	return open(fixture->path, O_RDONLY | O_CLOEXEC);
}

#ifdef CONFIG_SELFTEST
static int active_file_slot(void *context, unsigned int *slot)
{
	struct rollback_source *source = context;

	if (!source || !source->slot || !source->slot->context)
		return ERANGE;
	*slot = 1;
	return 0;
}

static void mutate_after_verify(struct rollback_source *source,
				unsigned int slot)
{
	struct default_slot_fixture *fixture;
	int fd;

	if (!source || !source->slot || slot != 1)
		return;
	fixture = source->slot->context;
	if (!fixture || !fixture->replacement)
		return;
	fd = open(fixture->path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	if (!image_io(fd, 0, (void *)fixture->replacement,
		      fixture->replacement_size, 1))
		fixture->mutation_count++;
	close(fd);
}
#endif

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

static void put_u32(uint8_t *p, uint32_t value)
{
	p[0] = value >> 24;
	p[1] = value >> 16;
	p[2] = value >> 8;
	p[3] = value;
}

static void put_u64(uint8_t *p, uint64_t value)
{
	put_u32(p, value >> 32);
	put_u32(p + 4, value);
}

static int write_fixture(const char *path, const uint8_t *data, size_t size)
{
	int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
	int rc;

	if (fd < 0)
		return errno;
	rc = image_io(fd, 0, (void *)data, size, 1) ? errno : 0;
	if (close(fd) && !rc)
		rc = errno;
	return rc;
}

static void avb_header(uint8_t *h, uint64_t aux_size,
		       uint64_t descriptors_size, uint64_t rollback_index)
{
	memset(h, 0, 256);
	memcpy(h, "AVB0", 4);
	put_u32(h + 4, 1);
	put_u64(h + 12, 0);
	put_u64(h + 20, aux_size);
	put_u64(h + 104, descriptors_size);
	put_u64(h + 112, rollback_index);
}

static int test_descriptors(void)
{
	uint8_t file[256 + 256] = {0};
	uint8_t descriptor[216] = {0};
	char output[256] = {0};
	FILE *stream;
	int fd, rc;

	avb_header(file, 256, 216, 7);
	put_u64(descriptor, 1);
	put_u64(descriptor + 8, 200);
	put_u32(descriptor + 104, 1);
	put_u32(descriptor + 108, 2);
	put_u32(descriptor + 112, 32);
	put_u32(descriptor + 116, 3);
	rc = write_fixture("/tmp/android-images-hashtree", file, sizeof(file));
	if (rc)
		return rc;
	descriptor[180] = 'x';
	memcpy(file + 256, descriptor, sizeof(descriptor));
	fd = open("/tmp/android-images-hashtree", O_RDWR);
	if (fd < 0)
		return errno;
	stream = fopen("/tmp/android-images-hashtree-output", "w+");
	if (!stream) {
		close(fd);
		unlink("/tmp/android-images-hashtree");
		return errno;
	}
	rc = image_io(fd, 256, descriptor, sizeof(descriptor), 1);
	if (!rc)
		rc = android_vbmeta(fd, AVB_INFO, 0, NULL, 0, stream);
	if (!rc) {
		fflush(stream);
		fseek(stream, 0, SEEK_SET);
		if (!fgets(output, sizeof(output), stream) ||
		    !strstr(output, "hashtree x"))
			rc = EIO;
	}
	if (!rc) {
		descriptor[120] = 1;
		rc = image_io(fd, 256, descriptor, sizeof(descriptor), 1);
		if (!rc) {
			rc = android_vbmeta(fd, AVB_INFO, 0, NULL, 0, NULL);
			if (rc == EBADMSG)
				rc = 0;
			else if (!rc)
				rc = EIO;
		}
	}
	fclose(stream);
	unlink("/tmp/android-images-hashtree-output");
	close(fd);
	unlink("/tmp/android-images-hashtree");
	return rc;
}

static int test_signed_hashtree(void)
{
	char output[512] = {0};
	FILE *stream;
	int fd, rc;

	rc = write_fixture("/tmp/android-images-signed-hashtree",
			   tag1_vbmeta, tag1_vbmeta_len);
	if (rc)
		return rc;
	fd = open("/tmp/android-images-signed-hashtree", O_RDONLY);
	if (fd < 0) {
		unlink("/tmp/android-images-signed-hashtree");
		return errno;
	}
	stream = fopen("/tmp/android-images-signed-hashtree-output", "w+");
	if (!stream) {
		close(fd);
		unlink("/tmp/android-images-signed-hashtree");
		return errno;
	}
	rc = android_vbmeta(fd, AVB_VERIFY, 0, tag1_key, tag1_key_len,
			    stream);
	if (!rc) {
		fflush(stream);
		fseek(stream, 0, SEEK_SET);
		if (!fgets(output, sizeof(output), stream) ||
		    !strstr(output, "hashtree data"))
			rc = EIO;
	}
	fclose(stream);
	unlink("/tmp/android-images-signed-hashtree-output");
	close(fd);
	unlink("/tmp/android-images-signed-hashtree");
	return rc;
}

static int test_chain_mapping(void)
{
	uint8_t file[256 + 128] = {0};
	char output[256] = {0};
	uint32_t location = 0;
	uint64_t index = 0;
	FILE *stream;
	size_t count = 0;
	int fd, rc;

	avb_header(file, 128, 104, 7);
	put_u64(file + 256, 4);
	put_u64(file + 264, 88);
	put_u32(file + 272, 1);
	put_u32(file + 276, 1);
	put_u32(file + 280, 8);
	file[348] = 'x';
	rc = write_fixture("/tmp/android-images-chain", file, sizeof(file));
	if (rc)
		return rc;
	fd = open("/tmp/android-images-chain", O_RDONLY);
	if (fd < 0)
		return errno;
	stream = fopen("/tmp/android-images-chain-output", "w+");
	if (!stream) {
		close(fd);
		unlink("/tmp/android-images-chain");
		return errno;
	}
	rc = android_vbmeta(fd, AVB_INFO, 0, NULL, 0, stream);
	if (!rc) {
		fflush(stream);
		fseek(stream, 0, SEEK_SET);
		if (!fgets(output, sizeof(output), stream) ||
		    !strstr(output, "chain x"))
			rc = EIO;
	}
	fclose(stream);
	unlink("/tmp/android-images-chain-output");
	if (rc) {
		close(fd);
		unlink("/tmp/android-images-chain");
		return rc;
	}
	rc = android_vbmeta_rollback_fd(fd, &location, &index, 1, &count);
	close(fd);
	unlink("/tmp/android-images-chain");
	if (rc)
		return rc;
	return count == 1 && location == 0 && index == 7 ? 0 : EIO;
}

static int test_default_reader_verifies_fd(void)
{
	uint8_t file[256] = {0};
	uint32_t location = 0;
	uint64_t image = 9, stored = 0;
	uint8_t unprotected = 0;
	struct fixture request_fixture = {.stored = 7};
	struct default_slot_fixture fixture = {
		.path = "/tmp/android-images-default-reader",
	};
	struct vbmeta_slot slot = {
		.open = open_file_context,
		.trusted_key = "trusted",
		.trusted_key_size = 7,
		.context = &fixture,
	};
	struct rollback_source source;
	struct rollback_request request = {
		.locations = &location,
		.image_indexes = &image,
		.unprotected = &unprotected,
		.count = 1,
		.stored_indexes = &stored,
		.verdicts = &(enum rollback_location_verdict){ROLLBACK_UNKNOWN},
		.read = read_index,
		.context = &request_fixture,
	};
	const char *source_name;
	int fd, rc;

	avb_header(file, 0, 0, 7);
	fd = open(fixture.path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
	if (fd < 0)
		return errno;
	rc = image_io(fd, 0, file, sizeof(file), 1);
	if (close(fd) && !rc)
		rc = errno;
	if (rc) {
		unlink(fixture.path);
		return rc;
	}
	rc = android_rollback_source_init(&source, &slot, NULL);
	if (!rc) {
		source.active_slot = active_context;
		source.verify = verify_ok;
		rc = android_rollback_read(&source, &request, &source_name);
	}
	unlink(fixture.path);
	return rc == ENOTSUP ? 0 : EIO;
}

#ifdef CONFIG_SELFTEST
static int test_default_reader_snapshot(void)
{
	uint32_t location = 0;
	uint64_t image = 2, stored = UINT64_MAX;
	uint8_t unprotected = 0;
	enum rollback_location_verdict verdict = ROLLBACK_UNKNOWN;
	struct fixture request_fixture = {};
	struct default_slot_fixture fixture = {
		.path = "/tmp/android-images-default-snapshot",
		.replacement = lower_vbmeta,
		.replacement_size = lower_vbmeta_len,
	};
	struct vbmeta_slot slot = {
		.open = open_file_context,
		.trusted_key = original_vbmeta + 576,
		.trusted_key_size = 520,
		.context = &fixture,
	};
	struct rollback_source source;
	struct rollback_request request = {
		.locations = &location,
		.image_indexes = &image,
		.unprotected = &unprotected,
		.count = 1,
		.stored_indexes = &stored,
		.verdicts = &verdict,
		.read = read_index,
		.context = &request_fixture,
	};
	const char *source_name;
	int rc;

	rc = write_fixture(fixture.path, original_vbmeta, original_vbmeta_len);
	if (rc)
		return rc;
	rc = android_rollback_source_init(&source, &slot, NULL);
	if (!rc) {
		source.active_slot = active_file_slot;
		android_vbmeta_test_after_verify = mutate_after_verify;
		rc = android_rollback_read(&source, &request, &source_name);
		android_vbmeta_test_after_verify = NULL;
	}
	unlink(fixture.path);
	return !rc && stored == 37 && verdict == ROLLBACK_REJECT &&
		fixture.mutation_count == 1 ? 0 : EIO;
}
#endif

static int test_trusted_key_required(void)
{
	uint8_t file[256] = {0};
	int fd, rc;

	avb_header(file, 0, 0, 7);
	put_u32(file + 28, 1);
	if ((rc = write_fixture("/tmp/android-images-untrusted", file,
				       sizeof(file))))
		return rc;
	fd = open("/tmp/android-images-untrusted", O_RDONLY);
	if (fd < 0)
		return errno;
	rc = android_vbmeta(fd, AVB_VERIFY, 0, NULL, 0, NULL);
	if (rc != EACCES)
		rc = EIO;
	else
		rc = 0;
	close(fd);
	unlink("/tmp/android-images-untrusted");
	return rc;
}

static int test_malformed_key_bounds(void)
{
	uint8_t file[320] = {0};
	int fd, rc;

	avb_header(file, 64, 0, 7);
	put_u32(file + 28, 1);
	put_u64(file + 64, 64);
	put_u64(file + 72, 0);
	if ((rc = write_fixture("/tmp/android-images-key-bounds", file,
				       sizeof(file))))
		return rc;
	fd = open("/tmp/android-images-key-bounds", O_RDONLY);
	if (fd < 0)
		return errno;
	rc = android_vbmeta(fd, AVB_VERIFY, 0, "trusted", 7, NULL);
	close(fd);
	unlink("/tmp/android-images-key-bounds");
	return rc == EBADMSG ? 0 : EIO;
}

static int test_capacity_and_offset(void)
{
	static const uint8_t data[] = "offset";
	uint32_t location;
	uint64_t index, size;
	size_t count = 0;
	int fd, rc;

	rc = android_vbmeta_rollback("/dev/null", &location, &index, 0, &count);
	if (rc != EINVAL)
		return EIO;
	fd = open("/tmp/android-images-offset", O_CREAT | O_TRUNC | O_RDWR, 0600);
	if (fd < 0)
		return errno;
	if (image_io(fd, UINT64_MAX, (void *)data, 1, 0) != EOVERFLOW) {
		rc = EIO;
		goto out;
	}
	if (write(fd, data, sizeof(data)) != sizeof(data)) {
		rc = errno ? errno : EIO;
		goto out;
	}
	if (lseek(fd, 3, SEEK_SET) < 0) {
		rc = errno;
		goto out;
	}
	rc = image_size(fd, &size, 0);
	if (rc || lseek(fd, 0, SEEK_CUR) != 3 || size != sizeof(data)) {
		rc = rc ? rc : EIO;
		goto out;
	}
	rc = image_size(fd, &size, 1);
	if (rc || lseek(fd, 0, SEEK_CUR) != 0)
		rc = rc ? rc : EIO;
out:
	close(fd);
	unlink("/tmp/android-images-offset");
	return rc;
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
	struct vbmeta_slot wrong_slot = {
		.open = wrong_open,
	};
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
		.read = read_index,
		.context = &fixture,
	};
	const char *rollback_source = NULL;
	struct rollback_source default_source;
	struct vbmeta_slot callback_slot = {
		.open = open_context,
		.trusted_key = "trusted",
		.trusted_key_size = 7,
		.context = &callback,
	};
	int failed = 0;
	callback.forged_source.slot = &wrong_slot;

	failed |= check(!test_descriptors(), "valid hashtree descriptor is accepted");
	failed |= check(!test_signed_hashtree(),
			       "signed tag-1 hashtree descriptor verifies");
	failed |= check(!test_chain_mapping(), "minimal chain descriptor has safe mapping");
	failed |= check(!test_default_reader_verifies_fd(),
			       "default rollback reader verifies its read fd");
#ifdef CONFIG_SELFTEST
	failed |= check(!test_default_reader_snapshot(),
			       "default rollback reader parses its verified snapshot");
#endif
	failed |= check(!test_capacity_and_offset(),
		       "capacity zero and offset reset are guarded");
	failed |= check(android_rollback_read(&(struct rollback_source){},
					      &request, &rollback_source) == EINVAL,
		       "source callbacks are required");
	failed |= check(android_rollback_read(&(struct rollback_source){
					      .active_slot = read_active_slot,
					      .vbmeta_read = read_active_vbmeta,
					      .context = &source,
					      }, &request, &rollback_source) == EINVAL,
			       "source verification callback is required");
	rollback_request.count = 0;
	failed |= check(android_rollback(&rollback_request) == EINVAL,
		       "empty rollback request is rejected");
	rollback_request.count = 2;
	failed |= check(!android_rollback(&request) &&
			stored[0] == 7 && stored[1] == 7 &&
			verdicts[0] == ROLLBACK_PASS &&
			verdicts[1] == ROLLBACK_PASS,
			"stored below image permits activation");
	image[0] = image[1] = 4;
	failed |= check(!android_rollback(&request) &&
			verdicts[0] == ROLLBACK_REJECT &&
			verdicts[1] == ROLLBACK_REJECT,
			"stored above image rejects activation");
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
	.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
			!strcmp(rollback_source, "active_slot_vbmeta") &&
			stored[0] == 4 && verdicts[0] == ROLLBACK_PASS,
			"active slot vbmeta source permits equal index");
	image[0] = image[1] = 3;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
			verdicts[0] == ROLLBACK_REJECT,
			"active slot vbmeta above image rejects activation");
	source.active_error = ENOENT;
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.verify = verify_ok,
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
				.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) == EBADMSG &&
			verdicts[0] == ROLLBACK_UNKNOWN,
			"corrupt active vbmeta reports unknown");
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, NULL) == EINVAL,
			"rollback source output is required");
	failed |= check(!android_rollback_source_init(&default_source,
						      &callback_slot,
						      read_callback_context) &&
						(default_source.active_slot = active_context) &&
						android_rollback_read(&default_source, &request,
								      &rollback_source) == EACCES &&
						callback.observed,
				"injected reader keeps default verification context");
	failed |= check(!android_rollback_source_init(&default_source,
						      &callback_slot, NULL) &&
				default_source.vbmeta_context == &default_source,
				"default fd reader uses source-owned context");
	source.active_error = 0;
	source.vbmeta_error = 0;
	rollback_stored[0] = rollback_stored[1] = UINT64_MAX;
	image[0] = image[1] = 3;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &rollback_request, &rollback_source) &&
				rollback_stored[0] == 4 && rollback_stored[1] == 4 &&
				rollback_verdicts[0] == ROLLBACK_REJECT &&
				rollback_verdicts[1] == ROLLBACK_REJECT,
				"all stored indexes are read before rejection");
	source.active_error = ENOENT;
	failed |= check(android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) == ENOENT &&
			verdicts[0] == ROLLBACK_UNKNOWN,
			"read failure alone is unknown");
	failed |= check(!android_rollback_source_init(&default_source,
						      &callback_slot, NULL) &&
				default_source.vbmeta_context == &default_source,
				"default reader preserves source-owned context");
	failed |= check(!test_trusted_key_required(),
			       "rollback verification requires a trusted key");
	failed |= check(!test_malformed_key_bounds(),
			       "malformed public-key bounds are rejected safely");
	source.active_error = 0;
	source.vbmeta_error = 0;
	image[0] = image[1] = 9;
	failed |= check(!android_rollback_read(&(struct rollback_source){
				.active_slot = read_active_slot,
				.verify = verify_ok,
				.vbmeta_read = read_active_vbmeta,
				.context = &source,
			}, &request, &rollback_source) &&
				verdicts[0] == ROLLBACK_PASS &&
				verdicts[1] == ROLLBACK_PASS,
				"active slot vbmeta lower stored index permits both locations");
	printf("android-images rollback selftest: %d passed, %d failed\n",
	       24 - failed
#ifdef CONFIG_SELFTEST
	       + 1
#endif
	       , failed);
	return !!failed;
}
