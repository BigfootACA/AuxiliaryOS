/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <compress.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "image.h"

int image_emit(struct image_output *out, const uint8_t *data, size_t len)
{
	if (out->offset > out->capacity || len > out->capacity - out->offset)
		return EFBIG;
	int error = out->emit(out->ctx, out->offset, data, len);
	if (!error)
		out->offset += len;
	return error;
}

static int compressed_eof(int fd, const compressor_io *io)
{
	uint8_t extra;
	ssize_t used;
	if (io->input_used != io->input_size)
		return EBADMSG;
	do used = read(fd, &extra, 1); while (used < 0 && errno == EINTR);
	if (used > 0)
		return EBADMSG;
	return used < 0 ? errno : 0;
}

int fastboot_image(int fd, uint64_t capacity, uint64_t output_limit,
		   uint64_t codec_limit, fastboot_emit emit, void *ctx,
		   uint64_t *length)
{
	uint8_t prefix[16];
	struct image_output *out;
	int error;
	ssize_t n;
	if (!emit || !length)
		return EINVAL;
	if (lseek(fd, 0, SEEK_SET) < 0)
		return errno;
	do n = read(fd, prefix, sizeof(prefix)); while (n < 0 && errno == EINTR);
	if (n <= 0)
		return n ? errno : EBADMSG;
	if (lseek(fd, 0, SEEK_SET) < 0)
		return errno;
	if (!(out = calloc(1, sizeof(*out))))
		return ENOMEM;
	out->capacity = capacity;
	out->emit = emit;
	out->ctx = ctx;
	if (n >= 4 && !memcmp(prefix, "\x3a\xff\x26\xed", 4))
		error = sparse_image(fd, out);
	else if (compressor_is_compressed(prefix, (size_t)n))
		error = compressed_image(fd, out, prefix, n, output_limit,
					 codec_limit);
	else {
		if (lseek(fd, 0, SEEK_SET) < 0)
			error = errno;
		else {
			error = 0;
			while ((n = read(fd, out->buffer, sizeof(out->buffer))) > 0) {
				error = image_emit(out, out->buffer, (size_t)n);
				if (error)
					break;
			}
			if (n < 0)
				error = errno;
		}
	}
	if (!error && !out->offset)
		error = EBADMSG;
	*length = out->offset;
	free(out);
	return error;
}

int compressed_image(int fd, struct image_output *out, const void *prefix,
		     size_t prefix_len, uint64_t output_limit,
		     uint64_t codec_limit)
{
	compressor *codec = compressor_get_by_format(prefix, prefix_len);
	compressor_options options;
	compressor_stream *stream = NULL;
	compressor_step step = COMPRESSOR_STEP_MORE;
	compressor_io io = {0};
	uint8_t *input = NULL;
	bool eof = false;
	int error;

	if (!codec)
		return ENOTSUP;
	if ((error = compressor_options_init(codec, &options)))
		return error;
	options.output_limit = output_limit ? output_limit : out->capacity;
	options.memory_limit = codec_limit ? (size_t)codec_limit : 1U;
	options.window_limit = codec_limit > (8U << 20) ?
		(size_t)codec_limit - (4U << 20) :
		(codec_limit ? (size_t)codec_limit / 2U : 1U);
	if (options.window_limit < 1024U)
		options.window_limit = 1024U;
	if ((error = compressor_stream_open(codec, COMPRESSOR_OP_DECOMPRESS,
					    &options, &stream))) {
		return error;
	}
	if (!(input = malloc(sizeof(out->buffer)))) {
		compressor_stream_close(stream);
		return ENOMEM;
	}
	for (;;) {
		if (!eof && (!io.input_size ||
			     io.input_used >= io.input_size)) {
			ssize_t used = read(fd, input, sizeof(out->buffer));
			if (used < 0 && errno == EINTR) continue;
			if (used < 0) {
				error = errno;
				break;
			}
			io.input = input;
			io.input_size = (size_t)used;
			io.input_used = 0;
			if (!used) eof = true;
		}
		io.output = out->buffer;
		io.output_size = sizeof(out->buffer);
		io.output_used = 0;
		error = eof ? compressor_stream_finish(stream, &io, &step) :
			compressor_stream_process(stream, &io, &step);
		if (error)
			break;
		if (io.output_used &&
		    (error = image_emit(out, out->buffer, io.output_used)))
			break;
		if (step == COMPRESSOR_STEP_DONE || step == COMPRESSOR_STEP_MEMBER) {
			error = compressed_eof(fd, &io);
			break;
		}
		if (eof && step != COMPRESSOR_STEP_OUTPUT) {
			error = EBADMSG;
			break;
		}
	}
	free(input);
	compressor_stream_close(stream);
	return error;
}
