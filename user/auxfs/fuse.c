/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "auxfs.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define AUXFS_FUSE_BUFFER (AUXFS_READ_LIMIT + 4096U)

static int write_all(int fd, const void *data, size_t length)
{
	size_t offset = 0;

	while (offset < length) {
		ssize_t result = write(fd, (const char *)data + offset, length - offset);

		if (result < 0 && errno == EINTR)
			continue;
		if (result <= 0)
			return -EIO;
		offset += (size_t)result;
	}
	return 0;
}

static int reply(struct auxfs_fuse *fuse, uint64_t unique, int error,
	const void *data, size_t length)
{
	struct fuse_out_header header = {
		.len = sizeof(header) + length,
		.error = error ? -error : 0,
		.unique = unique,
	};

	if (write_all(fuse->fuse_fd, &header, sizeof(header)) < 0)
		return -EIO;
	if (length && write_all(fuse->fuse_fd, data, length) < 0)
		return -EIO;
	return 0;
}

static uint64_t node_for_index(size_t index)
{
	return (uint64_t)index + 2;
}

static const struct auxfs_file *file_for_node(const struct auxfs_fuse *fuse,
	uint64_t nodeid)
{
	if (nodeid < 2 || nodeid - 2 >= fuse->provider.catalog.count)
		return NULL;
	return &fuse->provider.catalog.files[nodeid - 2];
}

static void fill_attr(const struct auxfs_file *file, uint64_t nodeid,
	fuse_attr *attr)
{
	memset(attr, 0, sizeof(*attr));
	attr->ino = nodeid;
	attr->size = file ? (uint64_t)file->plain_size : 0;
	attr->blocks = (attr->size + 511) / 512;
	attr->mode = file ? S_IFREG | 0444 : S_IFDIR | 0555;
	attr->nlink = file ? 1 : 2;
	attr->uid = 0;
	attr->gid = 0;
	attr->blksize = 4096;
}

static int reply_entry(struct auxfs_fuse *fuse, const fuse_in_header *input,
	const struct auxfs_file *file, uint64_t nodeid)
{
	fuse_entry_out entry = { .nodeid = nodeid, .entry_valid = 0,
		.attr_valid = 0 };

	fill_attr(file, nodeid, &entry.attr);
	return reply(fuse, input->unique, 0, &entry, sizeof(entry));
}

static int lookup(struct auxfs_fuse *fuse, const fuse_in_header *input,
	const void *body, size_t length)
{
	const char *name = body;
	const struct auxfs_file *file;

	if (input->nodeid != FUSE_ROOT_ID || !length ||
	    memchr(name, 0, length) != name + length - 1)
		return reply(fuse, input->unique, ENOENT, NULL, 0);
	file = auxfs_catalog_find(&fuse->provider.catalog, name, length - 1);
	if (!file)
		return reply(fuse, input->unique, ENOENT, NULL, 0);
	return reply_entry(fuse, input, file,
		node_for_index((size_t)(file - fuse->provider.catalog.files)));
}

static int getattr(struct auxfs_fuse *fuse, const fuse_in_header *input)
{
	const struct auxfs_file *file = file_for_node(fuse, input->nodeid);
	fuse_attr_out output;

	if (input->nodeid != FUSE_ROOT_ID && !file)
		return reply(fuse, input->unique, ENOENT, NULL, 0);
	memset(&output, 0, sizeof(output));
	fill_attr(file, input->nodeid, &output.attr);
	return reply(fuse, input->unique, 0, &output, sizeof(output));
}

static int open_file(struct auxfs_fuse *fuse, const fuse_in_header *input,
	const void *body)
{
	const fuse_open_in *request = body;
	const struct auxfs_file *file = file_for_node(fuse, input->nodeid);
	fuse_open_out output;
	uint64_t handle, size;
	int result;

	if (!file)
		return reply(fuse, input->unique, EISDIR, NULL, 0);
	if ((request->flags & O_ACCMODE) != O_RDONLY ||
	    request->flags & (O_CREAT | O_TRUNC | O_APPEND))
		return reply(fuse, input->unique, EACCES, NULL, 0);
	result = auxfs_provider_prepare_file(&fuse->provider, file);
	if (result < 0)
		return reply(fuse, input->unique, EIO, NULL, 0);
	result = auxfs_provider_open(&fuse->provider, file->name,
		file->name_length, &handle, &size);
	if (result < 0)
		return reply(fuse, input->unique, -result, NULL, 0);
	if (size != file->provider_size && file->kind == AUXFS_FILE_PLAIN) {
		(void)auxfs_provider_close(&fuse->provider, handle);
		return reply(fuse, input->unique, EIO, NULL, 0);
	}
	output = (fuse_open_out){ .fh = handle, .open_flags = FOPEN_KEEP_CACHE };
	return reply(fuse, input->unique, 0, &output, sizeof(output));
}

static int read_file(struct auxfs_fuse *fuse, const fuse_in_header *input,
	const void *body)
{
	const fuse_read_in *request = body;
	const struct auxfs_file *file = file_for_node(fuse, input->nodeid);
	uint64_t length;
	uint32_t received;
	char *buffer;
	int result;

	if (!file)
		return reply(fuse, input->unique, EISDIR, NULL, 0);
	if (fuse->provider.catalog.enforcing < 0)
		return reply(fuse, input->unique, EIO, NULL, 0);
	if (request->size > AUXFS_READ_LIMIT)
		return reply(fuse, input->unique, EINVAL, NULL, 0);
	result = auxfs_read_window(file, request->offset, request->size, &length);
	if (result < 0)
		return reply(fuse, input->unique, -result, NULL, 0);
	buffer = malloc(length ? length : 1);
	if (!buffer)
		return reply(fuse, input->unique, ENOMEM, NULL, 0);
	result = auxfs_provider_read_file(&fuse->provider, file, request->fh,
		request->offset, buffer, (uint32_t)length, &received);
	if (result < 0)
		result = -result;
	else
		result = reply(fuse, input->unique, 0, buffer, received);
	free(buffer);
	return result ? reply(fuse, input->unique, result, NULL, 0) : 0;
}

static int readdir(struct auxfs_fuse *fuse, const fuse_in_header *input,
	const fuse_read_in *request)
{
	if (!request->size || request->size > AUXFS_READ_LIMIT)
		return reply(fuse, input->unique, EINVAL, NULL, 0);
	char *buffer = calloc(1, request->size);
	size_t used = 0;
	uint64_t position = request->offset;

	if (!buffer)
		return reply(fuse, input->unique, ENOMEM, NULL, 0);
	while (position < fuse->provider.catalog.count + 2 && used < request->size) {
		const char *name;
		uint64_t nodeid;
		size_t name_length;
		uint32_t type;
		fuse_dirent *entry;
		size_t entry_size;

		if (position == 0) {
			name = ".";
			name_length = 1;
			nodeid = FUSE_ROOT_ID;
			type = S_IFDIR >> 12;
		} else if (position == 1) {
			name = "..";
			name_length = 2;
			nodeid = FUSE_ROOT_ID;
			type = S_IFDIR >> 12;
		} else {
			const struct auxfs_file *file =
				&fuse->provider.catalog.files[position - 2];
			name = file->name;
			name_length = file->name_length;
			nodeid = position;
			type = S_IFREG >> 12;
		}
		entry_size = FUSE_REC_ALIGN(FUSE_NAME_OFFSET + name_length);
		if (used + entry_size > request->size)
			break;
		entry = (void *)(buffer + used);
		entry->ino = nodeid;
		entry->off = position + 1;
		entry->namelen = name_length;
		entry->type = type;
		memcpy(entry->name, name, name_length);
		used += entry_size;
		position++;
	}
	int result = reply(fuse, input->unique, 0, buffer, used);
	free(buffer);
	return result;
}

static int handle_request(struct auxfs_fuse *fuse, const fuse_in_header *input,
	const void *body, size_t length)
{
	if ((input->opcode == FUSE_INIT && length < 16) ||
	    (input->opcode == FUSE_OPEN && length < sizeof(fuse_open_in)) ||
	    (input->opcode == FUSE_READ && length < sizeof(fuse_read_in)) ||
	    (input->opcode == FUSE_OPENDIR && length < sizeof(fuse_open_in)) ||
	    (input->opcode == FUSE_READDIR && length < sizeof(fuse_read_in)) ||
	    (input->opcode == FUSE_ACCESS && length < sizeof(fuse_access_in)) ||
	    ((input->opcode == FUSE_RELEASE || input->opcode == FUSE_RELEASEDIR) &&
		length < sizeof(fuse_release_in)))
		return reply(fuse, input->unique, EPROTO, NULL, 0);
	if (input->opcode == FUSE_INIT) {
		const fuse_init_in *request = body;
		fuse_init_out output = {
			.major = FUSE_KERNEL_VERSION,
			.minor = FUSE_KERNEL_MINOR_VERSION,
			.max_readahead = request->max_readahead,
			.max_write = AUXFS_READ_LIMIT,
			.max_pages = 256,
			.time_gran = 1,
		};
		return reply(fuse, input->unique, 0, &output, sizeof(output));
	}
	if (input->opcode == FUSE_LOOKUP)
		return lookup(fuse, input, body, length);
	if (input->opcode == FUSE_GETATTR)
		return getattr(fuse, input);
	if (input->opcode == FUSE_OPEN)
		return open_file(fuse, input, body);
	if (input->opcode == FUSE_READ)
		return read_file(fuse, input, body);
	if (input->opcode == FUSE_OPENDIR)
		return input->nodeid == FUSE_ROOT_ID ?
		reply(fuse, input->unique, 0, &(fuse_open_out){0}, sizeof(fuse_open_out)) :
		reply(fuse, input->unique, ENOTDIR, NULL, 0);
	if (input->opcode == FUSE_READDIR)
		return readdir(fuse, input, body);
	if (input->opcode == FUSE_RELEASEDIR || input->opcode == FUSE_RELEASE)
		return input->opcode == FUSE_RELEASE &&
			file_for_node(fuse, input->nodeid) ?
			reply(fuse, input->unique,
				auxfs_provider_close(&fuse->provider,
					((const fuse_release_in *)body)->fh) < 0 ? EIO : 0,
				NULL, 0) : reply(fuse, input->unique, 0, NULL, 0);
	if (input->opcode == FUSE_FORGET || input->opcode == FUSE_FLUSH ||
	    input->opcode == FUSE_FSYNC)
		return reply(fuse, input->unique, 0, NULL, 0);
	if (input->opcode == FUSE_ACCESS) {
		const fuse_access_in *request = body;
		return reply(fuse, input->unique,
			request->mask & (O_WRONLY | O_RDWR) ? EACCES : 0, NULL, 0);
	}
	if (input->opcode == FUSE_WRITE || input->opcode == FUSE_CREATE ||
	    input->opcode == FUSE_MKDIR || input->opcode == FUSE_UNLINK ||
	    input->opcode == FUSE_RMDIR || input->opcode == FUSE_RENAME ||
	    input->opcode == FUSE_SETATTR)
		return reply(fuse, input->unique, EACCES, NULL, 0);
	return reply(fuse, input->unique, ENOSYS, NULL, 0);
}

int auxfs_fuse_run(struct auxfs_fuse *fuse, const char *mountpoint)
{
	unsigned char *buffer;
	int result = 0;

	if (!fuse || !mountpoint)
		return -EINVAL;
	fuse->fuse_fd = open("/dev/fuse", O_RDWR | O_CLOEXEC);
	if (fuse->fuse_fd < 0)
		return -errno;
	char options[128];

	snprintf(options, sizeof(options),
		"fd=%d,rootmode=40000,user_id=0,group_id=0,default_permissions",
		fuse->fuse_fd);
	if (mount("auxfs", mountpoint, "fuse", MS_RDONLY | MS_NODEV |
		MS_NOSUID | MS_NOEXEC, options) < 0) {
		result = -errno;
		close(fuse->fuse_fd);
		return result;
	}
	fuse->mounted = 1;
	buffer = malloc(AUXFS_FUSE_BUFFER);
	if (!buffer)
		result = -ENOMEM;
	while (!result && buffer) {
		ssize_t received = read(fuse->fuse_fd, buffer, AUXFS_FUSE_BUFFER);
		fuse_in_header *input = (void *)buffer;

		if (received < 0 && errno == EINTR)
			continue;
		if (received <= 0) {
			result = -EIO;
			break;
		}
		if ((size_t)received < sizeof(*input) || input->len < sizeof(*input) ||
		    input->len > (size_t)received || input->len > AUXFS_FUSE_BUFFER) {
			result = -EPROTO;
			break;
		}
		result = handle_request(fuse, input, buffer + sizeof(*input),
			input->len - sizeof(*input));
	}
	free(buffer);
	if (fuse->mounted)
		(void)umount2(mountpoint, MNT_DETACH);
	close(fuse->fuse_fd);
	fuse->fuse_fd = -1;
	fuse->mounted = 0;
	return result;
}
