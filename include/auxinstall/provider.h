/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_PROVIDER_H
#define AUXINSTALL_PROVIDER_H

#include <stddef.h>
#include <stdint.h>

/*
 * The provider transport is deliberately independent of USB, auxfs, and
 * sockets.  A transport supplies complete frames to the parser below.
 */
#define AUX_PROVIDER_MAGIC "AUXP"
#define AUX_PROVIDER_HEADER_SIZE 16U
#define AUX_PROVIDER_PROTOCOL_VERSION 1U
#define AUX_PROVIDER_DEFAULT_MAX_FRAME (1024U * 1024U)
#define AUX_PROVIDER_MAX_FRAME (16U * 1024U * 1024U)
#define AUX_PROVIDER_DEFAULT_TIMEOUT_MS 30000U
#define AUX_PROVIDER_MAX_IN_FLIGHT 4U
#define AUX_PROVIDER_MAX_FRAGMENTS 4096U
#define AUX_PROVIDER_HELLO_PAYLOAD_SIZE 16U
#define AUX_PROVIDER_MANIFEST_NAME "AUXINSTALL1.manifest"

enum aux_provider_message_type {
	AUX_PROVIDER_HELLO = 1,
	AUX_PROVIDER_HELLO_REPLY = 2,
	AUX_PROVIDER_FILES = 3,
	AUX_PROVIDER_OPEN = 4,
	AUX_PROVIDER_OPEN_REPLY = 5,
	AUX_PROVIDER_READ = 6,
	AUX_PROVIDER_READ_REPLY = 7,
	AUX_PROVIDER_STAT = 8,
	AUX_PROVIDER_STAT_REPLY = 9,
	AUX_PROVIDER_CLOSE = 10,
	AUX_PROVIDER_CLOSE_REPLY = 11,
	AUX_PROVIDER_ERROR = 0x7fff,
};

enum aux_provider_message_flags {
	/* Required in every reply, including HELLO_REPLY and ERROR. */
	AUX_PROVIDER_FLAG_REPLY = 1U << 0,
	/* READ_REPLY chunks continue for this request when MORE is set. */
	AUX_PROVIDER_FLAG_MORE = 1U << 1,
};

enum aux_provider_feature {
	AUX_PROVIDER_FEATURE_RANGE_READ = 1ULL << 0,
	AUX_PROVIDER_FEATURE_JSON_FILES = 1ULL << 1,
	AUX_PROVIDER_FEATURE_DEADLINE = 1ULL << 2,
};

/* OPEN mode is an operation request.  Providers never write files. */
enum aux_provider_open_mode {
	AUX_PROVIDER_OPEN_READ = 1U << 0,
	AUX_PROVIDER_OPEN_SEQUENTIAL = 1U << 1,
};

/* REPLY mode describes the opened object and its safe access properties. */
enum aux_provider_file_mode {
	AUX_PROVIDER_FILE_REGULAR = 1U << 0,
	AUX_PROVIDER_FILE_DIRECTORY = 1U << 1,
	AUX_PROVIDER_FILE_READABLE = 1U << 8,
	AUX_PROVIDER_FILE_SEEKABLE = 1U << 9,
};

enum aux_provider_status {
	AUX_PROVIDER_OK = 0,
	AUX_PROVIDER_E_ARGUMENT = 1,
	AUX_PROVIDER_E_FRAME = 2,
	AUX_PROVIDER_E_VERSION = 3,
	AUX_PROVIDER_E_LIMIT = 4,
	AUX_PROVIDER_E_TIMEOUT = 5,
	AUX_PROVIDER_E_EOF = 6,
	AUX_PROVIDER_E_IO = 7,
	AUX_PROVIDER_E_PROTOCOL = 8,
	AUX_PROVIDER_E_NOT_FOUND = 9,
	AUX_PROVIDER_E_ACCESS = 10,
	AUX_PROVIDER_E_RANGE = 11,
	AUX_PROVIDER_E_BUSY = 12,
};

/* Host-order fields. Encode and decode the 16 wire bytes explicitly. */
struct aux_provider_frame_header {
	uint8_t magic[4];
	uint16_t type;
	uint16_t flags;
	uint32_t request_id;
	uint32_t payload_length;
};

/* HELLO and HELLO_REPLY payload.  The payload is also little-endian. */
struct aux_provider_hello {
	uint16_t version;
	uint16_t reserved;
	uint32_t max_frame;
	uint64_t features;
};

/* OPEN names are UTF-8 and are not NUL terminated on the wire. */
struct aux_provider_open_request {
	const char *name;
	size_t name_length;
	uint32_t mode;
};

struct aux_provider_open_reply {
	uint64_t handle;
	uint64_t size;
	uint32_t mode;
};

struct aux_provider_read_request {
	uint64_t handle;
	uint64_t offset;
	uint32_t length;
};

struct aux_provider_stat_request {
	uint64_t handle;
};

struct aux_provider_stat_reply {
	uint64_t size;
	uint32_t mode;
	uint32_t reserved;
};

struct aux_provider_close_request {
	uint64_t handle;
};

/* ERR payload is a status followed by an optional UTF-8 detail string. */
struct aux_provider_error {
	uint32_t code;
	const char *detail;
	size_t detail_length;
};

/* Payload layouts, little-endian with no padding. */
/* OPEN: u32 mode followed by name bytes. */
/* OPEN_REPLY: u64 handle, u64 size, u32 mode. */
/* READ: u64 handle, u64 offset, u32 length. */
/* READ_REPLY: raw bytes, optionally split with AUX_PROVIDER_FLAG_MORE. */
/* STAT: u64 handle.  STAT_REPLY: u64 size, u32 mode, u32 reserved. */
/* CLOSE: u64 handle.  CLOSE_REPLY: empty.  ERROR: u32 code, detail bytes. */

/*
 * The callbacks return a provider status and count transferred bytes.
 * The deadline is absolute monotonic time in milliseconds. A successful
 * call transferring zero bytes indicates disconnect. Use one transport
 * instance per stream and initialize failed to zero.
 */
typedef int (*aux_provider_read_fn)(void *context, void *buffer, size_t length,
	uint64_t deadline_ms, size_t *read_length);
typedef int (*aux_provider_write_fn)(void *context, const void *buffer,
	size_t length, uint64_t deadline_ms, size_t *written_length);
typedef uint64_t (*aux_provider_clock_fn)(void *context);

struct aux_provider_transport {
	void *context;
	aux_provider_read_fn read;
	aux_provider_write_fn write;
	aux_provider_clock_fn clock;
	uint32_t timeout_ms;
	uint32_t max_frame;
	uint8_t failed;
};

struct aux_provider_pending {
	uint64_t deadline_ms;
	uint32_t id;
	uint32_t bytes_left;
	uint16_t reply_type;
	uint16_t fragments;
	uint8_t read_started;
};

/* Zero-initialize once per stream. Only the device tracks pending requests. */
struct aux_provider_requests {
	uint32_t last_id;
	struct aux_provider_pending pending[AUX_PROVIDER_MAX_IN_FLIGHT];
};

/* Validate a header before allocating or reading its payload. */
int aux_provider_frame_validate(const struct aux_provider_frame_header *header,
	uint32_t max_frame);
void aux_provider_header_encode(const struct aux_provider_frame_header *header,
	uint8_t bytes[AUX_PROVIDER_HEADER_SIZE]);
int aux_provider_header_decode(struct aux_provider_frame_header *header,
	const uint8_t bytes[AUX_PROVIDER_HEADER_SIZE], uint32_t max_frame);

/* Read and write one complete frame.  Payload storage belongs to the caller. */
int aux_provider_read_frame(struct aux_provider_transport *transport,
	struct aux_provider_frame_header *header, void *payload, size_t capacity);
int aux_provider_write_frame(struct aux_provider_transport *transport,
	const struct aux_provider_frame_header *header, const void *payload);

/* Call before sending. An untouched empty final reply denotes EOF. */
int aux_provider_request_begin(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport, uint16_t type, uint32_t read_bytes,
	uint32_t *id);
/* On success, complete is one for terminal replies, including ERROR. */
int aux_provider_read_reply(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport, struct aux_provider_frame_header *header,
	void *payload, size_t capacity, int *complete);
/* Close the stream and discard all unfinished reply data after canceling. */
void aux_provider_requests_cancel(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport);

/* Encode/decode the fixed HELLO payload and negotiate common limits/features. */
int aux_provider_hello_encode(const struct aux_provider_hello *hello,
	void *payload, size_t capacity);
int aux_provider_hello_decode(struct aux_provider_hello *hello,
	const void *payload, size_t length);
int aux_provider_hello_negotiate(const struct aux_provider_hello *local,
	const struct aux_provider_hello *peer, struct aux_provider_hello *result);

/* FILES payload is UTF-8 JSON with the schema in docs/auxinstall/provider.md. */
int aux_provider_files_validate_json(const void *payload, size_t length);

#endif
