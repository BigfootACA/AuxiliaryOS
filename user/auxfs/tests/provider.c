// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../auxfs.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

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
	puts("auxfs provider: 6 regression groups passed");
	return 0;
}
