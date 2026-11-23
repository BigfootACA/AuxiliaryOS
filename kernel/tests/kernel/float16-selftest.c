// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "half-float-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<float16-internal.h>

static unsigned int failures;
static unsigned int raw_cases;
static unsigned int oracle_cases;
static unsigned int midpoint_cases;
static unsigned int abi_cases;

static float float_from_bits(uint32_t bits)
{
	float value;

	__builtin_memcpy(&value, &bits, sizeof(value));
	return value;
}

static uint32_t float_to_bits(float value)
{
	uint32_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static double double_from_bits(uint64_t bits)
{
	double value;

	__builtin_memcpy(&value, &bits, sizeof(value));
	return value;
}

static void fail_half(const char *what, uint32_t input, uint32_t got,
		      uint32_t expected)
{
	if (failures < 8)
		log_error("%s %#x: got %#x expected %#x", what, input, got,
			  expected);
	failures++;
}

static uint32_t float_bits_from_scaled(unsigned int sig, int exponent2)
{
	unsigned int width;

	if (!sig)
		return 0;
	width = 32U - (unsigned int)__builtin_clz(sig);
	return ((uint32_t)(127 + exponent2 + (int)width - 1) << 23) |
	       ((sig << (24U - width)) & 0x7fffffU);
}

static uint64_t double_bits_from_scaled(uint64_t sig, int exponent2)
{
	unsigned int width;

	if (!sig)
		return 0;
	width = 64U - (unsigned int)__builtin_clzll(sig);
	return ((uint64_t)(1023 + exponent2 + (int)width - 1) << 52) |
	       ((sig << (53U - width)) & ((1ULL << 52) - 1U));
}

static uint32_t oracle_extend(uint16_t half)
{
	uint32_t sign = (uint32_t)(half & 0x8000U) << 16;
	uint32_t exponent = (half >> 10) & 0x1fU;
	uint32_t fraction = half & 0x3ffU;

	if (exponent == 0x1fU) {
		if (!fraction)
			return sign | 0x7f800000U;
		return sign | 0x7fc00000U | (fraction << 13);
	}
	if (!exponent)
		return sign | float_bits_from_scaled(fraction, -24);
	return sign | float_bits_from_scaled(0x400U + fraction,
					     (int)exponent - 25);
}

static void half_midpoint_parts(uint16_t lower, unsigned int *sig,
				int *exponent2)
{
	unsigned int exponent = (lower >> 10) & 0x1fU;
	unsigned int fraction = lower & 0x3ffU;

	if (!exponent) {
		*sig = (unsigned int)lower * 2U + 1U;
		*exponent2 = -25;
		return;
	}
	*sig = (0x400U + fraction) * 2U + 1U;
	*exponent2 = (int)exponent - 26;
}

#if defined(__FLT16_MAX__)
extern float __extendhfsf2(_Float16 half);
extern _Float16 __truncsfhf2(float value);
extern _Float16 __truncdfhf2(double value);

static float (*volatile abi_extend_fn)(_Float16) = __extendhfsf2;
static _Float16 (*volatile abi_truncate_float_fn)(float) = __truncsfhf2;
static _Float16 (*volatile abi_truncate_double_fn)(double) = __truncdfhf2;

static _Float16 half_from_bits(uint16_t bits)
{
	_Float16 value;

	__builtin_memcpy(&value, &bits, sizeof(bits));
	return value;
}

static uint16_t half_to_bits(_Float16 value)
{
	uint16_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static cdecl_attr(noinline) float extend_half(_Float16 value)
{
	return value;
}

static cdecl_attr(noinline) _Float16 truncate_float(float value)
{
	return value;
}

static cdecl_attr(noinline) _Float16 truncate_double(double value)
{
	return value;
}
#endif

static void check_float_encode(const char *what, uint32_t input,
			       uint16_t expected)
{
	uint16_t got = __truncsfhf2_u16(float_from_bits(input));

	raw_cases++;
	if (got != expected)
		fail_half(what, input, got, expected);
#if defined(__FLT16_MAX__)
	got = half_to_bits(truncate_float(float_from_bits(input)));
	abi_cases++;
	if (got != expected)
		fail_half("compiler float encode", input, got, expected);
	got = half_to_bits(abi_truncate_float_fn(float_from_bits(input)));
	abi_cases++;
	if (got != expected)
		fail_half("ABI float encode", input, got, expected);
#endif
}

static void check_double_encode(const char *what, uint64_t input,
				uint16_t expected)
{
	uint16_t got = __truncdfhf2_u16(double_from_bits(input));

	raw_cases++;
	if (got != expected)
		fail_half(what, (uint32_t)input, got, expected);
#if defined(__FLT16_MAX__)
	got = half_to_bits(truncate_double(double_from_bits(input)));
	abi_cases++;
	if (got != expected)
		fail_half("compiler double encode", (uint32_t)input, got,
			  expected);
	got = half_to_bits(abi_truncate_double_fn(double_from_bits(input)));
	abi_cases++;
	if (got != expected)
		fail_half("ABI double encode", (uint32_t)input, got, expected);
#endif
}

static void check_extend(const char *what, uint16_t input, uint32_t expected)
{
	uint32_t got = float_to_bits(__extendhfsf2_u16(input));

	raw_cases++;
	if (got != expected)
		fail_half(what, input, got, expected);
#if defined(__FLT16_MAX__)
	got = float_to_bits(extend_half(half_from_bits(input)));
	abi_cases++;
	if (got != expected)
		fail_half("compiler extend", input, got, expected);
	got = float_to_bits(abi_extend_fn(half_from_bits(input)));
	abi_cases++;
	if (got != expected)
		fail_half("ABI extend", input, got, expected);
#endif
}

static void check_double_rounding_case(void)
{
	static const uint64_t input = 0x40abea000b742f50ULL;
	double value = double_from_bits(input);
	uint16_t direct = __truncdfhf2_u16(value);
	uint16_t via_float = __truncsfhf2_u16((float)value);

	raw_cases++;
	if (direct != 0x6afbU || via_float != 0x6afaU) {
		if (failures < 8)
			log_error("double direct %#x via float %#x", direct,
				  via_float);
		failures++;
	}
}

static void check_oracle_and_midpoints(void)
{
	uint32_t half;

	for (half = 0; half <= 0xffffU; half++) {
		uint32_t got = float_to_bits(__extendhfsf2_u16((uint16_t)half));
		uint32_t expected = oracle_extend((uint16_t)half);

		oracle_cases++;
		if (got != expected)
			fail_half("extend oracle", half, got, expected);
#if defined(__FLT16_MAX__)
		got = float_to_bits(extend_half(half_from_bits((uint16_t)half)));
		abi_cases++;
		if (got != expected)
			fail_half("compiler extend oracle", half, got,
				  expected);
#endif
	}
	for (half = 0; half < 0x7bffU; half++) {
		uint16_t lower = (uint16_t)half;
		uint16_t upper = (uint16_t)(half + 1U);
		uint16_t tie = (lower & 1U) ? upper : lower;
		unsigned int sig;
		int exponent2;
		uint32_t float_low, float_mid, float_high;
		uint64_t double_low, double_mid, double_high;

		half_midpoint_parts(lower, &sig, &exponent2);
		float_mid = float_bits_from_scaled(sig, exponent2);
		float_low = float_mid - 1U;
		float_high = float_mid + 1U;
		double_mid = double_bits_from_scaled(sig, exponent2);
		double_low = double_mid - 1U;
		double_high = double_mid + 1U;
		for (unsigned int sign = 0; sign < 2; sign++) {
			uint32_t sign32 = sign ? 0x80000000U : 0;
			uint64_t sign64 = sign ? 1ULL << 63U : 0;
			uint16_t sign16 = sign ? 0x8000U : 0;
			uint16_t got;

			got = __truncsfhf2_u16(float_from_bits(
				float_low | sign32));
			midpoint_cases++;
			if (got != (uint16_t)(lower | sign16))
				fail_half("float midpoint below", lower, got,
					  (uint16_t)(lower | sign16));
			got = __truncsfhf2_u16(float_from_bits(
				float_mid | sign32));
			midpoint_cases++;
			if (got != (uint16_t)(tie | sign16))
				fail_half("float midpoint tie", lower, got,
					  (uint16_t)(tie | sign16));
			got = __truncsfhf2_u16(float_from_bits(
				float_high | sign32));
			midpoint_cases++;
			if (got != (uint16_t)(upper | sign16))
				fail_half("float midpoint above", lower, got,
					  (uint16_t)(upper | sign16));
			got = __truncdfhf2_u16(double_from_bits(
				double_low | sign64));
			midpoint_cases++;
			if (got != (uint16_t)(lower | sign16))
				fail_half("double midpoint below", lower, got,
					  (uint16_t)(lower | sign16));
			got = __truncdfhf2_u16(double_from_bits(
				double_mid | sign64));
			midpoint_cases++;
			if (got != (uint16_t)(tie | sign16))
				fail_half("double midpoint tie", lower, got,
					  (uint16_t)(tie | sign16));
			got = __truncdfhf2_u16(double_from_bits(
				double_high | sign64));
			midpoint_cases++;
			if (got != (uint16_t)(upper | sign16))
				fail_half("double midpoint above", lower, got,
					  (uint16_t)(upper | sign16));
		}
	}
	for (unsigned int sign = 0; sign < 2; sign++) {
		uint32_t sign32 = sign ? 0x80000000U : 0;
		uint64_t sign64 = sign ? 1ULL << 63U : 0;
		uint16_t sign16 = sign ? 0x8000U : 0;
		uint32_t float_mid = float_bits_from_scaled(4095U, 4);
		uint64_t double_mid = double_bits_from_scaled(4095U, 4);
		uint16_t got;

		got = __truncsfhf2_u16(float_from_bits(
			(float_mid - 1U) | sign32));
		midpoint_cases++;
		if (got != (uint16_t)(0x7bffU | sign16))
			fail_half("float overflow below", 0x7bffU, got,
				  (uint16_t)(0x7bffU | sign16));
		got = __truncsfhf2_u16(float_from_bits(float_mid | sign32));
		midpoint_cases++;
		if (got != (uint16_t)(0x7c00U | sign16))
			fail_half("float overflow tie", 0x7bffU, got,
				  (uint16_t)(0x7c00U | sign16));
		got = __truncsfhf2_u16(float_from_bits(
			(float_mid + 1U) | sign32));
		midpoint_cases++;
		if (got != (uint16_t)(0x7c00U | sign16))
			fail_half("float overflow above", 0x7bffU, got,
				  (uint16_t)(0x7c00U | sign16));
		got = __truncdfhf2_u16(double_from_bits(
			(double_mid - 1U) | sign64));
		midpoint_cases++;
		if (got != (uint16_t)(0x7bffU | sign16))
			fail_half("double overflow below", 0x7bffU, got,
				  (uint16_t)(0x7bffU | sign16));
		got = __truncdfhf2_u16(double_from_bits(double_mid | sign64));
		midpoint_cases++;
		if (got != (uint16_t)(0x7c00U | sign16))
			fail_half("double overflow tie", 0x7bffU, got,
				  (uint16_t)(0x7c00U | sign16));
		got = __truncdfhf2_u16(double_from_bits(
			(double_mid + 1U) | sign64));
		midpoint_cases++;
		if (got != (uint16_t)(0x7c00U | sign16))
			fail_half("double overflow above", 0x7bffU, got,
				  (uint16_t)(0x7c00U | sign16));
	}
}

static int float16_selftest(void)
{
	static const struct {
		uint32_t bits;
		uint16_t half;
		const char *what;
	} float_cases[] = {
		{0x3f801000U, 0x3c00U, "tie to even down"},
		{0x3f801001U, 0x3c01U, "above tie down"},
		{0x3f801234U, 0x3c01U, "significand truncation"},
		{0x3f802fffU, 0x3c01U, "below tie up"},
		{0x3f803000U, 0x3c02U, "tie to even up"},
		{0x33800000U, 0x0001U, "minimum subnormal"},
		{0x33000001U, 0x0001U, "above half minimum subnormal tie"},
		{0x33000000U, 0x0000U, "half minimum subnormal tie"},
		{0x387fc000U, 0x03ffU, "maximum subnormal"},
		{0x387fe000U, 0x0400U, "subnormal to normal tie"},
		{0x38800000U, 0x0400U, "minimum normal"},
		{0x477fe000U, 0x7bffU, "maximum finite"},
		{0x477fefffU, 0x7bffU, "below overflow tie"},
		{0x477ff000U, 0x7c00U, "overflow tie"},
		{0x477ff001U, 0x7c00U, "above overflow tie"},
		{0x00000000U, 0x0000U, "positive zero"},
		{0x80000000U, 0x8000U, "negative zero"},
		{0x7f800000U, 0x7c00U, "positive infinity"},
		{0xff800000U, 0xfc00U, "negative infinity"},
		{0x7f800001U, 0x7e00U, "minimum signaling NaN"},
		{0x7f812345U, 0x7e09U, "signaling NaN quieted"},
		{0xff812345U, 0xfe09U, "negative signaling NaN quieted"},
		{0x7fa00001U, 0x7f00U, "signaling NaN payload truncation"},
		{0x7fc01234U, 0x7e00U, "NaN payload truncated"},
		{0x7fffffffU, 0x7fffU, "NaN payload all ones"},
		{0x7fc00000U, 0x7e00U, "quiet NaN"},
		{0xffc00000U, 0xfe00U, "negative quiet NaN"},
	};
	static const struct {
		uint64_t bits;
		uint16_t half;
		const char *what;
	} double_cases[] = {
		{0x3ff0020000000000ULL, 0x3c00U, "double tie to even down"},
		{0x3ff0020000000001ULL, 0x3c01U, "double above tie down"},
		{0x3ff0020000001234ULL, 0x3c01U,
		 "double significand truncation"},
		{0x3ff005ffffffffffULL, 0x3c01U, "double below tie up"},
		{0x3ff0060000000000ULL, 0x3c02U, "double tie to even up"},
		{0x3e70000000000000ULL, 0x0001U, "double minimum subnormal"},
		{0x3e60000000000001ULL, 0x0001U,
		 "double above half minimum subnormal tie"},
		{0x3e60000000000000ULL, 0x0000U,
		 "double half minimum subnormal tie"},
		{0x3f0ff80000000000ULL, 0x03ffU, "double maximum subnormal"},
		{0x3f0ffc0000000000ULL, 0x0400U,
		 "double subnormal to normal tie"},
		{0x40effc0000000000ULL, 0x7bffU, "double maximum finite"},
		{0x40effdffffffffffULL, 0x7bffU, "double below overflow"},
		{0x40effe0000000000ULL, 0x7c00U, "double overflow tie"},
		{0x40abea000b742f50ULL, 0x6afbU, "double direct conversion"},
		{0x0000000000000000ULL, 0x0000U, "double positive zero"},
		{0x8000000000000000ULL, 0x8000U, "double negative zero"},
		{0x7ff0000000000000ULL, 0x7c00U, "double positive infinity"},
		{0xfff0000000000000ULL, 0xfc00U, "double negative infinity"},
		{0x7ff0000000000001ULL, 0x7e00U, "double minimum signaling NaN"},
		{0x7ff0123456789abcULL, 0x7e04U,
		 "double signaling NaN quieted"},
		{0xfff0123456789abcULL, 0xfe04U,
		 "double negative signaling NaN quieted"},
		{0x7ff8123456789abcULL, 0x7e04U, "double NaN payload truncated"},
		{0xfff8123456789abcULL, 0xfe04U,
		 "double negative NaN payload truncated"},
		{0x7fffffffffffffffULL, 0x7fffU, "double NaN payload all ones"},
		{0x7ff8000000000000ULL, 0x7e00U, "double quiet NaN"},
		{0xfff8000000000000ULL, 0xfe00U, "double negative quiet NaN"},
	};
	static const struct {
		uint16_t half;
		uint32_t bits;
		const char *what;
	} extend_cases[] = {
		{0x0000U, 0x00000000U, "positive zero"},
		{0x8000U, 0x80000000U, "negative zero"},
		{0x0001U, 0x33800000U, "minimum subnormal"},
		{0x03ffU, 0x387fc000U, "maximum subnormal"},
		{0x0400U, 0x38800000U, "minimum normal"},
		{0x3c00U, 0x3f800000U, "one"},
		{0x7bffU, 0x477fe000U, "maximum finite"},
		{0x7c00U, 0x7f800000U, "positive infinity"},
		{0xfc00U, 0xff800000U, "negative infinity"},
		{0x7c01U, 0x7fc02000U, "minimum signaling NaN quieted"},
		{0xfc01U, 0xffc02000U, "negative signaling NaN quieted"},
		{0x7e00U, 0x7fc00000U, "quiet NaN"},
		{0xfe00U, 0xffc00000U, "negative quiet NaN"},
		{0x7fffU, 0x7fffe000U, "NaN payload all ones"},
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(float_cases); i++)
		check_float_encode(float_cases[i].what, float_cases[i].bits,
				   float_cases[i].half);
	for (unsigned int i = 0; i < ARRAY_SIZE(double_cases); i++)
		check_double_encode(double_cases[i].what, double_cases[i].bits,
				    double_cases[i].half);
	for (unsigned int i = 0; i < ARRAY_SIZE(extend_cases); i++)
		check_extend(extend_cases[i].what, extend_cases[i].half,
			     extend_cases[i].bits);
	check_double_rounding_case();
	check_oracle_and_midpoints();
	if (failures) {
		log_error("%u half-float checks failed", failures);
		return EINVAL;
	}
	log_info("%u oracle, %u midpoint, %u raw-bit and %u ABI cases passed",
		 oracle_cases, midpoint_cases, raw_cases, abi_cases);
	return 0;
}

REGISTER_DRIVER_SELFTEST(half_float, "half-float",
	"IEEE binary16 compiler conversion helpers",
	float16_selftest, SELFTEST_DEFAULT);
