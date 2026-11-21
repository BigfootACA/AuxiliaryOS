// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../auxfs.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "auxinstall-vectors.h"

struct fake_transport {
	uint8_t *input;
	size_t input_size;
	size_t input_offset;
	uint64_t clock;
	uint64_t first_deadline;
	int have_deadline;
	int deadline_changed;
	uint32_t request_id;
	unsigned int request_count;
};

static void put16(uint8_t *buffer, uint16_t value)
{
	buffer[0] = (uint8_t)value;
	buffer[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *buffer, uint32_t value)
{
	for (unsigned int index = 0; index < 4; index++)
		buffer[index] = (uint8_t)(value >> (index * 8));
}

static void put64(uint8_t *buffer, uint64_t value)
{
	for (unsigned int index = 0; index < 8; index++)
		buffer[index] = (uint8_t)(value >> (index * 8));
}

static size_t append_frame(uint8_t *buffer, size_t offset, uint16_t type,
	uint16_t flags, uint32_t request_id, const void *payload, size_t length)
{
	memcpy(buffer + offset, AUX_PROVIDER_MAGIC, 4);
	put16(buffer + offset + 4, type);
	put16(buffer + offset + 6, flags);
	put32(buffer + offset + 8, request_id);
	put32(buffer + offset + 12, (uint32_t)length);
	if (length)
		memcpy(buffer + offset + AUX_PROVIDER_HEADER_SIZE, payload, length);
	return offset + AUX_PROVIDER_HEADER_SIZE + length;
}

static int fake_read(void *context, void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	struct fake_transport *fake = context;

	if (!fake->have_deadline) {
		fake->first_deadline = deadline;
		fake->have_deadline = 1;
	} else if (fake->first_deadline != deadline) {
		fake->deadline_changed = 1;
	}
	if (fake->input_offset + length > fake->input_size)
		return AUX_PROVIDER_E_IO;
	memcpy(buffer, fake->input + fake->input_offset, length);
	fake->input_offset += length;
	*transferred = length;
	fake->clock++;
	return AUX_PROVIDER_OK;
}

static int fake_write(void *context, const void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	struct fake_transport *fake = context;
	const uint8_t *bytes = buffer;

	(void)deadline;
	if (length >= AUX_PROVIDER_HEADER_SIZE &&
		!memcmp(bytes, AUX_PROVIDER_MAGIC, 4)) {
		fake->request_count++;
		fake->request_id = (uint32_t)bytes[8] |
			((uint32_t)bytes[9] << 8) |
			((uint32_t)bytes[10] << 16) |
			((uint32_t)bytes[11] << 24);
	}
	*transferred = length;
	fake->clock++;
	return AUX_PROVIDER_OK;
}

static uint64_t fake_clock(void *context)
{
	return ((struct fake_transport *)context)->clock++;
}

static void provider_init(struct auxfs_provider *provider,
	struct fake_transport *fake)
{
	memset(provider, 0, sizeof(*provider));
	provider->started = 1;
	provider->max_frame = AUX_PROVIDER_DEFAULT_MAX_FRAME;
	provider->next_request = 1;
	provider->transport = (struct auxfs_transport){
		.input = -1, .output = -1,
	};
	provider->wire = (struct aux_provider_transport){
		.context = fake,
		.read = fake_read,
		.write = fake_write,
		.clock = fake_clock,
		.timeout_ms = AUX_PROVIDER_DEFAULT_TIMEOUT_MS,
		.max_frame = provider->max_frame,
	};
}

static void provider_cleanup(struct auxfs_provider *provider,
	struct fake_transport *fake)
{
	(void)fake;
	auxfs_provider_destroy(provider);
}

static void vector_hash(const void *data, size_t size,
	uint8_t output[AUX_INSTALL_SHA256_SIZE])
{
	struct aux_install_sha256 hash;

	aux_install_sha256_init(&hash);
	assert(aux_install_sha256_update(&hash, data, size) == 0);
	aux_install_sha256_final(&hash, output);
}

static int vector_lookup(void *context,
	const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];

	vector_hash(context, AUX_INSTALL_PUBLIC_KEY_SIZE, digest);
	if (memcmp(id, digest, AUX_INSTALL_KEY_ID_SIZE))
		return AUX_INSTALL_E_KEY;
	memcpy(public_key, context, AUX_INSTALL_PUBLIC_KEY_SIZE);
	return AUX_INSTALL_OK;
}

static void test_manifest_defers_artifact_reads(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct aux_install_manifest manifest;
	struct aux_install_artifact artifact;
	struct auxfs_file *manifest_file;
	uint8_t *frames;
	uint8_t response[20];
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!aux_install_manifest_verify(v_manifest, sizeof(v_manifest), 0,
		vector_lookup, (void *)v_manifest_public, &manifest));
	assert(!auxfs_catalog_add(&provider->catalog,
		AUX_PROVIDER_MANIFEST_NAME, strlen(AUX_PROVIDER_MANIFEST_NAME),
		AUXFS_FILE_PLAIN, sizeof(v_manifest), sizeof(v_manifest)));
	manifest_file = &provider->catalog.files[provider->catalog.count - 1];
	vector_hash(v_manifest, sizeof(v_manifest), manifest_file->cipher_sha256);
	for (size_t index = 0; index < manifest.artifact_count; index++) {
		struct auxfs_file *file;
		enum auxfs_file_kind kind;

		assert(!aux_install_manifest_artifact(&manifest, index, &artifact));
		kind = artifact.encoding == AUX_INSTALL_PLAIN ? AUXFS_FILE_PLAIN :
			artifact.encoding == AUX_INSTALL_CHUNKED ? AUXFS_FILE_CHUNKED :
			AUXFS_FILE_SEALED;
		assert(!auxfs_catalog_add(&provider->catalog,
			(const char *)artifact.name.data, artifact.name.size, kind,
			artifact.plain_size, artifact.cipher_size));
		file = &provider->catalog.files[provider->catalog.count - 1];
		memcpy(file->cipher_sha256, artifact.cipher_sha256,
			sizeof(file->cipher_sha256));
	}
	frames = malloc(sizeof(v_manifest) + 3 * AUX_PROVIDER_HEADER_SIZE + 20);
	assert(frames);
	put64(response, 11);
	put64(response + 8, sizeof(v_manifest));
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, v_manifest, sizeof(v_manifest));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(auxfs_provider_verify_manifest(provider, 0, vector_lookup,
		(void *)v_manifest_public) == 0);
	assert(fake.input_offset == frame_size);
	assert(fake.request_count == 3);
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
}

static void test_hashtree_role_uses_verified_data(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *parent, *tree_file;
	static const uint8_t tree_name[] = "tree.hashtree";
	uint8_t good_tree[sizeof(v_one_leaf_tree)];
	uint8_t forged_tree[sizeof(good_tree)];
	uint8_t frames[4 * AUX_PROVIDER_HEADER_SIZE + 20 +
		2 * sizeof(good_tree)];
	uint8_t response[20], output[sizeof(good_tree)];
	uint32_t received;
	uint32_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "parent", 6,
		AUXFS_FILE_PLAIN, 37, 37));
	assert(!auxfs_catalog_add(&provider->catalog, (const char *)tree_name,
		sizeof(tree_name) - 1, AUXFS_FILE_PLAIN, sizeof(good_tree),
		sizeof(good_tree)));
	parent = &provider->catalog.files[0];
	tree_file = &provider->catalog.files[1];
	parent->manifest_ready = 1;
	tree_file->manifest_ready = 1;
	tree_file->manifest_artifact.role = AUX_INSTALL_ROLE_HASH_TREE;
	parent->manifest_artifact.hashtree.name.data = tree_name;
	parent->manifest_artifact.hashtree.name.size = sizeof(tree_name) - 1;
	parent->manifest_artifact.hashtree.leaf_size =
		AUX_INSTALL_HASHTREE_LEAF_SIZE;
	memcpy(parent->manifest_artifact.hashtree.root, v_one_leaf_root,
		sizeof(parent->manifest_artifact.hashtree.root));
	memcpy(good_tree, v_one_leaf_tree, sizeof(good_tree));
	memcpy(forged_tree, good_tree, sizeof(forged_tree));
	forged_tree[sizeof(forged_tree) - 1] ^= 1;
	vector_hash(good_tree, sizeof(good_tree), tree_file->cipher_sha256);
	put64(response, 0x61);
	put64(response + 8, sizeof(good_tree));
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, good_tree, sizeof(good_tree));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 4, forged_tree, sizeof(forged_tree));
	fake.input = frames;
	fake.input_size = frame_size;
	assert(auxfs_provider_read_file(provider, tree_file, 0x60, 0, output,
		sizeof(output), &received) == 0);
	assert(received == sizeof(output) && !memcmp(output, good_tree,
		sizeof(output)) && fake.request_count == 3 &&
		fake.input_offset == 3 * AUX_PROVIDER_HEADER_SIZE + 20 + sizeof(good_tree));
	assert(provider->started == 1);
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_full_chunk_ciphertext(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t *payload = malloc(AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE);
	uint8_t *frames = malloc(AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE +
		2 * AUX_PROVIDER_HEADER_SIZE);
	uint32_t received = 0;
	size_t offset;

	assert(provider && payload && frames);
	for (size_t index = 0; index < AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE;
		index++)
		payload[index] = (uint8_t)index;
	offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, payload,
		AUXFS_READ_LIMIT);
	offset = append_frame(frames, offset, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1,
		payload + AUXFS_READ_LIMIT, AUX_INSTALL_TAG_SIZE);
	fake.input = frames;
	fake.input_size = offset;
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, payload,
		AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE, &received) == 0);
	assert(received == AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE);
	assert(!memcmp(payload, frames + AUX_PROVIDER_HEADER_SIZE,
		AUXFS_READ_LIMIT));
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
	free(payload);
}

static void test_deadline_and_fragment_limit(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t *frames = malloc(4097 * (AUX_PROVIDER_HEADER_SIZE + 1));
	uint8_t value = 0x5a;
	uint8_t *output = malloc(4097);
	uint32_t received;
	size_t offset = 0;

	assert(provider && frames && output);
	for (size_t index = 0; index < 4096; index++)
		offset = append_frame(frames, offset, AUX_PROVIDER_READ_REPLY,
			AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, &value, 1);
	offset = append_frame(frames, offset, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, &value, 1);
	fake.input = frames;
	fake.input_size = offset;
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) < 0);
	assert(!fake.deadline_changed);
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
	free(output);
}

static void test_short_final_and_partial_error(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t frames[2 * (AUX_PROVIDER_HEADER_SIZE + 4)];
	uint8_t output[4] = {0x7f, 0x7f, 0x7f, 0x7f};
	uint8_t short_data[3] = {1, 2, 3};
	uint8_t error[4];
	uint32_t received;
	size_t offset;

	offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, short_data, sizeof(short_data));
	fake.input = frames;
	fake.input_size = offset;
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) < 0);
	assert(output[0] == 0x7f && output[1] == 0x7f &&
		output[2] == 0x7f && output[3] == 0x7f);
	provider_cleanup(provider, &fake);

	put32(error, AUX_PROVIDER_E_RANGE);
	offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, short_data, 2);
	offset = append_frame(frames, offset, AUX_PROVIDER_ERROR,
		AUX_PROVIDER_FLAG_REPLY, 1, error, sizeof(error));
	fake = (struct fake_transport){.input = frames, .input_size = offset};
	memset(output, 0x7f, sizeof(output));
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) == -EINVAL);
	assert(provider->started == 1 && output[0] == 0x7f && output[1] == 0x7f);
	provider_cleanup(provider, &fake);

	for (unsigned int index = 0; index < 2; index++) {
		uint32_t fatal_error = index ? AUX_PROVIDER_E_IO : AUX_PROVIDER_E_EOF;
		put32(error, fatal_error);
		offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
			AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, short_data, 2);
		offset = append_frame(frames, offset, AUX_PROVIDER_ERROR,
			AUX_PROVIDER_FLAG_REPLY, 1, error, sizeof(error));
		fake = (struct fake_transport){.input = frames, .input_size = offset};
		memset(output, 0x7f, sizeof(output));
		provider_init(provider, &fake);
		assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
			&received) == -EIO);
		assert(provider->started < 0 && output[0] == 0x7f && output[1] == 0x7f);
		provider_cleanup(provider, &fake);
	}
	free(provider);
}

static void test_empty_eof(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t frame[AUX_PROVIDER_HEADER_SIZE];
	uint8_t output;
	uint32_t received;

	append_frame(frame, 0, AUX_PROVIDER_READ_REPLY, AUX_PROVIDER_FLAG_REPLY,
		1, NULL, 0);
	fake.input = frame;
	fake.input_size = sizeof(frame);
	assert(provider);
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 4096, &output, 0, &received) == 0);
	assert(received == 0 && fake.input_offset == sizeof(frame));
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_request_id_wrap(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t frame[AUX_PROVIDER_HEADER_SIZE + 20];
	uint8_t response[20] = {0};
	uint64_t handle, size;
	size_t frame_size;

	put64(response, 7);
	put64(response + 8, 0);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frame, 0, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, UINT32_MAX, response, sizeof(response));
	fake.input = frame;
	fake.input_size = frame_size;
	assert(provider);
	provider_init(provider, &fake);
	provider->next_request = UINT32_MAX;
	assert(auxfs_provider_open(provider, "x", 1, &handle, &size) == 0);
	assert(fake.request_id == UINT32_MAX);
	assert(auxfs_provider_open(provider, "x", 1, &handle, &size) < 0);
	assert(fake.request_count == 1);
	assert(provider->started < 0);
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_read_past_eof(void)
{
	struct auxfs_file file = {
		.kind = AUXFS_FILE_PLAIN,
		.plain_size = 4,
		.provider_size = 4,
	};
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	uint8_t output = 0;
	uint32_t received = UINT32_MAX;

	assert(provider);
	provider->started = 1;
	assert(auxfs_provider_read_file(provider, &file, 1, 5, &output, 1,
		&received) == 0);
	assert(received == 0);
	free(provider);
}

int main(void)
{
	test_full_chunk_ciphertext();
	test_deadline_and_fragment_limit();
	test_short_final_and_partial_error();
	test_empty_eof();
	test_request_id_wrap();
	test_read_past_eof();
	test_manifest_defers_artifact_reads();
	test_hashtree_role_uses_verified_data();
	puts("auxfs provider: 8 regression groups passed");
	return 0;
}
