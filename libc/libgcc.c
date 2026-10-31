// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdint.h>

#if defined(__riscv) && __riscv_xlen == 32
/*
 * RISCV32 has no compiler-rt builtins here. These conversions work on the
 * IEEE-754 bit patterns so they never call the functions they implement.
 */

static double double_from_bits(uint64_t bits)
{
	double value;

	__builtin_memcpy(&value, &bits, sizeof(value));
	return value;
}

static float float_from_bits(uint32_t bits)
{
	float value;

	__builtin_memcpy(&value, &bits, sizeof(value));
	return value;
}

static double uint64_to_double(uint64_t value, int negative)
{
	uint64_t bits, mantissa, remainder;
	unsigned int exponent, shift;

	if (!value)
		return double_from_bits(negative ? 1ULL << 63 : 0);
	exponent = 63U - (unsigned int)__builtin_clzll(value);
	if (exponent <= 52U) {
		mantissa = value << (52U - exponent);
	} else {
		shift = exponent - 52U;
		mantissa = value >> shift;
		remainder = value & ((1ULL << shift) - 1U);
		if (remainder > (1ULL << (shift - 1U)) ||
		    (remainder == 1ULL << (shift - 1U) && (mantissa & 1U))) {
			if (++mantissa == 1ULL << 53U) {
				mantissa >>= 1U;
				exponent++;
			}
		}
	}
	bits = ((uint64_t)(exponent + 1023U) << 52) |
		(mantissa & ((1ULL << 52) - 1U));
	return double_from_bits(bits | (negative ? 1ULL << 63 : 0));
}

static float uint64_to_float(uint64_t value, int negative)
{
	uint64_t mantissa, remainder;
	unsigned int exponent, shift;
	uint32_t bits;

	if (!value)
		return float_from_bits(negative ? 0x80000000U : 0);
	exponent = 63U - (unsigned int)__builtin_clzll(value);
	if (exponent <= 23U) {
		mantissa = value << (23U - exponent);
	} else {
		shift = exponent - 23U;
		mantissa = value >> shift;
		remainder = value & ((1ULL << shift) - 1U);
		if (remainder > (1ULL << (shift - 1U)) ||
		    (remainder == 1ULL << (shift - 1U) && (mantissa & 1U))) {
			if (++mantissa == 1ULL << 24U) {
				mantissa >>= 1U;
				exponent++;
			}
		}
	}
	bits = (uint32_t)(exponent + 127U) << 23;
	bits |= mantissa & 0x7fffffU;
	return float_from_bits(bits | (negative ? 0x80000000U : 0));
}

static uint64_t double_to_uint64(double value)
{
	uint64_t bits, significand;
	unsigned int exponent;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	if ((bits & 0x7ff0000000000000ULL) == 0x7ff0000000000000ULL)
		return 0;
	exponent = (unsigned int)(bits >> 52 & 0x7ffU);
	if (exponent < 1023U)
		return 0;
	exponent -= 1023U;
	if (exponent > 63U)
		return UINT64_MAX;
	significand = (bits & ((1ULL << 52) - 1U)) | (1ULL << 52);
	if (exponent <= 52U)
		return significand >> (52U - exponent);
	return significand << (exponent - 52U);
}

static uint64_t float_to_uint64(float value)
{
	uint32_t bits, significand;
	unsigned int exponent;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	if ((bits & 0x7f800000U) == 0x7f800000U)
		return 0;
	exponent = bits >> 23 & 0xffU;
	if (exponent < 127U)
		return 0;
	exponent -= 127U;
	if (exponent > 63U)
		return UINT64_MAX;
	significand = (bits & 0x7fffffU) | 0x800000U;
	if (exponent <= 23U)
		return significand >> (23U - exponent);
	return (uint64_t)significand << (exponent - 23U);
}

double __floatdidf(int64_t value)
{
	return uint64_to_double(value < 0 ? (uint64_t)-value : (uint64_t)value,
			       value < 0);
}

double __floatundidf(uint64_t value)
{
	return uint64_to_double(value, 0);
}

float __floatdisf(int64_t value)
{
	return uint64_to_float(value < 0 ? (uint64_t)-value : (uint64_t)value,
			      value < 0);
}

float __floatundisf(uint64_t value)
{
	return uint64_to_float(value, 0);
}

uint64_t __fixunsdfdi(double value)
{
	uint64_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits >> 63 ? 0 : double_to_uint64(value);
}

int64_t __fixdfdi(double value)
{
	uint64_t bits, magnitude;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	magnitude = double_to_uint64(value);
	if (bits >> 63) {
		if (magnitude >= 1ULL << 63U)
			return INT64_MIN;
		return -(int64_t)magnitude;
	}
	if (magnitude >= 1ULL << 63U)
		return INT64_MAX;
	return (int64_t)magnitude;
}

uint64_t __fixunssfdi(float value)
{
	uint32_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits >> 31 ? 0 : float_to_uint64(value);
}

int64_t __fixsfdi(float value)
{
	uint32_t bits;
	uint64_t magnitude;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	magnitude = float_to_uint64(value);
	if (bits >> 31) {
		if (magnitude >= 1ULL << 63U)
			return INT64_MIN;
		return -(int64_t)magnitude;
	}
	if (magnitude >= 1ULL << 63U)
		return INT64_MAX;
	return (int64_t)magnitude;
}
#endif
