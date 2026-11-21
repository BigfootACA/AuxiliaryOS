/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "abootimg-image.h"
#include "../atomic-write.h"
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VENDOR_TABLE_ENTRY_SIZE 108U
#define COPY_CHUNK (32U * 1024U)
#define VENDOR_LAYOUT_FILE "ramdisk-layout.sha256"
#define SHA256_SIZE 32U

struct section_field {
	const char *name;
	unsigned int offset;
};

static const struct section_field boot[] = {
	{"kernel", 8}, {"ramdisk", 12}, {"signature", 1580}
};
static const struct section_field vendor[] = {
	{"ramdisk", 24}, {"dtb", 2100}, {"ramdisk-table", 2112}, {"bootconfig", 2124}
};

struct layout {
	const struct section_field *fields;
	unsigned int count, page, header;
};

struct input {
	int fd;
	size_t offset, size;
};

static uint32_t word(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
	       (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_word(uint8_t *p, uint32_t value)
{
	for (unsigned int i = 0; i < 4; i++)
		p[i] = (uint8_t)(value >> (i * 8));
}

static size_t rounded(size_t n, unsigned int page)
{
	return (n + page - 1) & ~(size_t)(page - 1);
}

static int parse(const uint8_t *p, size_t size, struct layout *l)
{
	unsigned int version, declared;

	if (size < 44)
		return EINVAL;
	if (!memcmp(p, "ANDROID!", 8)) {
		version = word(p + 40);
		l->page = 4096;
		l->header = version == 3 ? 1580 : 1584;
		l->fields = boot;
		l->count = version == 3 ? 2 : 3;
		declared = word(p + 20);
	} else if (!memcmp(p, "VNDRBOOT", 8)) {
		if (size < 2112)
			return EINVAL;
		version = word(p + 8);
		l->page = word(p + 12);
		l->header = version == 3 ? 2112 : 2128;
		l->fields = vendor;
		l->count = version == 3 ? 2 : 4;
		declared = word(p + 2096);
	} else {
		return ENOTSUP;
	}
	if (version != 3 && version != 4)
		return ENOTSUP;
	if (!abootimg_page_size_valid(l->page) || declared != l->header ||
	    size < l->header)
		return EINVAL;
	return 0;
}

static char *part_path(const char *dir, const char *name)
{
	size_t dir_size = strlen(dir), name_size = strlen(name);
	char *path;

	if (dir_size > SIZE_MAX - name_size - 2) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	path = malloc(dir_size + name_size + 2);
	if (path)
		snprintf(path, dir_size + name_size + 2, "%s/%s", dir, name);
	return path;
}

static int open_input(struct input *input, const char *path, size_t limit)
{
	struct stat st;

	input->fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
	if (input->fd < 0)
		return errno;
	if (fstat(input->fd, &st))
		return errno;
	if (!S_ISREG(st.st_mode) || st.st_size < 0)
		return EINVAL;
	if ((uint64_t)st.st_size > limit)
		return EFBIG;
	input->size = (size_t)st.st_size;
	return 0;
}

static int open_part(struct input *input, const char *dir, const char *name,
		     size_t limit)
{
	char *path = part_path(dir, name);
	int rc;

	if (!path)
		return errno;
	rc = open_input(input, path, limit);
	free(path);
	return rc;
}

static int read_at(int fd, void *data, size_t size, size_t offset)
{
	uint8_t *at = data;

	while (size) {
		ssize_t count = pread(fd, at, size, (off_t)offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return count ? errno : EIO;
		at += count;
		size -= count;
		offset += count;
	}
	return 0;
}

static int emit(int fd, const void *data, size_t size)
{
	const uint8_t *at = data;

	while (size) {
		ssize_t count = write(fd, at, size);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return count ? errno : EIO;
		at += count;
		size -= count;
	}
	return 0;
}

static int load_header(const struct input *input, struct layout *layout,
		       uint8_t **header, size_t *page_size)
{
	uint8_t prefix[2128];
	size_t size = input->size < sizeof(prefix) ? input->size : sizeof(prefix);
	int rc = read_at(input->fd, prefix, size, 0);

	if (rc)
		return rc;
	rc = parse(prefix, size, layout);
	if (rc)
		return rc;
	*page_size = rounded(layout->header, layout->page);
	if (input->size < *page_size)
		return EINVAL;
	*header = malloc(*page_size);
	if (!*header)
		return ENOMEM;
	rc = read_at(input->fd, *header, *page_size, 0);
	if (rc)
		return rc;
	/* Recheck the header used for offsets if it changed during the read. */
	return memcmp(prefix, *header, size < *page_size ? size : *page_size) ?
	       EINVAL : 0;
}

static bool has_vendor_table(const struct layout *layout)
{
	return layout->fields == vendor && layout->count == 4;
}

static int check_table(const uint8_t *header, const struct input *parts)
{
	uint32_t rows = word(header + 2116), stride = word(header + 2120);
	size_t end = 0;

	if ((rows && stride < VENDOR_TABLE_ENTRY_SIZE) ||
	    (uint64_t)rows * stride != parts[2].size)
		return EINVAL;
	for (uint32_t i = 0; i < rows; i++) {
		uint8_t entry[8];
		int rc = read_at(parts[2].fd, entry, sizeof(entry),
				 parts[2].offset + (size_t)i * stride);
		if (rc)
			return rc;
		if (word(entry + 4) != end || word(entry) > parts[0].size - end)
			return EINVAL;
		end += word(entry);
	}
	return end == parts[0].size ? 0 : EINVAL;
}

struct copy {
	const struct input *input;
	uint8_t *buffer;
	mbedtls_sha256_context *hash;
};

static int copy_data(const struct copy *copy, int dest)
{
	size_t pos = 0;

	while (pos < copy->input->size) {
		size_t n = copy->input->size - pos;
		int rc;

		if (n > COPY_CHUNK)
			n = COPY_CHUNK;
		rc = read_at(copy->input->fd, copy->buffer, n,
			     copy->input->offset + pos);
		if (!rc && copy->hash && mbedtls_sha256_update(copy->hash, copy->buffer, n))
			rc = EIO;
		if (!rc)
			rc = emit(dest, copy->buffer, n);
		if (rc)
			return rc;
		pos += n;
	}
	return 0;
}

static int copy_into(int fd, void *opaque)
{
	int rc = copy_data(opaque, fd);

	if (!rc)
		return 0;
	errno = rc;
	return -1;
}

static int write_part(const char *dir, const char *name, struct copy *copy)
{
	char *path = part_path(dir, name);
	int rc;

	if (!path)
		return errno;
	rc = user_atomic_write_stream(path, copy_into, copy) < 0 ? errno : 0;
	free(path);
	return rc;
}

int abootimg_modern_unpack(const char *path, const char *dir)
{
	struct input src = {.fd = -1}, parts[4];
	uint8_t *header = NULL, *buffer = NULL, digest[SHA256_SIZE];
	mbedtls_sha256_context hash;
	struct layout layout;
	size_t page_size, pos;
	int rc;

	if (!path || !*path || !dir || !*dir)
		return EINVAL;
	rc = open_input(&src, path, ABOOTIMG_FILE_MAX);
	mbedtls_sha256_init(&hash);
	if (!rc)
		rc = load_header(&src, &layout, &header, &page_size);
	if (rc)
		goto done;
	pos = page_size;
	for (unsigned int i = 0; i < layout.count; i++) {
		size_t size = word(header + layout.fields[i].offset);

		if (size > ABOOTIMG_SECTION_MAX) {
			rc = EFBIG;
			goto done;
		}
		if (pos > src.size || rounded(size, layout.page) > src.size - pos) {
			rc = EINVAL;
			goto done;
		}
		parts[i] = (struct input){src.fd, pos, size};
		pos += rounded(size, layout.page);
	}
	if (pos != src.size) {
		rc = ENOTSUP;
		goto done;
	}
	if (has_vendor_table(&layout)) {
		rc = check_table(header, parts);
		if (rc)
			goto done;
		if (mbedtls_sha256_starts(&hash, 0)) {
			rc = EIO;
			goto done;
		}
	}
	buffer = malloc(COPY_CHUNK);
	if (!buffer) {
		rc = ENOMEM;
		goto done;
	}
	char *header_path = part_path(dir, "header");
	if (!header_path) {
		rc = errno;
		goto done;
	}
	if (user_atomic_write(header_path, header, page_size) < 0)
		rc = errno;
	free(header_path);
	for (unsigned int i = 0; !rc && i < layout.count; i++) {
		struct copy copy = {&parts[i], buffer, NULL};
		if (has_vendor_table(&layout) && (i == 0 || i == 2))
			copy.hash = &hash;
		rc = write_part(dir, layout.fields[i].name, &copy);
	}
	if (!rc && has_vendor_table(&layout)) {
		char *layout_path = part_path(dir, VENDOR_LAYOUT_FILE);

		if (!layout_path)
			rc = errno;
		else if (mbedtls_sha256_finish(&hash, digest))
			rc = EIO;
		else if (user_atomic_write(layout_path, digest, sizeof(digest)) < 0)
			rc = errno;
		free(layout_path);
	}
done:
	mbedtls_sha256_free(&hash);
	free(buffer);
	free(header);
	if (src.fd >= 0)
		close(src.fd);
	return rc;
}

struct repack {
	const struct layout *layout;
	const struct input *parts;
	const uint8_t *header;
	size_t page_size;
	uint8_t *buffer;
	uint8_t digest[SHA256_SIZE];
	bool verify_layout;
};

static int emit_image(int fd, void *opaque)
{
	static const uint8_t zero[4096];
	struct repack *image = opaque;
	mbedtls_sha256_context hash;
	uint8_t digest[SHA256_SIZE];
	bool check_digest = image->verify_layout;
	int rc = emit(fd, image->header, image->page_size);

	mbedtls_sha256_init(&hash);
	if (!rc && check_digest && mbedtls_sha256_starts(&hash, 0))
		rc = EIO;
	for (unsigned int i = 0; !rc && i < image->layout->count; i++) {
		struct copy copy = {&image->parts[i], image->buffer, NULL};
		size_t size = copy.input->size;
		size_t padding = rounded(size, image->layout->page) - size;

		if (check_digest && (i == 0 || i == 2))
			copy.hash = &hash;
		rc = copy_data(&copy, fd);
		while (!rc && padding) {
			size_t n = padding < sizeof(zero) ? padding : sizeof(zero);

			rc = emit(fd, zero, n);
			padding -= n;
		}
	}
	if (!rc && check_digest) {
		if (mbedtls_sha256_finish(&hash, digest))
			rc = EIO;
		else if (memcmp(digest, image->digest, sizeof(digest)))
			rc = EINVAL;
	}
	mbedtls_sha256_free(&hash);
	if (!rc)
		return 0;
	errno = rc;
	return -1;
}

int abootimg_modern_repack(const char *dir, const char *path)
{
	struct input src = {.fd = -1}, parts[4] = {
		{.fd = -1}, {.fd = -1}, {.fd = -1}, {.fd = -1}
	};
	struct input fingerprint = {.fd = -1};
	uint8_t *header = NULL;
	struct layout layout;
	struct repack image = {.layout = &layout, .parts = parts};
	size_t size;
	int rc;

	if (!path || !*path || !dir || !*dir)
		return EINVAL;
	rc = open_part(&src, dir, "header", ABOOTIMG_PAGE_MAX);
	if (!rc)
		rc = load_header(&src, &layout, &header, &image.page_size);
	if (rc)
		goto done;
	size = image.page_size;
	if (src.size != size) {
		rc = EINVAL;
		goto done;
	}
	for (unsigned int i = 0; i < layout.count; i++) {
		size_t padded;

		rc = open_part(&parts[i], dir, layout.fields[i].name,
			       ABOOTIMG_SECTION_MAX);
		if (rc)
			goto done;
		padded = rounded(parts[i].size, layout.page);
		if (padded > ABOOTIMG_FILE_MAX - size) {
			rc = EFBIG;
			goto done;
		}
		size += padded;
	}
	if (has_vendor_table(&layout)) {
		if (parts[0].size != word(header + 24) ||
		    parts[2].size != word(header + 2112)) {
			rc = EINVAL;
			goto done;
		}
		rc = check_table(header, parts);
		if (rc)
			goto done;
		rc = open_part(&fingerprint, dir, VENDOR_LAYOUT_FILE, SHA256_SIZE);
		/* A single complete fragment cannot have stale split points. */
		if (rc == ENOENT && word(header + 2116) <= 1) {
			rc = 0;
		} else {
			if (rc)
				goto done;
			if (fingerprint.size != SHA256_SIZE) {
				rc = EINVAL;
				goto done;
			}
			rc = read_at(fingerprint.fd, image.digest, SHA256_SIZE, 0);
			if (rc)
				goto done;
			image.verify_layout = true;
		}
	}
	for (unsigned int i = 0; i < layout.count; i++)
		put_word(header + layout.fields[i].offset, (uint32_t)parts[i].size);
	image.header = header;
	image.buffer = malloc(COPY_CHUNK);
	if (!image.buffer)
		rc = ENOMEM;
	else if (user_atomic_write_stream(path, emit_image, &image) < 0)
		rc = errno;
done:
	free(image.buffer);
	free(header);
	if (src.fd >= 0)
		close(src.fd);
	if (fingerprint.fd >= 0)
		close(fingerprint.fd);
	for (unsigned int i = 0; i < 4; i++)
		if (parts[i].fd >= 0)
			close(parts[i].fd);
	return rc;
}
