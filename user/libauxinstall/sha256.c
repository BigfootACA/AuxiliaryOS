// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/crypto-params.h>
#include <string.h>

/* FIPS 180-4 round constants. */
static const uint32_t rounds[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotr(uint32_t value, unsigned shift)
{
	return (value >> shift) | (value << (32 - shift));
}

static void compress(struct aux_install_sha256 *ctx, const uint8_t *block)
{
	uint32_t w[64];
	uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
	uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];

	for (unsigned i = 0; i < 16; i++)
		w[i] = (uint32_t)aux_load_be(block + 4 * i, 4);
	for (unsigned i = 16; i < 64; i++) {
		uint32_t x = w[i - 15], y = w[i - 2];
		uint32_t s0 = rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3);
		uint32_t s1 = rotr(y, 17) ^ rotr(y, 19) ^ (y >> 10);

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	for (unsigned i = 0; i < 64; i++) {
		uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
		uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
		uint32_t t1 = h + s1 + ((e & f) ^ (~e & g)) + rounds[i] + w[i];
		uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));

		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

void aux_install_sha256_init(struct aux_install_sha256 *ctx)
{
	*ctx = (struct aux_install_sha256){
		.state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
			  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19},
	};
}

int aux_install_sha256_update(struct aux_install_sha256 *ctx, const void *data, size_t size)
{
	const uint8_t *bytes = data;
	size_t used;

	if (!ctx || (!data && size))
		return AUX_INSTALL_E_ARGUMENT;
	if (size > UINT64_MAX / 8 - ctx->size)
		return AUX_INSTALL_E_LIMIT;
	used = ctx->size % sizeof(ctx->block);
	ctx->size += size;
	while (size) {
		size_t count = sizeof(ctx->block) - used;

		if (count > size)
			count = size;
		memcpy(ctx->block + used, bytes, count);
		used += count;
		bytes += count;
		size -= count;
		if (used == sizeof(ctx->block)) {
			compress(ctx, ctx->block);
			used = 0;
		}
	}
	return AUX_INSTALL_OK;
}

void aux_install_sha256_final(struct aux_install_sha256 *ctx, uint8_t hash[AUX_INSTALL_SHA256_SIZE])
{
	size_t used = ctx->size % sizeof(ctx->block);

	ctx->block[used++] = 0x80;
	if (used > 56) {
		memset(ctx->block + used, 0, sizeof(ctx->block) - used);
		compress(ctx, ctx->block);
		used = 0;
	}
	memset(ctx->block + used, 0, 56 - used);
	aux_store_be(ctx->block + 56, 8, ctx->size * 8);
	compress(ctx, ctx->block);
	for (size_t i = 0; i < 8; i++)
		aux_store_be(hash + 4 * i, 4, ctx->state[i]);
	aux_install_wipe(ctx, sizeof(*ctx));
}
