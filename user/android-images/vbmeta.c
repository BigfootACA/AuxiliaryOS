/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "android-images.h"
#include "io.h"
#include <bootctrl.h>
#include <ipcbus.h>
#include <mbedtls/md.h>
#include <mbedtls/rsa.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AVB_HEADER 256
#define AVB_LIMIT (64 * 1024)
#define AVB_MAX_ROLLBACK_LOCATION 32U

#ifdef CONFIG_SELFTEST
android_vbmeta_test_hook_fn android_vbmeta_test_after_verify;
#endif

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p)
{
	return (uint64_t)be32(p) << 32 | be32(p + 4);
}

static int span(const uint8_t *h, size_t field, size_t size)
{
	uint64_t at = be64(h + field);
	return at <= size && be64(h + field + 8) <= size - at;
}

static int descriptor_size(uint64_t fixed, uint64_t variable, uint64_t bytes)
{
	uint64_t total;

	if (variable > UINT64_MAX - fixed)
		return 0;
	total = fixed + variable;
	if (total > UINT64_MAX - 7)
		return 0;
	return ((total + 7) & ~7ULL) == bytes;
}

static int valid_location(uint32_t location)
{
	return location < AVB_MAX_ROLLBACK_LOCATION;
}

static int zeroes(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (p[i])
			return 0;
	return 1;
}

static int validate_rollback_request(const struct rollback_request *request);

static int descriptors(const uint8_t *p, size_t n, FILE *out)
{
	while (n) {
		uint64_t tag, bytes, variable;
		uint32_t fixed, name, salt = 0, data;
		const char *kind;

		if (n < 16)
			return EBADMSG;
		tag = be64(p);
		bytes = be64(p + 8);
		if (bytes % 8 || bytes > n - 16)
			return EBADMSG;
		bytes += 16;
		switch (tag) {
		case 1: /* AvbHashtreeDescriptor */
			fixed = 180;
			if (bytes < fixed)
				return EBADMSG;
			name = be32(p + 104);
			salt = be32(p + 108);
			data = be32(p + 112);
			if (!zeroes(p + 120, 60))
				return EBADMSG;
			kind = "hashtree";
			break;
		case 2: /* AvbHashDescriptor */
			fixed = 132;
			if (bytes < fixed)
				return EBADMSG;
			name = be32(p + 56);
			salt = be32(p + 60);
			data = be32(p + 64);
			if (!zeroes(p + 72, 60))
				return EBADMSG;
			kind = "hash";
			break;
		case 4: /* AvbChainPartitionDescriptor */
			fixed = 92;
			if (bytes < fixed)
				return EBADMSG;
			name = be32(p + 20);
			data = be32(p + 24);
			if (!valid_location(be32(p + 16)) || !zeroes(p + 32, 60))
				return EBADMSG;
			kind = "chain";
			break;
		default:
			if (out)
				fprintf(out, "descriptor %llu (%llu bytes)\n",
					(unsigned long long)tag, (unsigned long long)bytes);
			goto advance;
		}
		variable = tag == 4 ? (uint64_t)name + data :
			(uint64_t)name + salt + data;
		if (!name || !descriptor_size(fixed, variable, bytes) ||
		    variable > bytes - fixed || memchr(p + fixed, 0, name))
			return EBADMSG;
		if (out) {
			fprintf(out, "%s %.*s", kind, (int)name, (const char *)p + fixed);
			if (tag == 4)
				fprintf(out, " rollback-location %u key-bytes %u", be32(p + 16), data);
			else
				fprintf(out, " image-bytes %llu digest-bytes %u",
					(unsigned long long)be64(p + (tag == 2 ? 16 : 20)), data);
			fputc('\n', out);
		}
advance:
		p += bytes;
		n -= bytes;
	}
	return 0;
}
static int signature(const uint8_t *h, const uint8_t *auth, const uint8_t *aux,
		     size_t aux_size, const void *trusted, size_t trusted_size)
{
	uint32_t alg = be32(h + 28);
	if (!alg || alg > 6)
		return ENOTSUP;
	size_t width = 256U << ((alg - 1) % 3);
	mbedtls_md_type_t type = alg <= 3 ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_SHA512;
	const mbedtls_md_info_t *md = mbedtls_md_info_from_type(type);
	uint64_t key_at = be64(h + 64);
	uint64_t key_size = be64(h + 72);
	const uint8_t *key;
	const uint8_t exponent[] = {1, 0, 1};
	uint8_t digest[64];
	mbedtls_rsa_context rsa;
	mbedtls_md_context_t ctx;
	int rc;

	if (!trusted || !trusted_size)
		return EACCES;
	if (width > MBEDTLS_MPI_MAX_SIZE || !md ||
	    key_size != 8 + 2 * width || key_at > aux_size ||
	    key_size > aux_size - key_at)
		return EBADMSG;
	key = aux + key_at;
	if (be64(h + 40) != mbedtls_md_get_size(md) || be64(h + 56) != width ||
	    be64(h + 72) != 8 + 2 * width || be32(key) != 8 * width || !(key[8] & 0x80))
		return EBADMSG;
	if (trusted_size != key_size || memcmp(trusted, key, trusted_size))
		return EACCES;
	mbedtls_md_init(&ctx);
	rc = mbedtls_md_setup(&ctx, md, 0);
	if (!rc)
		rc = mbedtls_md_starts(&ctx);
	if (!rc)
		rc = mbedtls_md_update(&ctx, h, AVB_HEADER);
	if (!rc)
		rc = mbedtls_md_update(&ctx, aux, aux_size);
	if (!rc)
		rc = mbedtls_md_finish(&ctx, digest);
	mbedtls_md_free(&ctx);
	if (rc || memcmp(auth + be64(h + 32), digest, be64(h + 40)))
		return EBADMSG;
	mbedtls_rsa_init(&rsa);
	rc = mbedtls_rsa_import_raw(&rsa, key + 8, width, NULL, 0, NULL, 0, NULL, 0,
				    exponent, sizeof(exponent));
	if (!rc)
		rc = mbedtls_rsa_complete(&rsa);
	if (!rc)
		rc = mbedtls_rsa_check_pubkey(&rsa);
	if (!rc)
		rc = mbedtls_rsa_pkcs1_verify(&rsa, type, mbedtls_md_get_size(md),
					      digest, auth + be64(h + 48));
	mbedtls_rsa_free(&rsa);
	return rc ? EBADMSG : 0;
}

static int verify_blob(const uint8_t *image, size_t size, const void *key,
			       size_t key_size, uint32_t *locations, uint64_t *indexes,
			       size_t *count)
{
	const uint8_t *h = image, *blocks, *aux;
	uint64_t a, b;
	int rc;

	if (size < AVB_HEADER || memcmp(h, "AVB0", 4) ||
	    be32(h + 4) != 1 || be32(h + 8) > 3)
		return ENOTSUP;
	a = be64(h + 12);
	b = be64(h + 20);
	if ((a | b) % 64 || a > AVB_LIMIT - AVB_HEADER ||
	    b > AVB_LIMIT - AVB_HEADER - a || AVB_HEADER + a + b > size ||
	    !span(h, 32, a) || !span(h, 48, a) || !span(h, 64, b) ||
	    !span(h, 80, b) || !span(h, 96, b) ||
	    !valid_location(be32(h + 124)))
		return EBADMSG;
	blocks = image + AVB_HEADER;
	aux = blocks + a;
	rc = descriptors(aux + be64(h + 96), be64(h + 104), NULL);
	if (!rc)
		rc = signature(h, blocks, aux, b, key, key_size);
	if (rc)
		return rc;
	if (locations && indexes && count) {
		if (!*count)
			return EINVAL;
		locations[0] = be32(h + 124);
		indexes[0] = be64(h + 112);
		*count = 1;
	}
	return 0;
}

static void snapshot_release(struct rollback_source *source)
{
	free(source->vbmeta_snapshot);
	source->vbmeta_snapshot = NULL;
	source->vbmeta_snapshot_size = 0;
}

static int snapshot_read(struct rollback_source *source, unsigned int slot,
				 uint8_t **image, size_t *size)
{
	uint64_t file_size, read_size;
	uint8_t *buf;
	int fd, rc;

	fd = source->slot->open(source->slot->context, slot);
	if (fd < 0)
		return -fd;
	rc = image_size(fd, &file_size, 1);
	read_size = file_size > AVB_HEADER + AVB_LIMIT ?
		AVB_HEADER + AVB_LIMIT : file_size;
	if (!rc && read_size < AVB_HEADER)
		rc = EBADMSG;
	buf = !rc ? malloc(read_size) : NULL;
	if (!buf && !rc)
		rc = ENOMEM;
	if (!rc)
		rc = image_io(fd, 0, buf, read_size, 0);
	if (close(fd) && !rc)
		rc = errno;
	if (rc) {
		free(buf);
		return rc;
	}
	*image = buf;
	*size = read_size;
	return 0;
}

int android_vbmeta(int fd, enum avb_action action, uint32_t flags,
		   const void *key, size_t key_size, FILE *output)
{
	uint8_t h[AVB_HEADER], *blocks, *aux;
	uint64_t size, a, b;
	int rc = image_size(fd, &size, 0);

	if (rc)
		return rc;
	if (size < sizeof(h))
		return EBADMSG;
	rc = image_io(fd, 0, h, sizeof(h), 0);
	if (rc)
		return rc;
	if (memcmp(h, "AVB0", 4) || be32(h + 4) != 1 || be32(h + 8) > 3)
		return ENOTSUP;
	a = be64(h + 12);
	b = be64(h + 20);
	if ((a | b) % 64 || a > AVB_LIMIT - sizeof(h) || b > AVB_LIMIT - sizeof(h) - a ||
	    sizeof(h) + a + b > size || !span(h, 32, a) || !span(h, 48, a) ||
	    !span(h, 64, b) || !span(h, 80, b) || !span(h, 96, b))
		return EBADMSG;
	if (!valid_location(be32(h + 124)))
		return EBADMSG;
	blocks = malloc(a + b + 1);
	if (!blocks)
		return ENOMEM;
	aux = blocks + a;
	rc = image_io(fd, sizeof(h), blocks, a + b, 0);
	if (!rc)
		rc = descriptors(aux + be64(h + 96), be64(h + 104), output);
	if (!rc && output)
		fprintf(output, "algorithm %u flags %u rollback-index %llu location %u\n",
			be32(h + 28), be32(h + 120), (unsigned long long)be64(h + 112), be32(h + 124));
	if (!rc && action == AVB_VERIFY)
		rc = signature(h, blocks, aux, b, key, key_size);
	if (!rc && action == AVB_FLAGS) {
		uint8_t field[4] = {0, 0, 0, flags}, check[4];
		if (geteuid())
			rc = EPERM;
		else if (flags > 3)
			rc = EINVAL;
		else if (be32(h + 28) || a || be64(h + 72))
			rc = EPERM;
		else {
			rc = image_io(fd, 120, field, 4, 1);
			if (!rc && fsync(fd))
				rc = errno;
			if (!rc)
				rc = image_io(fd, 120, check, 4, 0);
			if (!rc && memcmp(check, field, 4))
				rc = EIO;
			if (rc && (image_io(fd, 120, h + 120, 4, 1) || fsync(fd)))
				rc = EIO;
		}
	}
	free(blocks);
	return rc;
}

int android_vbmeta_rollback(const char *path, uint32_t *locations,
			    uint64_t *indexes, size_t capacity, size_t *count)
{
	int fd, rc;

	if (!path)
		return EINVAL;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return errno;
	rc = android_vbmeta_rollback_fd(fd, locations, indexes, capacity, count);
	close(fd);
	return rc;
}

int android_vbmeta_rollback_fd(int fd, uint32_t *locations, uint64_t *indexes,
			       size_t capacity, size_t *count)
{
	uint8_t h[AVB_HEADER], *blocks, *aux;
	uint64_t size, a, b;
	int rc;

	if (fd < 0 || !locations || !indexes || !count || !capacity)
		return EINVAL;
	*count = 0;
	rc = image_size(fd, &size, 1);
	if (rc)
		return rc;
	if (size < sizeof(h))
		return EBADMSG;
	rc = image_io(fd, 0, h, sizeof(h), 0);
	if (rc)
		return rc;
	if (memcmp(h, "AVB0", 4) || be32(h + 4) != 1 || be32(h + 8) > 3)
		return ENOTSUP;
	a = be64(h + 12);
	b = be64(h + 20);
	if ((a | b) % 64 || a > AVB_LIMIT - sizeof(h) ||
	    b > AVB_LIMIT - sizeof(h) - a || sizeof(h) + a + b > size ||
	    !span(h, 32, a) || !span(h, 48, a) || !span(h, 64, b) ||
	    !span(h, 80, b) || !span(h, 96, b))
		return EBADMSG;
	blocks = malloc(a + b + 1);
	if (!blocks)
		return ENOMEM;
	aux = blocks + a;
	rc = image_io(fd, sizeof(h), blocks, a + b, 0);
	if (!rc) {
		if (!valid_location(be32(h + 124)))
			rc = EBADMSG;
		else {
			/* Chain descriptors carry a location and key, never an index.
			 * The chained vbmeta must be read separately by the owner. */
			locations[0] = be32(h + 124);
			indexes[0] = be64(h + 112);
			*count = 1;
			rc = descriptors(aux + be64(h + 96), be64(h + 104), NULL);
		}
	}
	free(blocks);
	return rc;
}

int android_rollback(struct rollback_request *request)
{
	uint64_t stored;
	int rc;

	if (!validate_rollback_request(request))
		return EINVAL;
	for (size_t i = 0; i < request->count; i++) {
		for (size_t j = 0; j < i; j++)
			if (request->locations[i] == request->locations[j] &&
			    request->image_indexes[i] != request->image_indexes[j])
				return EINVAL;
		rc = request->read(request->context, request->locations[i], &stored);
		if (rc) {
			if (rc < 0)
				return -rc;
			if (rc > 1 && rc != ENOENT)
				return rc;
			request->stored_indexes[i] = UINT64_MAX;
			request->verdicts[i] = request->unprotected[i] ?
				ROLLBACK_UNPROTECTED : ROLLBACK_UNKNOWN;
			continue;
		}
		request->stored_indexes[i] = stored;
		if (request->image_indexes[i] < stored)
			request->verdicts[i] = ROLLBACK_REJECT;
		else if (request->unprotected[i])
			request->verdicts[i] = ROLLBACK_UNPROTECTED;
		else
			request->verdicts[i] = ROLLBACK_PASS;
	}
	return 0;
}

static int validate_rollback_request(const struct rollback_request *request)
{
	return request && request->count && request->locations &&
		request->image_indexes && request->unprotected &&
		request->stored_indexes && request->verdicts && request->read;
}

int android_rollback_read(struct rollback_source *source,
			  const struct rollback_request *request,
			  const char **source_name)
{
	unsigned int slot;
	int rejected = 0, rc;

	if (!source || !source->active_slot || !source->vbmeta_read ||
	    !source->verify || !source_name || !validate_rollback_request(request))
		return EINVAL;
	snapshot_release(source);
	*source_name = "active_slot_vbmeta";
	rc = source->active_slot(source->context, &slot);
	if (rc || slot > 1) {
		for (size_t i = 0; i < request->count; i++) {
			request->stored_indexes[i] = UINT64_MAX;
			request->verdicts[i] = ROLLBACK_UNKNOWN;
		}
		rc = rc ? (rc > 0 ? rc : -rc) : ERANGE;
		goto out;
	}
	rc = source->verify(source->context, slot);
	if (rc) {
		for (size_t j = 0; j < request->count; j++) {
			request->stored_indexes[j] = UINT64_MAX;
			request->verdicts[j] = ROLLBACK_UNKNOWN;
		}
		rc = rc > 0 ? rc : -rc;
		goto out;
	}
	for (size_t i = 0; i < request->count; i++) {
		rc = source->vbmeta_read(source->vbmeta_context ?
					 source->vbmeta_context : source->context,
					 slot,
					 request->locations[i],
					 &request->stored_indexes[i]);
		if (rc) {
			for (size_t j = 0; j < request->count; j++) {
				request->stored_indexes[j] = UINT64_MAX;
				request->verdicts[j] = ROLLBACK_UNKNOWN;
			}
			rc = rc > 0 ? rc : -rc;
			goto out;
		}
		if (request->image_indexes[i] < request->stored_indexes[i]) {
			rejected = 1;
		} else if (request->unprotected[i])
			request->verdicts[i] = ROLLBACK_UNPROTECTED;
		else
			request->verdicts[i] = ROLLBACK_PASS;
	}
	if (rejected)
		for (size_t i = 0; i < request->count; i++)
			request->verdicts[i] = ROLLBACK_REJECT;
out:
	snapshot_release(source);
	return rc;
}

static int default_active_slot(void *context, unsigned int *slot)
{
	int bus, current;
	ipcbus_result result = {0};
	const char *command_line;

	(void)context;
	bus = ipcbus_create();
	if (bus < 0)
		return errno;
	if (ipcbus_read_property(bus, "/kernel/boot", "CommandLine", &result) < 0) {
		current = errno;
		ipcbus_destroy(bus);
		return current ? current : EIO;
	}
	command_line = ipcbus_view_string(result.value, NULL);
	current = command_line ? bootctrl_get_current_slot(command_line) : -ENOENT;
	ipcbus_result_release(bus, &result);
	ipcbus_destroy(bus);
	if (current < 0)
		return -current;
	*slot = (unsigned int)current;
	return 0;
}

static int default_verify(void *context, unsigned int slot)
{
	struct rollback_source *source = context;
	uint8_t *image = NULL;
	size_t size;
	int rc;

	snapshot_release(source);
	rc = snapshot_read(source, slot, &image, &size);
	if (!rc)
		rc = verify_blob(image, size, source->slot->trusted_key,
				  source->slot->trusted_key_size, NULL, NULL, NULL);
	if (rc) {
		free(image);
		return rc;
	}
	source->vbmeta_snapshot = image;
	source->vbmeta_snapshot_size = size;
	source->vbmeta_snapshot_slot = slot;
	return rc;
}

static int default_vbmeta_read(void *context, unsigned int slot,
			       uint32_t location, uint64_t *stored)
{
	struct rollback_source *source = context;
	uint32_t locations[64];
	uint64_t indexes[64];
	size_t count = 64;
	uint8_t *image = NULL;
	int rc;

	if (!source->vbmeta_snapshot || source->vbmeta_snapshot_slot != slot) {
		snapshot_release(source);
		rc = snapshot_read(source, slot, &image,
				    &source->vbmeta_snapshot_size);
		if (!rc)
			rc = verify_blob(image, source->vbmeta_snapshot_size,
					 source->slot->trusted_key,
					 source->slot->trusted_key_size,
					 locations, indexes, &count);
		if (rc) {
			free(image);
			return rc;
		}
		source->vbmeta_snapshot = image;
		source->vbmeta_snapshot_slot = slot;
	} else {
		rc = verify_blob(source->vbmeta_snapshot,
				  source->vbmeta_snapshot_size,
				  source->slot->trusted_key,
				  source->slot->trusted_key_size,
				  locations, indexes, &count);
	}
#ifdef CONFIG_SELFTEST
	if (!rc && android_vbmeta_test_after_verify)
		android_vbmeta_test_after_verify(source, slot);
#endif
	if (rc)
		return rc;
	for (size_t i = 0; i < count; i++) {
		if (locations[i] == location) {
			*stored = indexes[i];
			return 0;
		}
	}
	return ENOENT;
}

int android_rollback_source_init(struct rollback_source *source,
				 struct vbmeta_slot *slot, vbmeta_read_fn read)
{
	if (!source || !slot || !slot->open || !slot->trusted_key ||
	    !slot->trusted_key_size)
		return EINVAL;
	*source = (struct rollback_source){
		.active_slot = default_active_slot,
		.vbmeta_read = read ? read : default_vbmeta_read,
		.vbmeta_context = read ? slot->context : source,
		.verify = default_verify,
		.context = source,
		.slot = slot,
	};
	return 0;
}
