/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "color-selftest"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include <kernel/video/color.h>

static unsigned passed, failed;

static void check(bool ok, const char *msg)
{
	if (ok) {
		passed++;
		return;
	}
	failed++;
	log_error("FAIL: %s", msg);
}

static void fill_bytes(uint8_t *buf, size_t len, uint32_t seed)
{
	uint32_t x = seed ^ 0xa5a55a5aU;
	for (size_t i = 0; i < len; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		buf[i] = (uint8_t)x;
	}
	/* Force extreme channel edge values at the start of every test buffer. */
	if (len >= 16) {
		static const uint8_t edges[16] = {
			0x00, 0x01, 0x7f, 0x80, 0xfe, 0xff, 0x1f, 0x3f,
			0x22, 0x33, 0x44, 0x11, 0x00, 0xff, 0xaa, 0x55,
		};
		memcpy(buf, edges, 16);
	}
}

static void verify_backend_pair(color_convertor *conv, color_format from,
				color_format to, size_t w, size_t h,
				color_convertor_arg *arg, uint8_t *src,
				uint8_t *dst, uint8_t *ref)
{
	size_t slen, dlen;
	int r;
	if (!color_image_size(from, w, h, &slen) ||
	    !color_image_size(to, w, h, &dlen))
		return;
	fill_bytes(src, slen, (uint32_t)(from * 31U + to * 17U + w + h));
	memset(dst, 0xc3, dlen);
	memset(ref, 0x3c, dlen);
	r = color_convert_reference(w, h, from, src, to, ref, arg);
	if (r)
		return;
	r = color_convertor_call_direct(conv, w, h, from, src, to, dst, arg);
	if (r == ENOTSUP || r == EBUSY)
		return;
	if (r != 0) {
		failed++;
		log_error("FAIL: %s %u->%u (%zux%zu) returned %d",
			  conv->name ?: "unknown", from, to, w, h, r);
		return;
	}
	if (memcmp(dst, ref, dlen) != 0) {
		failed++;
		log_error(
			"FAIL: %s %u->%u (%zux%zu add_alpha=%u) output mismatch",
			conv->name ?: "unknown", from, to, w, h,
			arg && arg->add_alpha ? 1U : 0U);
		return;
	}
	passed++;
}

static int color_convert_selftest(void)
{
	static const color_format fmts[] = {
		FORMAT_ARGB8888, FORMAT_ABGR8888, FORMAT_RGBA8888,
		FORMAT_BGRA8888, FORMAT_RGB888,	  FORMAT_BGR888,
		FORMAT_RGB565,	 FORMAT_BGR565,
	};
	static const size_t sizes[][2] = {
		{ 1, 1 },  { 3, 1 },  { 7, 1 },	 { 15, 1 },  { 16, 1 },
		{ 17, 1 }, { 31, 1 }, { 33, 1 }, { 64, 64 },
	};
	color_convertor *all[64];
	uint64_t prios[64];
	size_t count;
	uint8_t *src, *dst, *ref;
	size_t max_bytes = 64U * 64U * 4U;

	passed = failed = 0;
	src = malloc(max_bytes);
	dst = malloc(max_bytes);
	ref = malloc(max_bytes);
	check(src && dst && ref, "allocate test buffers");
	if (!src || !dst || !ref)
		goto out;

	color_convertor_init();
	count = color_convertor_list(all, prios, ARRAYLEN(all));
	check(count >= 2, "at least two color convertors registered");

	/* Verify every benchmark-capable backend bit-for-bit against scalar reference. */
	for (size_t b = 0; b < count; b++) {
		color_convertor *conv = all[b];
		if (!conv || !(conv->flags & COLOR_CONVERTOR_FLAG_BENCH))
			continue;
		for (size_t fi = 0; fi < ARRAYLEN(fmts); fi++) {
			for (size_t ti = 0; ti < ARRAYLEN(fmts); ti++) {
				if (fmts[fi] == fmts[ti])
					continue;
				for (size_t si = 0; si < ARRAYLEN(sizes);
				     si++) {
					color_convertor_arg a_ff = {
						.add_alpha = true, .alpha = 0xff
					};
					color_convertor_arg a_7f = {
						.add_alpha = true, .alpha = 0x7f
					};
					verify_backend_pair(conv, fmts[fi],
							    fmts[ti],
							    sizes[si][0],
							    sizes[si][1], NULL,
							    src, dst, ref);
					verify_backend_pair(conv, fmts[fi],
							    fmts[ti],
							    sizes[si][0],
							    sizes[si][1], &a_ff,
							    src, dst, ref);
					verify_backend_pair(conv, fmts[fi],
							    fmts[ti],
							    sizes[si][0],
							    sizes[si][1], &a_7f,
							    src, dst, ref);
				}
			}
		}
	}

	/* Verify in-place 32-bit swap and 24-bit swap via public color_convert API. */
	fill_bytes(src, 64U * 4U, 0x12345678U);
	memcpy(dst, src, 64U * 4U);
	check(color_convert_reference(64, 1, FORMAT_RGBA8888, src,
				      FORMAT_BGRA8888, ref, NULL) == 0 &&
		      color_convert(64, 1, FORMAT_RGBA8888, dst,
				    FORMAT_BGRA8888, dst, NULL) == 0 &&
		      memcmp(dst, ref, 64U * 4U) == 0,
	      "in-place 32-bit channel swap matches reference");

	fill_bytes(src, 33U * 3U, 0x87654321U);
	memcpy(dst, src, 33U * 3U);
	check(color_convert_reference(33, 1, FORMAT_RGB888, src, FORMAT_BGR888,
				      ref, NULL) == 0 &&
		      color_convert(33, 1, FORMAT_RGB888, dst, FORMAT_BGR888,
				    dst, NULL) == 0 &&
		      memcmp(dst, ref, 33U * 3U) == 0,
	      "in-place 24-bit channel swap matches reference");

	/* Run multi-threaded benchmark synchronously and verify priority re-ranking. */
	check(color_convertor_benchmark_now() == 0,
	      "multi-threaded color benchmark succeeds");
	count = color_convertor_list(all, prios, ARRAYLEN(all));
	bool sorted = true;
	for (size_t i = 1; i < count; i++)
		if (prios[i - 1] > prios[i])
			sorted = false;
	check(sorted,
	      "convertor registry remains sorted by priority after benchmark");

	color_convertor *top =
		color_convertor_get(FORMAT_RGBA8888, FORMAT_BGRA8888);
	check(top != NULL, "top convertor resolved after benchmark");
	uint64_t top_prio = UINT64_MAX;
	check(top && color_convertor_get_priority(top, &top_prio) == 0 &&
		      top_prio < COLOR_CONVERTOR_PRIO_SCALAR,
	      "ranked top convertor received tuned priority");

	/* Verify public color_convert still matches reference after re-ranking. */
	fill_bytes(src, max_bytes, 0xdeadbeefU);
	check(color_convert_reference(64, 64, FORMAT_RGBA8888, src,
				      FORMAT_BGRA8888, ref, NULL) == 0 &&
		      color_convert(64, 64, FORMAT_RGBA8888, src,
				    FORMAT_BGRA8888, dst, NULL) == 0 &&
		      memcmp(dst, ref, max_bytes) == 0,
	      "post-benchmark RGBA8888->BGRA8888 matches reference");

	color_convertor_arg opaque = { .add_alpha = true, .alpha = 0xff };
	check(color_convert_reference(64, 64, FORMAT_RGB565, src,
				      FORMAT_BGRA8888, ref, &opaque) == 0 &&
		      color_convert(64, 64, FORMAT_RGB565, src, FORMAT_BGRA8888,
				    dst, &opaque) == 0 &&
		      memcmp(dst, ref, max_bytes) == 0,
	      "post-benchmark RGB565->BGRA8888 matches reference");

out:
	free(src);
	free(dst);
	free(ref);
	log_info("color convert selftest done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(
	color_convert, "color-convert",
	"Hardware/SIMD/SVE/SVE2 color convertor correctness and priority benchmark",
	color_convert_selftest, SELFTEST_DEFAULT);
