// SPDX-License-Identifier: BSD-3-Clause
/* rsa.c
**
** Copyright 2012, The Android Open Source Project
**
** Redistribution and use in source and binary forms, with or without
** modification, are permitted provided that the following conditions are met:
**     * Redistributions of source code must retain the above copyright
**       notice, this list of conditions and the following disclaimer.
**     * Redistributions in binary form must reproduce the above copyright
**       notice, this list of conditions and the following disclaimer in the
**       documentation and/or other materials provided with the distribution.
**     * Neither the name of Google Inc. nor the names of its contributors may
**       be used to endorse or promote products derived from this software
**       without specific prior written permission.
**
** THIS SOFTWARE IS PROVIDED BY Google Inc. ``AS IS'' AND ANY EXPRESS OR
** IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
** MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO
** EVENT SHALL Google Inc. BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
** SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
** PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
** OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
** WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
** OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
** ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include <string.h>
#include "adb.h"

struct adb_rsa_key {
	unsigned int len;
	uint32_t n0inv;
	uint32_t n[64];
	uint32_t rr[64];
	uint32_t exponent;
};

// a[] -= mod
static void subM(const struct adb_rsa_key *key, uint32_t *a)
{
	int64_t A = 0;
	int i;
	for (i = 0; i < key->len; ++i) {
		A += (uint64_t)a[i] - key->n[i];
		a[i] = (uint32_t)A;
		A >>= 32;
	}
}

// return a[] >= mod
static int geM(const struct adb_rsa_key *key, const uint32_t *a)
{
	int i;
	for (i = key->len; i;) {
		--i;
		if (a[i] < key->n[i])
			return 0;
		if (a[i] > key->n[i])
			return 1;
	}
	return 1; // equal
}

// montgomery c[] += a * b[] / R % mod
static void montMulAdd(const struct adb_rsa_key *key, uint32_t *c,
		       const uint32_t a, const uint32_t *b)
{
	uint64_t A = (uint64_t)a * b[0] + c[0];
	uint32_t d0 = (uint32_t)A * key->n0inv;
	uint64_t B = (uint64_t)d0 * key->n[0] + (uint32_t)A;
	int i;

	for (i = 1; i < key->len; ++i) {
		A = (A >> 32) + (uint64_t)a * b[i] + c[i];
		B = (B >> 32) + (uint64_t)d0 * key->n[i] + (uint32_t)A;
		c[i - 1] = (uint32_t)B;
	}

	A = (A >> 32) + (B >> 32);

	c[i - 1] = (uint32_t)A;

	if (A >> 32) {
		subM(key, c);
	}
}

// montgomery c[] = a[] * b[] / R % mod
static void montMul(const struct adb_rsa_key *key, uint32_t *c,
		    const uint32_t *a, const uint32_t *b)
{
	int i;
	for (i = 0; i < key->len; ++i) {
		c[i] = 0;
	}
	for (i = 0; i < key->len; ++i) {
		montMulAdd(key, c, a[i], b);
	}
}

// In-place public exponentiation.
// Input and output big-endian byte array in inout.
static void modpow(const struct adb_rsa_key *key, uint8_t *inout)
{
	uint32_t a[64];
	uint32_t aR[64];
	uint32_t aaR[64];
	uint32_t *aaa = 0;
	int i;

	// Convert from big endian byte array to little endian word array.
	for (i = 0; i < key->len; ++i) {
		uint32_t tmp =
			((uint32_t)inout[((key->len - 1 - i) * 4) + 0] << 24) |
			((uint32_t)inout[((key->len - 1 - i) * 4) + 1] << 16) |
			((uint32_t)inout[((key->len - 1 - i) * 4) + 2] << 8) |
			((uint32_t)inout[((key->len - 1 - i) * 4) + 3] << 0);
		a[i] = tmp;
	}

	if (key->exponent == 65537) {
		aaa = aaR; // Re-use location.
		montMul(key, aR, a, key->rr); // aR = a * RR / R mod M
		for (i = 0; i < 16; i += 2) {
			montMul(key, aaR, aR, aR); // aaR = aR * aR / R mod M
			montMul(key, aR, aaR, aaR); // aR = aaR * aaR / R mod M
		}
		montMul(key, aaa, aR, a); // aaa = aR * a / R mod M
	} else if (key->exponent == 3) {
		aaa = aR; // Re-use location.
		montMul(key, aR, a, key->rr); /* aR = a * RR / R mod M   */
		montMul(key, aaR, aR, aR); /* aaR = aR * aR / R mod M */
		montMul(key, aaa, aaR, a); /* aaa = aaR * a / R mod M */
	}

	// Make sure aaa < mod; aaa is at most 1x mod too large.
	if (geM(key, aaa)) {
		subM(key, aaa);
	}

	// Convert to bigendian byte array
	for (i = key->len - 1; i >= 0; --i) {
		uint32_t tmp = aaa[i];
		*inout++ = tmp >> 24;
		*inout++ = tmp >> 16;
		*inout++ = tmp >> 8;
		*inout++ = tmp >> 0;
	}
}

bool adb_rsa_verify(const uint8_t *encoded, const uint8_t *signature,
		    const uint8_t *token)
{
	static const uint8_t digest_info[] = {
		0x00, 0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b,
		0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14,
	};
	struct adb_rsa_key key;
	uint8_t recovered[256], expected[256];
	uint32_t words[64];

	if (usb_get_le32(encoded) != 64)
		return false;
	key.len = 64;
	key.n0inv = usb_get_le32(encoded + 4);
	key.exponent = usb_get_le32(encoded + 520);
	if (key.exponent != 65537 && key.exponent != 3)
		return false;
	for (unsigned int i = 0; i < 64; i++) {
		key.n[i] = usb_get_le32(encoded + 8 + 4 * i);
		key.rr[i] = usb_get_le32(encoded + 264 + 4 * i);
		words[i] = (uint32_t)signature[255 - i * 4] |
			   (uint32_t)signature[254 - i * 4] << 8 |
			   (uint32_t)signature[253 - i * 4] << 16 |
			   (uint32_t)signature[252 - i * 4] << 24;
	}
	if (!(key.n[0] & 1) || !(key.n[63] & 0x80000000U) ||
	    key.n[0] * key.n0inv != UINT32_MAX || geM(&key, words))
		return false;
	memcpy(recovered, signature, sizeof(recovered));
	modpow(&key, recovered);
	memset(expected, 0xff, sizeof(expected));
	expected[0] = 0;
	expected[1] = 1;
	memcpy(expected + 220, digest_info, sizeof(digest_info));
	memcpy(expected + 236, token, ADB_AUTH_TOKEN_SIZE);
	return !memcmp(recovered, expected, sizeof(expected));
}
