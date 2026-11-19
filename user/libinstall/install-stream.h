/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_LIBINSTALL_STREAM_H
#define AUXILIARYOS_USER_LIBINSTALL_STREAM_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define INSTALL_STREAM_SHA256_SIZE 32U
#define INSTALL_STREAM_GUID_SIZE 16U

typedef enum install_stream_kind{
	INSTALL_STREAM_ENCODED_SOURCE,
	INSTALL_STREAM_DECODED_OUTPUT,
	INSTALL_STREAM_TARGET_RANGE,
	INSTALL_STREAM_KIND_COUNT,
}install_stream_kind;

typedef struct install_stream_measurement{
	install_stream_kind kind;
	uint64_t length;
	uint8_t sha256[INSTALL_STREAM_SHA256_SIZE];
}install_stream_measurement;

typedef struct install_stream_expectation{
	bool have_length;
	uint64_t length;
	bool have_sha256;
	uint8_t sha256[INSTALL_STREAM_SHA256_SIZE];
}install_stream_expectation;

typedef struct install_stream_hasher install_stream_hasher;

/* The kind is carried into the finished measurement and checked on verify. */
extern install_stream_hasher *install_stream_hasher_begin(
	install_stream_kind kind);

/* Feed bytes in any order. A zero-length update is valid. */
extern int install_stream_hasher_update(install_stream_hasher *hasher,
	const void *data,size_t length);

/* Consumes the hasher, including on failure. */
extern int install_stream_hasher_finish(install_stream_hasher *hasher,
	install_stream_measurement *measurement);

extern void install_stream_hasher_abort(install_stream_hasher *hasher);

/* Hash an exact pread range, such as a target readback range. */
extern int install_stream_measure_fd(install_stream_kind kind,int fd,
	uint64_t offset,uint64_t length,install_stream_measurement *measurement);

/* Return -EIO for a length or digest mismatch, -EINVAL for bad arguments. */
extern int install_stream_verify(install_stream_kind kind,
	const install_stream_measurement *actual,
	const install_stream_expectation *expected);

extern const char *install_stream_kind_name(install_stream_kind kind);

#endif
