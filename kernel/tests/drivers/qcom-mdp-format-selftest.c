// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-mdp-format-test"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/interaction/display/qcom/format.h"

static unsigned int passed, failed;

static void check(bool good, color_format format, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: format %u: %s", (unsigned int)format, message);
	}
}

static bool unpack_pixel(const qcom_mdp_format *format, const uint8_t *pixel,
			 size_t bytes, color *result)
{
	static const uint8_t rgb_bits[] = { 4, 5, 6, 8 };
	static const uint8_t alpha_bits[] = { 1, 4, 6, 8 };
	uint32_t raw = 0, seen = 0, offset = 0, components[4] = { 0 };
	uint32_t count = ((format->src_format >> 12) & 7) + 1;
	bool alpha = (format->src_format & BIT(8)) != 0;

	if (!bytes || bytes > 4 || format->bytes != bytes || count > 4 ||
	    ((format->src_format >> 9) & 3) + 1 != bytes || format->alpha != alpha ||
	    !(format->src_format & BIT(17)) ||
	    (format->src_format & ((3U << 30) | (3U << 23) | (3U << 19))))
		return false;
	for (size_t i = 0; i < bytes; i++)
		raw |= (uint32_t)pixel[i] << (i * 8);
	for (uint32_t i = 0; i < count; i++) {
		unsigned int component = (format->unpack >> (i * 8)) & 0xff;
		unsigned int width, maximum, sample;

		if (component > 3 || (seen & BIT(component)) || (!alpha && component == 3))
			return false;
		width = component == 3 ? alpha_bits[(format->src_format >> 6) & 3] :
			rgb_bits[(format->src_format >> (component * 2)) & 3];
		if (offset + width > bytes * 8)
			return false;
		maximum = (1U << width) - 1;
		sample = (raw >> offset) & maximum;
		components[component] = (sample * 255 + maximum / 2) / maximum;
		offset += width;
		seen |= BIT(component);
	}
	if (offset != bytes * 8 || seen != (alpha ? 15U : 7U))
		return false;
	*result = color_gen_argb(components[3], components[2], components[0], components[1]);
	return true;
}

static bool same_channels(color actual, color expected, bool alpha)
{
	return actual.red == expected.red && actual.green == expected.green &&
		actual.blue == expected.blue && (!alpha || actual.alpha == expected.alpha);
}

static int qcom_mdp_format_selftest(void)
{
	static const struct {
		color_format format;
		uint8_t bytes[4];
		size_t length;
	} vectors[] = {
		{ FORMAT_ARGB8888, { 0x5a, 0xff, 0x00, 0x00 }, 4 },
		{ FORMAT_ABGR8888, { 0x5a, 0x00, 0x00, 0xff }, 4 },
		{ FORMAT_BGRA8888, { 0x00, 0x00, 0xff, 0x5a }, 4 },
		{ FORMAT_RGBA8888, { 0xff, 0x00, 0x00, 0x5a }, 4 },
		{ FORMAT_RGB888, { 0xff, 0x00, 0x00 }, 3 },
		{ FORMAT_BGR888, { 0x00, 0x00, 0xff }, 3 },
		{ FORMAT_RGB565, { 0x1f, 0x00 }, 2 },
		{ FORMAT_BGR565, { 0x00, 0xf8 }, 2 },
	};
	const color inputs[] = {
		color_gen_argb(0x00, 0xff, 0x00, 0x00),
		color_gen_argb(0x5a, 0x00, 0xff, 0x00),
		color_gen_argb(0xff, 0x00, 0x00, 0xff),
		color_gen_argb(0x31, 0x12, 0x6b, 0xd3),
	};
	color red = color_gen_argb(0x5a, 0xff, 0x00, 0x00);
	qcom_mdp_format format;

	passed = failed = 0;
	for (size_t i = 0; i < ARRAY_SIZE(vectors); i++) {
		color_format native = vectors[i].format;
		color actual, expected;
		uint8_t pixel[4];
		int r = qcom_mdp_format_from_color(native, &format);

		check(!r && unpack_pixel(&format, vectors[i].bytes, vectors[i].length, &actual) &&
		      same_channels(actual, red, format.alpha), native,
		      "raw native red pixels select the red hardware component and preserve alpha");
		for (size_t j = 0; j < ARRAY_SIZE(inputs); j++) {
			check(!r && !color_gen_pixel(native, inputs[j], pixel) &&
			      !color_convert(1, 1, native, pixel, FORMAT_ARGB8888,
					     &expected, NULL) &&
			      unpack_pixel(&format, pixel, vectors[i].length, &actual) &&
			      same_channels(actual, expected, format.alpha), native,
			      "real native conversion agrees with hardware channel widths and unpack order");
		}
	}
	check(qcom_mdp_format_from_color(FORMAT_NONE, &format) == ENOTSUP, FORMAT_NONE,
	      "unsupported pixel layouts remain unsupported");
	check(qcom_mdp_format_from_color(FORMAT_BGRA8888, NULL) == EINVAL, FORMAT_BGRA8888,
	      "reject a missing hardware format result");
	log_info("Qualcomm MDP format self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_mdp_format, "qcom-mdp-format",
			 "Qualcomm native pixel conversion and hardware unpack",
			 qcom_mdp_format_selftest, SELFTEST_DEFAULT);
