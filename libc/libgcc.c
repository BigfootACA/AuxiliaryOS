// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <stdint.h>
#include "float16-internal.h"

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

static float half_float_from_bits(uint32_t bits)
{
	float value;

	__builtin_memcpy(&value, &bits, sizeof(value));
	return value;
}

static uint32_t half_float_to_bits(float value)
{
	uint32_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static uint64_t half_double_to_bits(double value)
{
	uint64_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits;
}

float __extendhfsf2_u16(uint16_t half)
{
	uint32_t bits, exponent, fraction, sign;
	int unbiased;

	sign = (uint32_t)(half & 0x8000U) << 16;
	exponent = (half >> 10) & 0x1fU;
	fraction = half & 0x3ffU;
	if (exponent == 0) {
		if (fraction == 0)
			return half_float_from_bits(sign);
		unbiased = -14;
		do {
			fraction <<= 1;
			unbiased--;
		} while ((fraction & 0x400U) == 0);
		fraction &= 0x3ffU;
		bits = sign | ((uint32_t)(unbiased + 127) << 23) |
		       (fraction << 13);
	} else if (exponent == 0x1fU) {
		bits = sign | 0x7f800000U | (fraction << 13);
		if (fraction)
			bits |= 0x00400000U;
	} else {
		bits = sign | ((exponent + 127U - 15U) << 23) |
		       (fraction << 13);
	}
	return half_float_from_bits(bits);
}

uint16_t __truncsfhf2_u16(float value)
{
	uint32_t bits, exponent, fraction, half_bits, half_exponent;
	uint32_t half_mantissa, mantissa, remainder, sign;
	int unbiased;
	unsigned int shift;

	bits = half_float_to_bits(value);
	sign = (bits >> 16) & 0x8000U;
	exponent = (bits >> 23) & 0xffU;
	fraction = bits & 0x7fffffU;
	if (exponent == 0xffU) {
		if (fraction == 0)
			return (uint16_t)(sign | 0x7c00U);
		half_bits = (fraction >> 13) | 0x200U;
		return (uint16_t)(sign | 0x7c00U | half_bits);
	}
	if (exponent == 0)
		return (uint16_t)sign;
	unbiased = (int)exponent - 127;
	if (unbiased > 15)
		return (uint16_t)(sign | 0x7c00U);
	mantissa = 0x800000U | fraction;
	if (unbiased >= -14) {
		half_exponent = (uint32_t)(unbiased + 15);
		half_mantissa = mantissa >> 13;
		remainder = mantissa & 0x1fffU;
		if (remainder > 0x1000U ||
		    (remainder == 0x1000U && (half_mantissa & 1U)))
			half_mantissa++;
		if (half_mantissa == 0x800U) {
			half_mantissa = 0x400U;
			half_exponent++;
		}
		if (half_exponent >= 31U)
			return (uint16_t)(sign | 0x7c00U);
		return (uint16_t)(sign | (half_exponent << 10) |
				  (half_mantissa & 0x3ffU));
	}
	shift = (unsigned int)(-unbiased - 1);
	if (shift > 24U)
		return (uint16_t)sign;
	half_mantissa = mantissa >> shift;
	remainder = mantissa & ((1U << shift) - 1U);
	if (remainder > (1U << (shift - 1U)) ||
	    (remainder == (1U << (shift - 1U)) && (half_mantissa & 1U)))
		half_mantissa++;
	if (half_mantissa >= 0x400U)
		return (uint16_t)(sign | 0x0400U);
	return (uint16_t)(sign | half_mantissa);
}

uint16_t __truncdfhf2_u16(double value)
{
	uint64_t bits, fraction, halfway, mantissa, remainder;
	uint32_t exponent, half_exponent, half_mantissa, sign;
	int unbiased;
	unsigned int shift;

	bits = half_double_to_bits(value);
	sign = (uint32_t)((bits >> 48) & 0x8000U);
	fraction = bits & ((1ULL << 52) - 1U);
	exponent = (uint32_t)((bits >> 52) & 0x7ffU);
	if (exponent == 0x7ffU) {
		if (fraction == 0)
			return (uint16_t)(sign | 0x7c00U);
		half_mantissa = (uint32_t)(fraction >> 42) | 0x200U;
		return (uint16_t)(sign | 0x7c00U | half_mantissa);
	}
	if (exponent == 0)
		return (uint16_t)sign;
	unbiased = (int)exponent - 1023;
	if (unbiased > 15)
		return (uint16_t)(sign | 0x7c00U);
	mantissa = (1ULL << 52) | fraction;
	if (unbiased >= -14) {
		half_exponent = (uint32_t)(unbiased + 15);
		half_mantissa = (uint32_t)(mantissa >> 42);
		remainder = mantissa & ((1ULL << 42) - 1U);
		if (remainder > (1ULL << 41) ||
		    (remainder == (1ULL << 41) && (half_mantissa & 1U)))
			half_mantissa++;
		if (half_mantissa == 0x800U) {
			half_mantissa = 0x400U;
			half_exponent++;
		}
		if (half_exponent >= 31U)
			return (uint16_t)(sign | 0x7c00U);
		return (uint16_t)(sign | (half_exponent << 10) |
				  (half_mantissa & 0x3ffU));
	}
	shift = (unsigned int)(28 - unbiased);
	if (shift > 53U)
		return (uint16_t)sign;
	half_mantissa = (uint32_t)(mantissa >> shift);
	remainder = mantissa & ((1ULL << shift) - 1U);
	halfway = 1ULL << (shift - 1U);
	if (remainder > halfway ||
	    (remainder == halfway && (half_mantissa & 1U)))
		half_mantissa++;
	if (half_mantissa >= 0x400U)
		return (uint16_t)(sign | 0x0400U);
	return (uint16_t)(sign | half_mantissa);
}

#if defined(TOOLCHAIN_HALF_FLOAT_STUBS)
#if defined(__FLT16_MAX__)
typedef _Float16 half_float_abi;
#else
typedef uint16_t half_float_abi;
#endif

_Static_assert(sizeof(half_float_abi) == sizeof(uint16_t),
	       "binary16 ABI width");

static uint16_t half_float_abi_to_bits(half_float_abi value)
{
	uint16_t bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static half_float_abi half_float_bits_to_abi(uint16_t bits)
{
	half_float_abi value;

	__builtin_memcpy(&value, &bits, sizeof(bits));
	return value;
}

/* Compiler runtimes may provide strong versions of these fallbacks. */
weak_func float __extendhfsf2(half_float_abi half)
{
	return __extendhfsf2_u16(half_float_abi_to_bits(half));
}

weak_func half_float_abi __truncsfhf2(float value)
{
	return half_float_bits_to_abi(__truncsfhf2_u16(value));
}

weak_func half_float_abi __truncdfhf2(double value)
{
	return half_float_bits_to_abi(__truncdfhf2_u16(value));
}
#endif
