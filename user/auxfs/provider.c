/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "auxfs.h"

#include <aux-log.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void put32(void *buffer, uint32_t value)
{
	uint8_t *bytes = buffer;

	for (unsigned index = 0; index < 4; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static void put64(void *buffer, uint64_t value)
{
	uint8_t *bytes = buffer;

	for (unsigned index = 0; index < 8; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static uint32_t get32(const void *buffer)
{
	const uint8_t *bytes = buffer;
	uint32_t value = 0;

	for (unsigned index = 0; index < 4; index++)
		value |= (uint32_t)bytes[index] << (index * 8);
	return value;
}

static uint64_t get64(const void *buffer)
{
	const uint8_t *bytes = buffer;
	uint64_t value = 0;

	for (unsigned index = 0; index < 8; index++)
		value |= (uint64_t)bytes[index] << (index * 8);
	return value;
}

static int transport_read(void *context, void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	return auxfs_transport_read(context, buffer, length, deadline, transferred);
}

static int transport_write(void *context, const void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	return auxfs_transport_write(context, buffer, length, deadline, transferred);
}

static uint64_t transport_clock(void *context)
{
	return auxfs_transport_clock(context);
}

static void wipe_free(void *data, size_t size)
{
	if (!data)
		return;
	aux_install_wipe(data, size);
	free(data);
}

static uint64_t cache_tick(struct auxfs_provider *provider)
{
	provider->cache_age++;
	if (!provider->cache_age) {
		for (size_t index = 0; index < provider->catalog.count; index++)
			for (unsigned int slot = 0; slot < AUXFS_CHUNK_CACHE_COUNT; slot++)
				provider->catalog.files[index].chunk_cache[slot].age = 0;
		provider->cache_age = 1;
	}
	return provider->cache_age;
}

static struct auxfs_chunk_cache *chunk_cache_find(
	struct auxfs_provider *provider, struct auxfs_file *file, uint64_t index)
{
	for (unsigned int slot = 0; slot < AUXFS_CHUNK_CACHE_COUNT; slot++) {
		struct auxfs_chunk_cache *entry = &file->chunk_cache[slot];

		if (entry->data && entry->owner == file && entry->index == index &&
			entry->generation == file->generation) {
			entry->age = cache_tick(provider);
			return entry;
		}
	}
	return NULL;
}

static struct auxfs_chunk_cache *chunk_cache_store(
	struct auxfs_provider *provider, struct auxfs_file *file,
	uint64_t index, uint8_t *data, uint32_t size)
{
	struct auxfs_chunk_cache *entry = NULL;

	for (unsigned int slot = 0; slot < AUXFS_CHUNK_CACHE_COUNT; slot++) {
		struct auxfs_chunk_cache *candidate = &file->chunk_cache[slot];

		if (!candidate->data) {
			entry = candidate;
			break;
		}
		if (!entry || candidate->age < entry->age)
			entry = candidate;
	}
	if (entry->data) {
		aux_install_wipe(entry->data, entry->size);
		free(entry->data);
	}
	*entry = (struct auxfs_chunk_cache){
		.data = data,
		.index = index,
		.generation = file->generation,
		.owner = file,
		.age = cache_tick(provider),
		.size = size,
	};
	return entry;
}

static void provider_forget_handle(struct auxfs_provider *provider,
	uint64_t handle)
{
	for (unsigned int index = 0; index < AUXFS_OPEN_HANDLE_LIMIT; index++) {
		if (!provider->open_handles[index].active ||
			provider->open_handles[index].handle != handle)
			continue;
		if (provider->open_handles[index].file &&
			provider->open_handles[index].file->open_count &&
			!--provider->open_handles[index].file->open_count) {
			struct auxfs_file *file = provider->open_handles[index].file;

			auxfs_file_chunk_cache_clear(file);
			if (file->sealed_plain) {
				wipe_free(file->sealed_plain, (size_t)file->plain_size);
				file->sealed_plain = NULL;
			}
		}
		provider->open_handles[index] = (typeof(provider->open_handles[0])){0};
		return;
	}
}

static int provider_remember_handle(struct auxfs_provider *provider,
	uint64_t handle, struct auxfs_file *file)
{
	for (unsigned int index = 0; index < AUXFS_OPEN_HANDLE_LIMIT; index++) {
		if (provider->open_handles[index].active &&
			provider->open_handles[index].handle == handle)
			return -EPROTO;
	}
	for (unsigned int index = 0; index < AUXFS_OPEN_HANDLE_LIMIT; index++) {
		if (provider->open_handles[index].active)
			continue;
		provider->open_handles[index] = (typeof(provider->open_handles[0])){
			.handle = handle,
			.generation = file ? file->generation : 0,
			.file = file,
			.active = 1,
		};
		if (file)
			file->open_count++;
		return 0;
	}
	return -EMFILE;
}

static int provider_check_handle(const struct auxfs_provider *provider,
	uint64_t handle, const struct auxfs_file *file)
{
	for (unsigned int index = 0; index < AUXFS_OPEN_HANDLE_LIMIT; index++) {
		const typeof(provider->open_handles[0]) *entry =
			&provider->open_handles[index];

		if (!entry->active || entry->handle != handle)
			continue;
		return entry->file == file && entry->generation == file->generation ?
			0 : -EBADF;
	}
	return -EBADF;
}

static void provider_forget_all_handles(struct auxfs_provider *provider)
{
	for (unsigned int index = 0; index < AUXFS_OPEN_HANDLE_LIMIT; index++)
		if (provider->open_handles[index].active)
			provider_forget_handle(provider,
				provider->open_handles[index].handle);
}

static int provider_dead(struct auxfs_provider *provider)
{
	if (provider->started != -1)
		aux_log(AUX_LOG_ERR, "auxfs", "provider stream failed; mount is dead");
	provider->started = -1;
	aux_provider_requests_cancel(&provider->requests, &provider->wire);
	provider->next_request = 0;
	provider_forget_all_handles(provider);
	aux_install_wipe(provider->install_id, sizeof(provider->install_id));
	provider->has_install_id = 0;
	auxfs_catalog_dead(&provider->catalog);
	aux_install_wipe(provider->cek_wrap_key, sizeof(provider->cek_wrap_key));
	provider->has_cek_wrap_key = 0;
	aux_install_wipe(provider->stage2_key, sizeof(provider->stage2_key));
	provider->has_stage2_key = 0;
	return -EIO;
}

static int send_frame(struct auxfs_provider *provider, uint16_t type,
	uint32_t request_id, const void *payload, uint32_t length)
{
	struct aux_provider_frame_header header = {
		.type = type,
		.request_id = request_id,
		.payload_length = length,
	};
	int result;

	memcpy(header.magic, AUX_PROVIDER_MAGIC, sizeof(header.magic));
	result = aux_provider_write_frame(&provider->wire, &header, payload);
	if (result != AUX_PROVIDER_OK)
		return provider_dead(provider);
	return 0;
}

static int receive_frame(struct auxfs_provider *provider,
	struct aux_provider_frame_header *header, uint8_t *payload,
	size_t capacity)
{
	int result = aux_provider_read_frame(&provider->wire, header, payload, capacity);

	if (result != AUX_PROVIDER_OK)
		return provider_dead(provider);
	return 0;
}

static int request_begin(struct auxfs_provider *provider, uint16_t type,
	uint32_t read_bytes, uint32_t *request_id)
{
	int result;

	if (!provider || !request_id)
		return -EINVAL;
	if (provider->next_request == 0)
		return provider_dead(provider);
	provider->requests.last_id = provider->next_request - 1;
	result = aux_provider_request_begin(&provider->requests, &provider->wire,
		type, read_bytes, request_id);
	if (result != AUX_PROVIDER_OK)
		return provider_dead(provider);
	provider->next_request = provider->requests.last_id == UINT32_MAX ? 0 :
		provider->requests.last_id + 1;
	return 0;
}

static int provider_error(const struct aux_provider_frame_header *header,
	const uint8_t *payload)
{
	if (header->payload_length < sizeof(uint32_t))
		return -EPROTO;
	switch (get32(payload)) {
	case AUX_PROVIDER_E_NOT_FOUND:return -ENOENT;
	case AUX_PROVIDER_E_ACCESS:return -EACCES;
	case AUX_PROVIDER_E_RANGE:return -EINVAL;
	case AUX_PROVIDER_E_TIMEOUT:
	case AUX_PROVIDER_E_EOF:
	case AUX_PROVIDER_E_IO:return -EIO;
	default:return -EPROTO;
	}
}

static int open_content_keys(struct auxfs_provider *provider)
{
	if (!provider->has_cek_wrap_key || !provider->has_install_id)
		return 0;
	for (size_t index = 0; index < provider->catalog.count; index++) {
		struct auxfs_file *file = &provider->catalog.files[index];

		if (file->kind != AUXFS_FILE_CHUNKED || file->has_cek)
			continue;
		if (!file->manifest_ready ||
			aux_install_cek_open(file->cek, provider->cek_wrap_key,
				provider->install_id, file->artifact_id,
				file->wrapped_cek) != AUX_INSTALL_OK)
			return provider_dead(provider);
		file->has_cek = 1;
	}
	return 0;
}

static bool digest_matches(const uint8_t *data, size_t size,
	const uint8_t expected[AUX_INSTALL_SHA256_SIZE])
{
	struct aux_install_sha256 hash;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];

	aux_install_sha256_init(&hash);
	if (aux_install_sha256_update(&hash, data, size) < 0)
		return false;
	aux_install_sha256_final(&hash, digest);
	return !memcmp(digest, expected, sizeof(digest));
}

static const struct auxfs_file *hashtree_parent(
	const struct auxfs_provider *provider, const struct auxfs_file *file)
{
	if (!provider || !file || file->manifest_artifact.role !=
		AUX_INSTALL_ROLE_HASH_TREE)
		return NULL;
	for (size_t index = 0; index < provider->catalog.count; index++) {
		const struct auxfs_file *parent = &provider->catalog.files[index];

		if (parent == file || parent->kind != AUXFS_FILE_PLAIN ||
			!parent->manifest_artifact.hashtree.name.data ||
			parent->manifest_artifact.hashtree.name.size != file->name_length ||
			memcmp(parent->manifest_artifact.hashtree.name.data, file->name,
				file->name_length))
			continue;
		return parent;
	}
	return NULL;
}

int auxfs_provider_prepare_file(struct auxfs_provider *provider,
	const struct auxfs_file *file)
{
	struct auxfs_file *mutable_file = (struct auxfs_file *)file;
	const struct auxfs_file *tree_file;
	uint8_t *data;
	uint64_t tree_size, handle = 0, size = 0, offset = 0;
	int opened = 0;
	int result;

	if (!provider || !file || provider->started != 1)
		return -EIO;
	if (file->kind != AUXFS_FILE_PLAIN ||
		!file->manifest_artifact.hashtree.name.data)
		return 0;
	if (!file->manifest_ready)
		return provider_dead(provider);
	if (mutable_file->hashtree_ready)
		return 0;
	if (aux_install_hashtree_size(file->plain_size, &tree_size) !=
		AUX_INSTALL_OK || tree_size > SIZE_MAX)
		return provider_dead(provider);
	tree_file = auxfs_catalog_find(&provider->catalog,
		(const char *)file->manifest_artifact.hashtree.name.data,
		file->manifest_artifact.hashtree.name.size);
	if (!tree_file || tree_file == file ||
		tree_file->kind != AUXFS_FILE_PLAIN || !tree_file->manifest_ready ||
		tree_file->manifest_artifact.role != AUX_INSTALL_ROLE_HASH_TREE ||
		tree_file->plain_size != tree_size ||
		tree_file->provider_size != tree_size ||
		tree_file->manifest_artifact.hashtree.name.data)
		return provider_dead(provider);
	data = malloc((size_t)tree_size ?: 1);
	if (!data)
		return -ENOMEM;
	result = auxfs_provider_open(provider, tree_file->name,
		tree_file->name_length, &handle, &size);
	if (result < 0 || size != tree_size) {
		result = -EIO;
		goto fail;
	}
	opened = 1;
	while (offset < tree_size) {
		uint64_t wanted = tree_size - offset;
		uint32_t received;

		if (wanted > AUXFS_READ_LIMIT)
			wanted = AUXFS_READ_LIMIT;
		if (auxfs_provider_read(provider, handle, offset, data + offset,
			(uint32_t)wanted, &received) < 0 || received != wanted) {
			result = -EIO;
			goto fail;
		}
		offset += received;
	}
	if (auxfs_provider_close(provider, handle) < 0) {
		opened = 0;
		result = -EIO;
		goto fail;
	}
	opened = 0;
	if (aux_install_hashtree_open(data, (size_t)tree_size, file->plain_size,
		&file->manifest_artifact.hashtree, &mutable_file->hashtree) !=
		AUX_INSTALL_OK) {
		result = -EBADMSG;
		goto fail;
	}
	mutable_file->hashtree_data = data;
	mutable_file->hashtree_size = (size_t)tree_size;
	mutable_file->hashtree_ready = 1;
	return 0;
fail:
	if (opened)
		(void)auxfs_provider_close(provider, handle);
	aux_install_wipe(data, (size_t)tree_size);
	free(data);
	if (result == -ENOMEM || result == -EBADMSG)
		return result;
	return provider_dead(provider);
}

static int exchange(struct auxfs_provider *provider, uint16_t type,
	const void *request, uint32_t request_length,
	uint16_t reply_type, uint8_t *response, size_t response_capacity,
	size_t *response_length)
{
	struct aux_provider_frame_header header;
	uint8_t *payload;
	uint32_t request_id;
	int complete, result;

	payload = malloc(provider->max_frame);
	if (!payload)
		return -ENOMEM;
	result = request_begin(provider, type, 0, &request_id);
	if (result < 0)
		goto out;
	if (send_frame(provider, type, request_id, request, request_length) < 0) {
		result = -EIO;
		goto out;
	}
	for (;;) {
		result = aux_provider_read_reply(&provider->requests, &provider->wire,
			&header, payload, provider->max_frame, &complete);
		if (result != AUX_PROVIDER_OK) {
			result = provider_dead(provider);
			break;
		}
		if (header.type == AUX_PROVIDER_ERROR) {
			result = provider_error(&header, payload);
			if (result == -EIO || result == -EPROTO)
				provider_dead(provider);
			break;
		}
		if (header.type != reply_type || !complete) {
			result = provider_dead(provider);
			break;
		}
		if (header.payload_length > response_capacity) {
			result = provider_dead(provider);
			break;
		}
		memcpy(response, payload, header.payload_length);
		*response_length = header.payload_length;
		result = 0;
		break;
	}
out:
	free(payload);
	return result;
}

static int provider_close_remote(struct auxfs_provider *provider,
	uint64_t handle)
{
	uint8_t request[8], response[1];
	size_t response_length;

	if (!provider || provider->started != 1)
		return -EIO;
	put64(request, handle);
	return exchange(provider, AUX_PROVIDER_CLOSE, request, sizeof(request),
		AUX_PROVIDER_CLOSE_REPLY, response, 0, &response_length);
}

int auxfs_provider_start(struct auxfs_provider *provider, int input, int output)
{
	struct aux_provider_hello local, peer, negotiated;
	struct aux_provider_frame_header header;
	uint8_t hello[AUX_PROVIDER_HELLO_PAYLOAD_SIZE], *payload;
	int got_reply = 0, got_files = 0;

	if (!provider || auxfs_transport_init(&provider->transport, input, output) < 0)
		return -EINVAL;
	memset(provider, 0, sizeof(*provider));
	provider->transport.input = input;
	provider->transport.output = output;
	provider->max_frame = AUX_PROVIDER_DEFAULT_MAX_FRAME;
	provider->next_request = 1;
	provider->wire = (struct aux_provider_transport){
		.context = &provider->transport,
		.read = transport_read,
		.write = transport_write,
		.clock = transport_clock,
		.timeout_ms = AUX_PROVIDER_DEFAULT_TIMEOUT_MS,
		.max_frame = provider->max_frame,
	};
	local = (struct aux_provider_hello){
		.version = AUX_PROVIDER_PROTOCOL_VERSION,
		.max_frame = provider->max_frame,
		.features = AUX_PROVIDER_FEATURE_RANGE_READ |
			AUX_PROVIDER_FEATURE_JSON_FILES | AUX_PROVIDER_FEATURE_DEADLINE,
	};
	if (aux_provider_hello_encode(&local, hello, sizeof(hello)) != AUX_PROVIDER_OK ||
	    send_frame(provider, AUX_PROVIDER_HELLO, 0, hello, sizeof(hello)) < 0)
		return -EIO;
	payload = malloc(provider->max_frame);
	if (!payload)
		return provider_dead(provider);
	while (!got_reply || !got_files) {
		if (receive_frame(provider, &header, payload, provider->max_frame) < 0)
			goto fail;
		if (header.request_id != 0)
			goto fail;
		if (header.type == AUX_PROVIDER_HELLO_REPLY) {
			if (!(header.flags & AUX_PROVIDER_FLAG_REPLY))
				goto fail;
			if (got_reply || header.payload_length != sizeof(hello) ||
			    aux_provider_hello_decode(&peer, payload, header.payload_length) !=
				AUX_PROVIDER_OK ||
			    aux_provider_hello_negotiate(&local, &peer, &negotiated) !=
				AUX_PROVIDER_OK)
				goto fail;
			provider->max_frame = negotiated.max_frame;
			provider->wire.max_frame = negotiated.max_frame;
			got_reply = 1;
		} else if (header.type == AUX_PROVIDER_FILES) {
			if (header.flags)
				goto fail;
			if (got_files || aux_provider_files_validate_json(payload,
				header.payload_length) != AUX_PROVIDER_OK ||
			    auxfs_catalog_parse_files(&provider->catalog, payload,
				header.payload_length) < 0)
				goto fail;
			got_files = 1;
		} else {
			goto fail;
		}
	}
	free(payload);
	provider->started = 1;
	return 0;
fail:
	free(payload);
	return provider_dead(provider);
}

int auxfs_provider_open(struct auxfs_provider *provider, const char *name,
	size_t name_length, uint64_t *handle, uint64_t *size)
{
	uint8_t request[4 + AUXFS_NAME_LIMIT], response[24];
	struct auxfs_file *file;
	size_t response_length;
	int remember_result;

	if (!provider || provider->started != 1 || !handle || !size ||
	    auxfs_name_validate(name, name_length) < 0 || name_length > AUXFS_NAME_LIMIT)
		return -EINVAL;
	put32(request, AUX_PROVIDER_OPEN_READ);
	memcpy(request + 4, name, name_length);
	if (exchange(provider, AUX_PROVIDER_OPEN, request,
		4 + name_length, AUX_PROVIDER_OPEN_REPLY, response, sizeof(response),
		&response_length) < 0 || response_length != 20)
		return -EIO;
	*handle = get64(response);
	*size = get64(response + 8);
	file = (struct auxfs_file *)auxfs_catalog_find(&provider->catalog,
		name, name_length);
	remember_result = provider_remember_handle(provider, *handle, file);
	if (remember_result < 0) {
		(void)provider_close_remote(provider, *handle);
		return remember_result;
	}
	return 0;
}

int auxfs_provider_read(struct auxfs_provider *provider, uint64_t handle,
	uint64_t offset, void *buffer, uint32_t length, uint32_t *received)
{
	uint8_t request[20], *response, *staging;
	struct aux_provider_frame_header header;
	uint32_t request_id;
	size_t total = 0;
	int complete, result;

	if (!provider || provider->started != 1 || !buffer || !received ||
	    length > AUXFS_PROVIDER_READ_LIMIT)
		return -EINVAL;
	put64(request, handle);
	put64(request + 8, offset);
	put32(request + 16, length);
	staging = malloc(length ?: 1);
	response = malloc(provider->max_frame);
	if (!staging || !response) {
		wipe_free(staging, length ?: 1);
		wipe_free(response, provider->max_frame);
		return -ENOMEM;
	}
	result = request_begin(provider, AUX_PROVIDER_READ, length, &request_id);
	if (result < 0)
		goto fail;
	if (send_frame(provider, AUX_PROVIDER_READ, request_id, request,
		sizeof(request)) < 0) {
		result = -EIO;
		goto fail;
	}
	for (;;) {
		result = aux_provider_read_reply(&provider->requests, &provider->wire,
			&header, response, provider->max_frame, &complete);
		if (result != AUX_PROVIDER_OK) {
			result = provider_dead(provider);
			goto fail;
		}
		if (header.type == AUX_PROVIDER_ERROR) {
			result = provider_error(&header, response);
			if (result == -EIO || result == -EPROTO)
				result = provider_dead(provider);
			goto fail;
		}
		if (header.type != AUX_PROVIDER_READ_REPLY ||
			total + header.payload_length > length) {
			result = provider_dead(provider);
			goto fail;
		}
		memcpy(staging + total, response, header.payload_length);
		total += header.payload_length;
		if (complete)
			break;
	}
	if (total != length) {
		result = provider_dead(provider);
		goto fail;
	}
	memcpy(buffer, staging, total);
	wipe_free(response, provider->max_frame);
	wipe_free(staging, length ?: 1);
	*received = (uint32_t)total;
	return 0;

fail:
	wipe_free(response, provider->max_frame);
	wipe_free(staging, length ?: 1);
	return result;
}

int auxfs_provider_read_file(struct auxfs_provider *provider,
	const struct auxfs_file *file, uint64_t handle, uint64_t offset,
	void *buffer, uint32_t length, uint32_t *received)
{
	int handle_result;

	if (!provider || !file || !buffer || !received)
		return -EINVAL;
	if (provider->started != 1)
		return -EIO;
	handle_result = provider_check_handle(provider, handle, file);
	if (handle_result < 0)
		return handle_result;
	if (offset > file->plain_size) {
		*received = 0;
		return 0;
	}
	if (length > file->plain_size - offset)
		length = (uint32_t)(file->plain_size - offset);
	if (!length) {
		*received = 0;
		return 0;
	}
	if (!strcmp(file->name, AUX_PROVIDER_MANIFEST_NAME) &&
		provider->manifest_data && offset <= provider->manifest_size &&
		length <= provider->manifest_size - offset) {
		memcpy(buffer, provider->manifest_data + offset, length);
		*received = length;
		return 0;
	}
	if (file->kind == AUXFS_FILE_PLAIN &&
	    file->manifest_artifact.hashtree.name.data &&
	    !((const struct auxfs_file *)file)->hashtree_ready) {
		int result = auxfs_provider_prepare_file(provider, file);

		if (result < 0)
			return result;
	}
	if (file->kind == AUXFS_FILE_SEALED) {
		struct auxfs_file *mutable_file = (struct auxfs_file *)file;
		uint8_t *sealed;
		uint64_t sealed_handle = 0, sealed_size = 0, stream_offset = 0;
		uint64_t request_offset = offset;
		int opened = 0;
		int result = 0;
		int open_result;

		if (!file->manifest_ready || !provider->has_stage2_key ||
			offset + length < offset || offset + length > file->plain_size ||
			file->plain_size > SIZE_MAX ||
			file->provider_size > SIZE_MAX)
			return provider_dead(provider);
		if (!mutable_file->sealed_plain) {
			sealed = malloc((size_t)file->provider_size ?: 1);
			mutable_file->sealed_plain = malloc((size_t)file->plain_size ?: 1);
			if (!sealed || !mutable_file->sealed_plain) {
				wipe_free(sealed, (size_t)file->provider_size);
				wipe_free(mutable_file->sealed_plain,
					(size_t)file->plain_size);
				mutable_file->sealed_plain = NULL;
				return -ENOMEM;
			}
			open_result = auxfs_provider_open(provider, file->name,
				file->name_length, &sealed_handle, &sealed_size);
			if (open_result < 0) {
				result = open_result;
			} else {
				opened = 1;
				if (sealed_size != file->provider_size)
					result = -EIO;
			}
			while (!result && stream_offset < file->provider_size) {
				uint64_t wanted = file->provider_size - stream_offset;
				uint32_t received_bytes;

				if (wanted > AUXFS_READ_LIMIT)
					wanted = AUXFS_READ_LIMIT;
				int read_result = auxfs_provider_read(provider, sealed_handle,
					stream_offset,
					sealed + stream_offset,
					(uint32_t)wanted, &received_bytes);

				if (read_result < 0)
					result = read_result;
				else if (!received_bytes)
					result = provider_dead(provider);
				else
					stream_offset += received_bytes;
			}
			if (result) {
				wipe_free(sealed, (size_t)file->provider_size);
				wipe_free(mutable_file->sealed_plain,
					(size_t)file->plain_size);
				mutable_file->sealed_plain = NULL;
				if (opened)
					(void)auxfs_provider_close(provider, sealed_handle);
				return result;
			}
			if (aux_install_seal_open(mutable_file->sealed_plain,
				(size_t)file->plain_size, provider->stage2_key,
				AUX_INSTALL_SEAL_MODULE, file->artifact_id, sealed,
				(size_t)file->provider_size) != AUX_INSTALL_OK) {
				wipe_free(sealed, (size_t)file->provider_size);
				wipe_free(mutable_file->sealed_plain,
					(size_t)file->plain_size);
				mutable_file->sealed_plain = NULL;
				if (opened)
					(void)auxfs_provider_close(provider, sealed_handle);
				return -EBADMSG;
			}
			wipe_free(sealed, (size_t)file->provider_size);
			if (auxfs_provider_close(provider, sealed_handle) < 0)
				return -EIO;
		}
		memcpy(buffer, mutable_file->sealed_plain + request_offset, length);
		*received = length;
		return 0;
	}
	if (file->kind == AUXFS_FILE_CHUNKED) {
		struct auxfs_file *mutable_file = (struct auxfs_file *)file;
		uint64_t end = offset + length;
		uint64_t current = offset;
		uint32_t output = 0;

		if (end < offset || !file->has_cek)
			return provider_dead(provider);
		while (current < end) {
			uint64_t index = current / AUX_INSTALL_CHUNK_SIZE;
			uint64_t plain_offset = index * AUX_INSTALL_CHUNK_SIZE;
			uint64_t chunk_size = file->plain_size - plain_offset;
			uint64_t copy_start, copy_end;
			struct auxfs_chunk_cache *entry;

			if (chunk_size > AUX_INSTALL_CHUNK_SIZE)
				chunk_size = AUX_INSTALL_CHUNK_SIZE;
			entry = chunk_cache_find(provider, mutable_file, index);
			if (!entry) {
				uint64_t cipher_offset;
				uint32_t cipher_received;
				uint32_t cipher_length;
				uint8_t *cipher;
				uint8_t *plain;
				int result;

				if (index > UINT64_MAX / (AUX_INSTALL_CHUNK_SIZE +
					AUX_INSTALL_TAG_SIZE))
					return provider_dead(provider);
				cipher_offset = index * (AUX_INSTALL_CHUNK_SIZE +
					AUX_INSTALL_TAG_SIZE);
				cipher_length = (uint32_t)(chunk_size + AUX_INSTALL_TAG_SIZE);
				cipher = malloc(cipher_length);
				plain = malloc((size_t)chunk_size ?: 1);
				if (!cipher || !plain) {
					free(cipher);
					free(plain);
					return -ENOMEM;
				}
				result = auxfs_provider_read(provider, handle, cipher_offset,
					cipher, cipher_length, &cipher_received);
				if (result < 0) {
					wipe_free(cipher, cipher_length);
					wipe_free(plain, (size_t)chunk_size);
					return result;
				}
				if (cipher_received != chunk_size + AUX_INSTALL_TAG_SIZE) {
					wipe_free(cipher, cipher_length);
					wipe_free(plain, (size_t)chunk_size);
					return provider_dead(provider);
				}
				if (aux_install_chunk_open(plain, (size_t)chunk_size, file->cek,
					file->artifact_id, file->plain_size, index, cipher,
					cipher_received) != AUX_INSTALL_OK) {
					wipe_free(cipher, cipher_length);
					wipe_free(plain, (size_t)chunk_size);
					return -EBADMSG;
				}
				wipe_free(cipher, cipher_length);
				entry = chunk_cache_store(provider, mutable_file, index, plain,
					(uint32_t)chunk_size);
			}
			copy_start = current > plain_offset ? current : plain_offset;
			copy_end = end < plain_offset + chunk_size ? end :
				plain_offset + chunk_size;
			memcpy((uint8_t *)buffer + output,
				entry->data + copy_start - plain_offset,
				copy_end - copy_start);
			output += (uint32_t)(copy_end - copy_start);
			current = copy_end;
		}
		*received = output;
		return 0;
	}
	if (file->kind != AUXFS_FILE_PLAIN)
		return -EIO;
	if (file->manifest_artifact.role == AUX_INSTALL_ROLE_HASH_TREE) {
		const struct auxfs_file *parent = hashtree_parent(provider, file);

		if (!parent || !parent->manifest_ready)
			return provider_dead(provider);
		if (!parent->hashtree_ready) {
			int result = auxfs_provider_prepare_file(provider, parent);

			if (result < 0)
				return result;
		}
		if (!parent->hashtree_data || parent->hashtree_size != file->plain_size ||
			offset > parent->hashtree_size ||
			length > parent->hashtree_size - offset)
			return provider_dead(provider);
		memcpy(buffer, parent->hashtree_data + offset, length);
		*received = length;
		return 0;
	}
	if (file->hashtree_ready) {
		struct auxfs_file *mutable_file = (struct auxfs_file *)file;
		uint64_t end = offset + length;
		uint64_t current = offset;
		uint32_t output = 0;

		if (end < offset)
			return -EINVAL;
		while (current < end) {
			uint64_t index = current / AUX_INSTALL_HASHTREE_LEAF_SIZE;
			uint64_t leaf_offset = index * AUX_INSTALL_HASHTREE_LEAF_SIZE;
			uint64_t leaf_size = file->plain_size - leaf_offset;
			uint64_t copy_start, copy_end;
			uint32_t leaf_received;
			int read_result, verify_result;

			if (leaf_size > AUX_INSTALL_HASHTREE_LEAF_SIZE)
				leaf_size = AUX_INSTALL_HASHTREE_LEAF_SIZE;
			if (index > UINT32_MAX)
				return -EBADMSG;
			if (!mutable_file->hashtree_leaf_ready ||
				mutable_file->hashtree_leaf_index != index) {
				if (!mutable_file->hashtree_leaf)
					mutable_file->hashtree_leaf = malloc(
						AUX_INSTALL_HASHTREE_LEAF_SIZE);
				if (!mutable_file->hashtree_leaf)
					return -ENOMEM;
				read_result = auxfs_provider_read(provider, handle, leaf_offset,
					mutable_file->hashtree_leaf,
					(uint32_t)leaf_size, &leaf_received);
				if (read_result < 0) {
					mutable_file->hashtree_leaf_ready = 0;
					return read_result;
				}
				if (leaf_received != leaf_size) {
					mutable_file->hashtree_leaf_ready = 0;
					return provider_dead(provider);
				}
				verify_result = aux_install_hashtree_leaf_verify(&file->hashtree,
					(uint32_t)index,
					mutable_file->hashtree_leaf,
					(size_t)leaf_size);
				if (verify_result != AUX_INSTALL_OK) {
					mutable_file->hashtree_leaf_ready = 0;
					return -EBADMSG;
				}
				mutable_file->hashtree_leaf_index = index;
				mutable_file->hashtree_leaf_ready = 1;
			}
			copy_start = current > leaf_offset ? current : leaf_offset;
			copy_end = end < leaf_offset + leaf_size ? end :
				leaf_offset + leaf_size;
			memcpy((uint8_t *)buffer + output,
				mutable_file->hashtree_leaf + copy_start - leaf_offset,
				copy_end - copy_start);
			output += (uint32_t)(copy_end - copy_start);
			current = copy_end;
		}
		*received = output;
		return 0;
	}
	if (!file->manifest_ready || !file->manifest_artifact.plain_chunk_count)
		return provider_dead(provider);
	{
		uint64_t end = offset + length;
		uint64_t current = offset;
		uint8_t *chunk = malloc(AUX_INSTALL_CHUNK_SIZE);
		uint32_t output = 0;

		if (end < offset || !chunk)
			return -ENOMEM;
		while (current < end) {
			uint64_t index = current / AUX_INSTALL_CHUNK_SIZE;
			uint64_t chunk_offset = index * AUX_INSTALL_CHUNK_SIZE;
			uint64_t chunk_size = file->plain_size - chunk_offset;
			uint8_t expected[AUX_INSTALL_SHA256_SIZE], actual[AUX_INSTALL_SHA256_SIZE];
			struct aux_install_sha256 hash;
			uint32_t chunk_received;
			uint64_t copy_start, copy_end;
			int read_result;

			if (chunk_size > AUX_INSTALL_CHUNK_SIZE)
				chunk_size = AUX_INSTALL_CHUNK_SIZE;
			read_result = auxfs_provider_read(provider, handle, chunk_offset,
				chunk, (uint32_t)chunk_size, &chunk_received);
			if (read_result < 0) {
				wipe_free(chunk, AUX_INSTALL_CHUNK_SIZE);
				return read_result;
			}
			if (chunk_received != chunk_size) {
				wipe_free(chunk, AUX_INSTALL_CHUNK_SIZE);
				return provider_dead(provider);
			}
			if (aux_install_artifact_plain_hash(&file->manifest_artifact, index,
				expected) != AUX_INSTALL_OK) {
				wipe_free(chunk, AUX_INSTALL_CHUNK_SIZE);
				return -EBADMSG;
			}
			aux_install_sha256_init(&hash);
			if (aux_install_sha256_update(&hash, chunk, chunk_size) < 0) {
				wipe_free(chunk, AUX_INSTALL_CHUNK_SIZE);
				return provider_dead(provider);
			}
			aux_install_sha256_final(&hash, actual);
			if (memcmp(expected, actual, sizeof(expected))) {
				wipe_free(chunk, AUX_INSTALL_CHUNK_SIZE);
				return -EBADMSG;
			}
			copy_start = current > chunk_offset ? current : chunk_offset;
			copy_end = end < chunk_offset + chunk_size ? end :
				chunk_offset + chunk_size;
			memcpy((uint8_t *)buffer + output, chunk + copy_start - chunk_offset,
				copy_end - copy_start);
			output += (uint32_t)(copy_end - copy_start);
			current = copy_end;
		}
		wipe_free(chunk, AUX_INSTALL_CHUNK_SIZE);
		*received = output;
		return 0;
	}
}

int auxfs_provider_close(struct auxfs_provider *provider, uint64_t handle)
{
	int result;

	if (!provider || provider->started != 1)
		return -EIO;
	result = provider_close_remote(provider, handle);
	provider_forget_handle(provider, handle);
	return result;
}

int auxfs_provider_verify_manifest(struct auxfs_provider *provider,
	uint64_t floor, aux_install_key_lookup lookup, void *context)
{
	const struct auxfs_file *manifest_file;
	struct aux_install_manifest manifest;
	uint64_t handle = 0, size = 0;
	uint32_t received;
	int result, closed;

	if (!provider || provider->started != 1 || !lookup)
		return -EINVAL;
	if (provider->catalog.enforcing == 1)
		return -EBUSY;
	manifest_file = auxfs_catalog_find(&provider->catalog,
		AUX_PROVIDER_MANIFEST_NAME, strlen(AUX_PROVIDER_MANIFEST_NAME));
	if (!manifest_file || manifest_file->kind != AUXFS_FILE_PLAIN ||
	    manifest_file->plain_size > AUX_INSTALL_MANIFEST_MAX)
		return provider_dead(provider);
	result = auxfs_provider_open(provider, manifest_file->name,
		manifest_file->name_length, &handle, &size);
	if (result < 0 || size != manifest_file->provider_size) {
		if (result >= 0)
			(void)auxfs_provider_close(provider, handle);
		return provider_dead(provider);
	}
	free(provider->manifest_data);
	provider->manifest_size = (size_t)manifest_file->plain_size;
	provider->manifest_data = malloc(provider->manifest_size);
	if (!provider->manifest_data) {
		(void)auxfs_provider_close(provider, handle);
		return -ENOMEM;
	}
	result = auxfs_provider_read(provider, handle, 0, provider->manifest_data,
		(uint32_t)provider->manifest_size, &received);
	closed = auxfs_provider_close(provider, handle);
	if (result < 0 || closed < 0 || received != provider->manifest_size ||
		!digest_matches(provider->manifest_data, provider->manifest_size,
			manifest_file->cipher_sha256) ||
	    aux_install_manifest_verify(provider->manifest_data,
		provider->manifest_size, floor, lookup, context, &manifest) !=
		AUX_INSTALL_OK)
		return provider_dead(provider);
	for (size_t index = 0; index < provider->catalog.count; index++) {
		struct auxfs_file *file = &provider->catalog.files[index];
		int found = 0;

		if (!strcmp(file->name, AUX_PROVIDER_MANIFEST_NAME))
			continue;
		for (size_t artifact_index = 0;
			artifact_index < manifest.artifact_count; artifact_index++) {
			struct aux_install_artifact artifact;

				if (aux_install_manifest_artifact(&manifest, artifact_index,
					&artifact) != AUX_INSTALL_OK ||
				    artifact.name.size != file->name_length ||
				    memcmp(artifact.name.data, file->name,
					file->name_length))
					continue;
				if ((artifact.encoding == AUX_INSTALL_PLAIN &&
					file->kind != AUXFS_FILE_PLAIN) ||
				    (artifact.encoding == AUX_INSTALL_PLAIN &&
					artifact.role != AUX_INSTALL_ROLE_HASH_TREE &&
					!artifact.hashtree.name.data && !artifact.plain_chunk_count) ||
				    (artifact.encoding == AUX_INSTALL_CHUNKED &&
					file->kind != AUXFS_FILE_CHUNKED) ||
				    (artifact.encoding == AUX_INSTALL_SEALED &&
					file->kind != AUXFS_FILE_SEALED) ||
			    artifact.plain_size != file->plain_size ||
			    artifact.cipher_size != file->provider_size ||
			    memcmp(artifact.cipher_sha256, file->cipher_sha256,
				AUX_INSTALL_SHA256_SIZE))
				return provider_dead(provider);
			if (artifact.encoding == AUX_INSTALL_PLAIN &&
			    artifact.role != AUX_INSTALL_ROLE_HASH_TREE &&
			    !artifact.hashtree.name.data &&
			    artifact.plain_size > AUX_INSTALL_CHUNK_SIZE)
				return provider_dead(provider);
			memcpy(file->artifact_id, artifact.artifact_id,
				sizeof(file->artifact_id));
			memcpy(file->wrapped_cek, artifact.wrapped_cek,
				sizeof(file->wrapped_cek));
			file->manifest_artifact = artifact;
			file->manifest_ready = 1;
			found = 1;
			break;
		}
		if (!found)
			return provider_dead(provider);
	}
	for (size_t index = 0; index < provider->catalog.count; index++) {
		struct auxfs_file *file = &provider->catalog.files[index];
		const struct auxfs_file *tree_file;
		uint64_t tree_size;

		if (!file->manifest_artifact.hashtree.name.data)
			continue;
		if (aux_install_hashtree_size(file->plain_size, &tree_size) !=
			AUX_INSTALL_OK)
			return provider_dead(provider);
		tree_file = auxfs_catalog_find(&provider->catalog,
			(const char *)file->manifest_artifact.hashtree.name.data,
			file->manifest_artifact.hashtree.name.size);
		if (!tree_file || tree_file->kind != AUXFS_FILE_PLAIN ||
			tree_file->manifest_artifact.role != AUX_INSTALL_ROLE_HASH_TREE ||
			tree_file->plain_size != tree_size ||
			tree_file->provider_size != tree_size ||
			tree_file->manifest_artifact.hashtree.name.data)
			return provider_dead(provider);
	}
	if (manifest.artifact_count != provider->catalog.count - 1)
		return provider_dead(provider);
	memcpy(provider->install_id, manifest.install_id,
		sizeof(provider->install_id));
	provider->has_install_id = 1;
	if (open_content_keys(provider) < 0)
		return -EIO;
	provider->catalog.enforcing = 1;
	if (provider->has_cek_wrap_key) {
		aux_install_wipe(provider->cek_wrap_key,
			sizeof(provider->cek_wrap_key));
		provider->has_cek_wrap_key = 0;
	}
	return 0;
}

int auxfs_provider_set_cek_wrap_key(struct auxfs_provider *provider,
	const uint8_t key[AUX_INSTALL_KEY_SIZE])
{
	if (!provider || !key || provider->started != 1)
		return -EINVAL;
	for (size_t index = 0; index < provider->catalog.count; index++) {
		if (!provider->catalog.files[index].has_cek)
			continue;
		aux_log(AUX_LOG_WARN, "auxfs",
			"content-key rotation rejected after key open");
		return -EBUSY;
	}
	memcpy(provider->cek_wrap_key, key, AUX_INSTALL_KEY_SIZE);
	provider->has_cek_wrap_key = 1;
	if (provider->has_install_id) {
		int result = open_content_keys(provider);

		aux_install_wipe(provider->cek_wrap_key,
			sizeof(provider->cek_wrap_key));
		provider->has_cek_wrap_key = 0;
		return result;
	}
	return 0;
}

int auxfs_provider_set_stage2_key(struct auxfs_provider *provider,
	const uint8_t key[AUX_INSTALL_KEY_SIZE])
{
	if (!provider || !key || provider->started != 1)
		return -EINVAL;
	memcpy(provider->stage2_key, key, AUX_INSTALL_KEY_SIZE);
	provider->has_stage2_key = 1;
	return 0;
}

void auxfs_provider_destroy(struct auxfs_provider *provider)
{
	if (!provider)
		return;
	auxfs_catalog_dead(&provider->catalog);
	aux_install_wipe(provider->cek_wrap_key, sizeof(provider->cek_wrap_key));
	aux_install_wipe(provider->stage2_key, sizeof(provider->stage2_key));
	aux_install_wipe(provider->install_id, sizeof(provider->install_id));
	free(provider->manifest_data);
	provider->manifest_data = NULL;
	provider->manifest_size = 0;
	provider->has_cek_wrap_key = 0;
	provider->has_stage2_key = 0;
	provider->has_install_id = 0;
}
