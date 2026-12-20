// Copyright (C) 2026 Vincenzo Lo Cicero
//
// Author: Vincenzo Lo Cicero.
// e-mail: vincenzolocicero68@gmail.com
//
// This file is part of vlcpdftools.
//
// vlcpdftools is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// vlcpdftools is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty
// MERCHANTABILITY or FITNESS FOR PARTICULAR PURPOSE. See the
// GNU General Public License for details.
//
// You should have received a copy of the GNU General Public License
// along with vlcpdftools. If not, see <http://gnu.org>.

#include "vlc_Crypt_sha2.h"
#include <string.h>

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32U - (n))))
#define ROTR64(x, n) (((x) >> (n)) | ((x) << (64U - (n))))

static const uint32_t sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

static uint32_t load_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) |
		   ((uint32_t)p[1] << 16) |
		   ((uint32_t)p[2] << 8) |
		   ((uint32_t)p[3]);
}

static void store_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffU);
	p[1] = (uint8_t)((v >> 16) & 0xffU);
	p[2] = (uint8_t)((v >> 8) & 0xffU);
	p[3] = (uint8_t)(v & 0xffU);
}

static void sha256_transform(uint32_t state[8], const uint8_t block[64])
{
	uint32_t w[64];
	for (size_t i = 0; i < 16U; ++i)
	{
		w[i] = load_be32(block + i * 4U);
	}

	for (size_t i = 16U; i < 64U; ++i)
	{
		uint32_t s0 = ROTR32(w[i - 15U], 7U) ^ ROTR32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
		uint32_t s1 = ROTR32(w[i - 2U], 17U) ^ ROTR32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	uint32_t a = state[0];
	uint32_t b = state[1];
	uint32_t c = state[2];
	uint32_t d = state[3];
	uint32_t e = state[4];
	uint32_t f = state[5];
	uint32_t g = state[6];
	uint32_t h = state[7];

	for (size_t i = 0; i < 64U; ++i)
	{
		uint32_t S1 = ROTR32(e, 6U) ^ ROTR32(e, 11U) ^ ROTR32(e, 25U);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t temp1 = h + S1 + ch + sha256_k[i] + w[i];
		uint32_t S0 = ROTR32(a, 2U) ^ ROTR32(a, 13U) ^ ROTR32(a, 22U);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t temp2 = S0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;

	volatile uint32_t *vw = w;
	for (size_t i = 0; i < 64U; ++i)
	{
		vw[i] = 0;
	}
}

void my_sha256_reset(my_sha256_ctx_t *ctx)
{
	if (ctx == NULL)
	{
		return;
	}

	volatile uint8_t *p = (volatile uint8_t *)ctx;
	size_t sz = sizeof(*ctx);
	while (sz--)
	{
		*p++ = 0;
	}
}

int my_sha256_init(my_sha256_ctx_t *ctx)
{
	if (ctx == NULL)
	{
		return 0;
	}

	my_sha256_reset(ctx);
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	return 1;
}

int my_sha256_update(my_sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
	if (ctx == NULL)
	{
		return 0;
	}
	if (len == 0)
	{
		return 1;
	}
	if (data == NULL)
	{
		return 0;
	}

	size_t idx = (size_t)(ctx->count & 63ULL);
	ctx->count += (uint64_t)len;

	size_t part_len = 64U - idx;
	size_t i = 0;

	if (len >= part_len)
	{
		memcpy(ctx->buffer + idx, data, part_len);
		sha256_transform(ctx->state, ctx->buffer);

		for (i = part_len; i + 63U < len; i += 64U)
		{
			sha256_transform(ctx->state, data + i);
		}

		idx = 0;
	}

	if (i < len)
	{
		memcpy(ctx->buffer + idx, data + i, len - i);
	}

	return 1;
}

int my_sha256_final(my_sha256_ctx_t *ctx, uint8_t digest[MY_SHA256_DIGEST_SIZE])
{
	if (ctx == NULL || digest == NULL)
	{
		return 0;
	}

	uint8_t bits[8];
	uint64_t total_bits = ctx->count * 8ULL;
	store_be32(bits, (uint32_t)(total_bits >> 32));
	store_be32(bits + 4, (uint32_t)(total_bits & 0xffffffffULL));

	size_t idx = (size_t)(ctx->count & 63ULL);
	size_t pad_len = (idx < 56U) ? (56U - idx) : (120U - idx);

	uint8_t pad[64];
	memset(pad, 0, sizeof(pad));
	pad[0] = 0x80U;

	if (!my_sha256_update(ctx, pad, pad_len))
	{
		return 0;
	}
	if (!my_sha256_update(ctx, bits, 8U))
	{
		return 0;
	}

	for (size_t i = 0; i < 8U; ++i)
	{
		store_be32(digest + i * 4U, ctx->state[i]);
	}

	my_sha256_reset(ctx);
	return 1;
}

int my_sha256_process(const uint8_t *data, size_t len, uint8_t digest[MY_SHA256_DIGEST_SIZE])
{
	my_sha256_ctx_t ctx;
	if (!my_sha256_init(&ctx))
	{
		return 0;
	}
	if (!my_sha256_update(&ctx, data, len))
	{
		my_sha256_reset(&ctx);
		return 0;
	}
	return my_sha256_final(&ctx, digest);
}

static const uint64_t sha512_k[80] = {
	0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
	0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
	0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
	0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
	0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
	0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
	0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
	0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
	0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
	0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
	0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
	0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
	0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
	0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
	0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
	0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
	0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
	0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
	0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
	0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};

static uint64_t load_be64(const uint8_t *p)
{
	return ((uint64_t)p[0] << 56) |
		   ((uint64_t)p[1] << 48) |
		   ((uint64_t)p[2] << 40) |
		   ((uint64_t)p[3] << 32) |
		   ((uint64_t)p[4] << 24) |
		   ((uint64_t)p[5] << 16) |
		   ((uint64_t)p[6] << 8) |
		   ((uint64_t)p[7]);
}

static void store_be64(uint8_t *p, uint64_t v)
{
	p[0] = (uint8_t)((v >> 56) & 0xffU);
	p[1] = (uint8_t)((v >> 48) & 0xffU);
	p[2] = (uint8_t)((v >> 40) & 0xffU);
	p[3] = (uint8_t)((v >> 32) & 0xffU);
	p[4] = (uint8_t)((v >> 24) & 0xffU);
	p[5] = (uint8_t)((v >> 16) & 0xffU);
	p[6] = (uint8_t)((v >> 8) & 0xffU);
	p[7] = (uint8_t)(v & 0xffU);
}

static void sha512_transform(uint64_t state[8], const uint8_t block[128])
{
	uint64_t w[80];
	for (size_t i = 0; i < 16U; ++i)
	{
		w[i] = load_be64(block + i * 8U);
	}

	for (size_t i = 16U; i < 80U; ++i)
	{
		uint64_t s0 = ROTR64(w[i - 15U], 1U) ^ ROTR64(w[i - 15U], 8U) ^ (w[i - 15U] >> 7U);
		uint64_t s1 = ROTR64(w[i - 2U], 19U) ^ ROTR64(w[i - 2U], 61U) ^ (w[i - 2U] >> 6U);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	uint64_t a = state[0];
	uint64_t b = state[1];
	uint64_t c = state[2];
	uint64_t d = state[3];
	uint64_t e = state[4];
	uint64_t f = state[5];
	uint64_t g = state[6];
	uint64_t h = state[7];

	for (size_t i = 0; i < 80U; ++i)
	{
		uint64_t S1 = ROTR64(e, 14U) ^ ROTR64(e, 18U) ^ ROTR64(e, 41U);
		uint64_t ch = (e & f) ^ ((~e) & g);
		uint64_t temp1 = h + S1 + ch + sha512_k[i] + w[i];
		uint64_t S0 = ROTR64(a, 28U) ^ ROTR64(a, 34U) ^ ROTR64(a, 39U);
		uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint64_t temp2 = S0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;

	volatile uint64_t *vw = w;
	for (size_t i = 0; i < 80U; ++i)
	{
		vw[i] = 0;
	}
}

void my_sha512_reset(my_sha512_ctx_t *ctx)
{
	if (ctx == NULL)
	{
		return;
	}

	volatile uint8_t *p = (volatile uint8_t *)ctx;
	size_t sz = sizeof(*ctx);
	while (sz--)
	{
		*p++ = 0;
	}
}

int my_sha512_init(my_sha512_ctx_t *ctx)
{
	if (ctx == NULL)
	{
		return 0;
	}

	my_sha512_reset(ctx);
	ctx->state[0] = 0x6a09e667f3bcc908ULL;
	ctx->state[1] = 0xbb67ae8584caa73bULL;
	ctx->state[2] = 0x3c6ef372fe94f82bULL;
	ctx->state[3] = 0xa54ff53a5f1d36f1ULL;
	ctx->state[4] = 0x510e527fade682d1ULL;
	ctx->state[5] = 0x9b05688c2b3e6c1fULL;
	ctx->state[6] = 0x1f83d9abfb41bd6bULL;
	ctx->state[7] = 0x5be0cd19137e2179ULL;
	ctx->digest_len = MY_SHA512_DIGEST_SIZE;
	return 1;
}

int my_sha384_init(my_sha512_ctx_t *ctx)
{
	if (ctx == NULL)
	{
		return 0;
	}

	my_sha512_reset(ctx);
	ctx->state[0] = 0xcbbb9d5dc1059ed8ULL;
	ctx->state[1] = 0x629a292a367cd507ULL;
	ctx->state[2] = 0x9159015a3070dd17ULL;
	ctx->state[3] = 0x152fecd8f70e5939ULL;
	ctx->state[4] = 0x67332667ffc00b31ULL;
	ctx->state[5] = 0x8eb44a8768581511ULL;
	ctx->state[6] = 0xdb0c2e0d64f98fa7ULL;
	ctx->state[7] = 0x47b5481dbefa4fa4ULL;
	ctx->digest_len = MY_SHA384_DIGEST_SIZE;
	return 1;
}

int my_sha512_update(my_sha512_ctx_t *ctx, const uint8_t *data, size_t len)
{
	if (ctx == NULL)
	{
		return 0;
	}
	if (len == 0)
	{
		return 1;
	}
	if (data == NULL)
	{
		return 0;
	}

	size_t idx = (size_t)(ctx->count_low & 127ULL);
	uint64_t prev_low = ctx->count_low;
	ctx->count_low += (uint64_t)len;
	if (ctx->count_low < prev_low)
	{
		ctx->count_high += 1ULL;
	}

	size_t part_len = 128U - idx;
	size_t i = 0;

	if (len >= part_len)
	{
		memcpy(ctx->buffer + idx, data, part_len);
		sha512_transform(ctx->state, ctx->buffer);

		for (i = part_len; i + 127U < len; i += 128U)
		{
			sha512_transform(ctx->state, data + i);
		}

		idx = 0;
	}

	if (i < len)
	{
		memcpy(ctx->buffer + idx, data + i, len - i);
	}

	return 1;
}

static int sha512_final_internal(my_sha512_ctx_t *ctx, uint8_t *digest, size_t expected_len)
{
	if (ctx == NULL || digest == NULL || ctx->digest_len != expected_len)
	{
		return 0;
	}

	uint8_t bits[16];
	uint64_t bits_high = (ctx->count_high << 3) | (ctx->count_low >> 61);
	uint64_t bits_low = ctx->count_low << 3;
	store_be64(bits, bits_high);
	store_be64(bits + 8, bits_low);

	size_t idx = (size_t)(ctx->count_low & 127ULL);
	size_t pad_len = (idx < 112U) ? (112U - idx) : (240U - idx);

	uint8_t pad[128];
	memset(pad, 0, sizeof(pad));
	pad[0] = 0x80U;

	if (!my_sha512_update(ctx, pad, pad_len))
	{
		return 0;
	}
	if (!my_sha512_update(ctx, bits, 16U))
	{
		return 0;
	}

	size_t words = expected_len / 8U;
	for (size_t i = 0; i < words; ++i)
	{
		store_be64(digest + i * 8U, ctx->state[i]);
	}

	my_sha512_reset(ctx);
	return 1;
}

int my_sha512_final(my_sha512_ctx_t *ctx, uint8_t digest[MY_SHA512_DIGEST_SIZE])
{
	return sha512_final_internal(ctx, digest, MY_SHA512_DIGEST_SIZE);
}

int my_sha384_final(my_sha512_ctx_t *ctx, uint8_t digest[MY_SHA384_DIGEST_SIZE])
{
	return sha512_final_internal(ctx, digest, MY_SHA384_DIGEST_SIZE);
}

int my_sha512_process(const uint8_t *data, size_t len, uint8_t digest[MY_SHA512_DIGEST_SIZE])
{
	my_sha512_ctx_t ctx;
	if (!my_sha512_init(&ctx))
	{
		return 0;
	}
	if (!my_sha512_update(&ctx, data, len))
	{
		my_sha512_reset(&ctx);
		return 0;
	}
	return my_sha512_final(&ctx, digest);
}

int my_sha384_process(const uint8_t *data, size_t len, uint8_t digest[MY_SHA384_DIGEST_SIZE])
{
	my_sha512_ctx_t ctx;
	if (!my_sha384_init(&ctx))
	{
		return 0;
	}
	if (!my_sha512_update(&ctx, data, len))
	{
		my_sha512_reset(&ctx);
		return 0;
	}
	return my_sha384_final(&ctx, digest);
}
