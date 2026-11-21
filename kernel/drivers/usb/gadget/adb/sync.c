// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/metadata.h>
#include <kernel/task/file-url.h>
#include "adb.h"

#define SYNC_ID(a, b, c, d)                                         \
	((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | \
	 (uint32_t)(d) << 24)
#define SYNC_STAT SYNC_ID('S', 'T', 'A', 'T')
#define SYNC_LIST SYNC_ID('L', 'I', 'S', 'T')
#define SYNC_RECV SYNC_ID('R', 'E', 'C', 'V')
#define SYNC_SEND SYNC_ID('S', 'E', 'N', 'D')
#define SYNC_DATA SYNC_ID('D', 'A', 'T', 'A')
#define SYNC_DONE SYNC_ID('D', 'O', 'N', 'E')
#define SYNC_QUIT SYNC_ID('Q', 'U', 'I', 'T')
#define SYNC_FAIL SYNC_ID('F', 'A', 'I', 'L')
#define SYNC_OKAY SYNC_ID('O', 'K', 'A', 'Y')
#define SYNC_DENT SYNC_ID('D', 'E', 'N', 'T')

static file_flag sync_file_flags(const char *path, file_flag flags)
{
	return flags | (file_path_is_url(path) ? FILE_URL : 0);
}

static int sync_read(adb_session *s, void *buffer, size_t length)
{
	uint8_t *data = buffer;
	size_t used;
	int r;

	while (length) {
		r = adb_stream_read(s, data, length, &used, true);
		if (r)
			return r;
		if (!used)
			return EIO;
		data += used;
		length -= used;
	}
	return 0;
}

static int sync_header(adb_session *s, uint32_t id, uint32_t value)
{
	uint32_t words[] = { usb_cpu_to_le32(id), usb_cpu_to_le32(value) };

	return adb_stream_write(s, words, sizeof(words));
}

static int sync_fail(adb_session *s, int error)
{
	const char *message = strerror(error);
	int r = sync_header(s, SYNC_FAIL, strlen(message));

	return r ?: adb_stream_write(s, message, strlen(message));
}

static void sync_stat_words(file *fo, uint32_t *words)
{
	file_times times = { 0 };
	size_t size = 0;

	if (fo) {
		(void)file_get_size(fo, &size);
		(void)file_get_times(fo, &times);
	}
	words[0] = usb_cpu_to_le32(fo ? file_get_mode(fo) : 0);
	words[1] = usb_cpu_to_le32(MIN(size, (size_t)UINT32_MAX));
	words[2] = usb_cpu_to_le32(
		times.modify > 0 ? MIN((uint64_t)times.modify, UINT32_MAX) : 0);
}

static int sync_stat(adb_session *s, const char *path)
{
	uint32_t words[4] = { usb_cpu_to_le32(SYNC_STAT), 0, 0, 0 };
	file *fo = NULL;

	if (!file_open(NULL, &fo, path,
		       sync_file_flags(path, FILE_PATH | FILE_NOFOLLOW)))
		sync_stat_words(fo, words + 1);
	file_unref(fo);
	return adb_stream_write(s, words, sizeof(words));
}

static int sync_list(adb_session *s, const char *path)
{
	file *dir = NULL, *entry = NULL;
	char name[FILE_NAME_MAX];
	uint32_t words[5];
	int r = file_open(NULL, &dir, path,
			  sync_file_flags(path, FILE_READ | FILE_DIR));

	if (r)
		return r;
	for (size_t i = 0;; i++) {
		r = file_readdir(dir, i, name, sizeof(name));
		if (r == ENOENT) {
			memzero(words, sizeof(words));
			words[0] = usb_cpu_to_le32(SYNC_DONE);
			r = adb_stream_write(s, words, sizeof(words));
			break;
		}
		if (r)
			break;
		r = file_open(dir, &entry, name, FILE_PATH | FILE_NOFOLLOW);
		if (r)
			break;
		words[0] = usb_cpu_to_le32(SYNC_DENT);
		sync_stat_words(entry, words + 1);
		words[4] = usb_cpu_to_le32(strlen(name));
		file_unref(entry);
		entry = NULL;
		r = adb_stream_write(s, words, sizeof(words));
		if (!r)
			r = adb_stream_write(s, name, strlen(name));
		if (r)
			break;
	}
	file_unref(dir);
	return r;
}

static int sync_recv(adb_session *s, const char *path, uint8_t *data)
{
	file *fo = NULL;
	size_t used, filled = 0;
	size_t capacity = MAX((size_t)ADB_TX_BUFFER_SIZE, (size_t)s->state->peer_payload);
	uint8_t *batch = data;
	int r = file_open(NULL, &fo, path, sync_file_flags(path, FILE_READ));

	if (r)
		return r;
	if (fo->type != FILE_NORMAL) {
		r = EINVAL;
		goto done;
	}
	if (capacity > ADB_TX_BUFFER_SIZE) {
		batch = malloc(capacity);
		if (!batch) {
			r = ENOMEM;
			goto done;
		}
	}
	for (;;) {
		size_t room = capacity - filled - 8;
		r = file_read(fo, batch + filled + 8, MIN(room, (size_t)65536), &used);
		if (r || !used)
			break;
		uint32_t words[] = { usb_cpu_to_le32(SYNC_DATA),
				     usb_cpu_to_le32(used) };

		memcpy(batch + filled, words, sizeof(words));
		filled += used + sizeof(words);
		if (capacity - filled <= sizeof(words)) {
			r = adb_stream_write(s, batch, filled);
			if (r)
				break;
			filled = 0;
		}
	}
	if (!r && filled)
		r = adb_stream_write(s, batch, filled);
	if (!r)
		r = sync_header(s, SYNC_DONE, 0);
done:
	if (batch != data)
		free(batch);
	file_unref(fo);
	return r;
}

static int sync_create_parents(char *path)
{
	file *dir = NULL;
	int r;

	if (file_path_is_url(path))
		return 0;
	for (char *at = path + 1; *at; at++) {
		if (*at != '/')
			continue;
		*at = 0;
		r = file_open_mode(NULL, &dir, path,
				   sync_file_flags(path,
						   FILE_READ | FILE_DIR | FILE_CREATE),
				   0755);
		*at = '/';
		if (r)
			return r;
		file_unref(dir);
		dir = NULL;
	}
	return 0;
}

static int sync_send(adb_session *s, char *path, uint8_t *data)
{
	char *mode_string = strrchr(path, ','), *end;
	uint32_t header[2], id, length;
	unsigned long mode;
	file_metadata metadata = { 0 };
	file *fo = NULL;
	size_t used, chunk;
	int r;

	if (!mode_string)
		return EINVAL;
	*mode_string++ = 0;
	errno = 0;
	mode = strtoul(mode_string, &end, 10);
	if (errno || !*mode_string || *end || mode > UINT32_MAX ||
	    ((mode & S_IFMT) && (mode & S_IFMT) != S_IFREG))
		return EINVAL;
	r = sync_create_parents(path);
	if (r)
		return r;
	r = file_open_mode(NULL, &fo, path,
			   sync_file_flags(path,
					   FILE_WRITE | FILE_CREATE | FILE_NOFOLLOW),
			   mode & 0777);
	if (r)
		return r;
	if (fo->type != FILE_NORMAL) {
		r = EINVAL;
		goto done;
	}
	r = file_truncate(fo, 0);
	while (!r) {
		r = sync_read(s, header, sizeof(header));
		if (r)
			break;
		id = usb_get_le32(header);
		length = usb_get_le32(header + 1);
		if (id == SYNC_DONE) {
			if (!file_get_metadata(fo, &metadata)) {
				metadata.fields = metadata.settable &
						  (FILE_METADATA_MODE |
						   FILE_METADATA_MODIFY);
				metadata.mode = mode & 0777;
				metadata.times.modify = length;
				metadata.times.modify_nsec = 0;
				if (metadata.fields)
					r = file_set_metadata(fo, &metadata);
			}
			if (!r)
				r = file_sync(fo);
			if (!r)
				r = sync_header(s, SYNC_OKAY, 0);
			break;
		}
		if (id != SYNC_DATA || length > 65536) {
			r = EPROTO;
			break;
		}
		while (length && !r) {
			chunk = MIN((size_t)length, (size_t)ADB_TX_BUFFER_SIZE);
			r = sync_read(s, data, chunk);
			length -= chunk;
			for (size_t at = 0; !r && at < chunk; at += used) {
				r = file_write(fo, data + at, chunk - at,
					       &used);
				if (!r && !used)
					r = EIO;
			}
		}
	}
done:
	file_unref(fo);
	return r;
}

int adb_sync_service(adb_session *s)
{
	uint8_t *data = malloc(ADB_TX_BUFFER_SIZE);
	char path[FILE_PATH_MAX];
	uint32_t header[2], id, length;
	int r = 0;

	if (!data)
		return ENOMEM;
	while (!adb_session_stopped(s)) {
		r = sync_read(s, header, sizeof(header));
		if (r)
			break;
		id = usb_get_le32(header);
		length = usb_get_le32(header + 1);
		if (id == SYNC_QUIT)
			break;
		if (!length || length >= sizeof(path)) {
			r = EINVAL;
			break;
		}
		r = sync_read(s, path, length);
		if (r)
			break;
		path[length] = 0;
		if (memchr(path, 0, length)) {
			r = EINVAL;
			break;
		}
		/*
		 * Filesystem URLs such as "vfat://[block:partlabel:modem]/x" are
		 * paths too. The host aborts on anything but a STAT reply to STAT,
		 * so an unusable path stats as missing rather than failing.
		 */
		if (file_path_is_url(path))
			r = syscall_file_url_authorize(path);
		else if (path[0] != '/')
			r = EINVAL;
		if (r) {
			if (id != SYNC_STAT)
				break;
			uint32_t words[4] = { usb_cpu_to_le32(SYNC_STAT), 0, 0, 0 };

			r = adb_stream_write(s, words, sizeof(words));
			if (r)
				break;
			continue;
		}
		switch (id) {
		case SYNC_STAT:
			r = sync_stat(s, path);
			break;
		case SYNC_LIST:
			r = sync_list(s, path);
			break;
		case SYNC_RECV:
			r = sync_recv(s, path, data);
			break;
		case SYNC_SEND:
			r = sync_send(s, path, data);
			break;
		default:
			r = ENOTSUP;
			break;
		}
		if (r)
			break;
	}
	if (r && r != ESHUTDOWN)
		(void)sync_fail(s, r);
	free(data);
	return r;
}
