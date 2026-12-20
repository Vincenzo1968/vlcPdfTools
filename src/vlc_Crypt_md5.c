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

#include "vlc_Crypt_md5.h"
#include <string.h>

#define ROTL32(x, n) (((x) << (n)) | ((x) >> (32U - (n))))

static const uint32_t md5_k[64] = {
	0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
	0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
	0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
	0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
	0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
	0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
	0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
	0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
	0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
	0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
	0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
	0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
	0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
	0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
	0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
	0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U};

static const uint8_t md5_s[64] = {
	7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
	5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
	4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
	6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

static uint32_t load_le32(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
		   ((uint32_t)p[1] << 8) |
		   ((uint32_t)p[2] << 16) |
		   ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffU);
	p[1] = (uint8_t)((v >> 8) & 0xffU);
	p[2] = (uint8_t)((v >> 16) & 0xffU);
	p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void md5_transform(uint32_t state[4], const uint8_t block[64])
{
	uint32_t m[16];
	for (size_t i = 0; i < 16U; ++i)
	{
		m[i] = load_le32(block + i * 4U);
	}

	uint32_t a = state[0];
	uint32_t b = state[1];
	uint32_t c = state[2];
	uint32_t d = state[3];

	for (uint32_t i = 0; i < 64U; ++i)
	{
		uint32_t f = 0;
		uint32_t g = 0;
		if (i < 16U)
		{
			f = (b & c) | ((~b) & d);
			g = i;
		}
		else if (i < 32U)
		{
			f = (d & b) | ((~d) & c);
			g = (5U * i + 1U) % 16U;
		}
		else if (i < 48U)
		{
			f = b ^ c ^ d;
			g = (3U * i + 5U) % 16U;
		}
		else
		{
			f = c ^ (b | (~d));
			g = (7U * i) % 16U;
		}

		uint32_t temp = d;
		d = c;
		c = b;
		b = b + ROTL32(a + f + md5_k[i] + m[g], md5_s[i]);
		a = temp;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;

	volatile uint32_t *vp = m;
	for (size_t i = 0; i < 16U; ++i)
	{
		vp[i] = 0;
	}
}

void my_md5_reset(my_md5_ctx_t *ctx)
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

int my_md5_init(my_md5_ctx_t *ctx)
{
	if (ctx == NULL)
	{
		return 0;
	}

	my_md5_reset(ctx);
	ctx->state[0] = 0x67452301U;
	ctx->state[1] = 0xefcdab89U;
	ctx->state[2] = 0x98badcfeU;
	ctx->state[3] = 0x10325476U;
	return 1;
}

int my_md5_update(my_md5_ctx_t *ctx, const uint8_t *data, size_t len)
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
		md5_transform(ctx->state, ctx->buffer);

		for (i = part_len; i + 63U < len; i += 64U)
		{
			md5_transform(ctx->state, data + i);
		}

		idx = 0;
	}

	if (i < len)
	{
		memcpy(ctx->buffer + idx, data + i, len - i);
	}

	return 1;
}

int my_md5_final(my_md5_ctx_t *ctx, uint8_t digest[MY_MD5_DIGEST_SIZE])
{
	if (ctx == NULL || digest == NULL)
	{
		return 0;
	}

	uint8_t bits[8];
	uint64_t total_bits = ctx->count * 8ULL;
	store_le32(bits, (uint32_t)(total_bits & 0xffffffffULL));
	store_le32(bits + 4, (uint32_t)(total_bits >> 32));

	size_t idx = (size_t)(ctx->count & 63ULL);
	size_t pad_len = (idx < 56U) ? (56U - idx) : (120U - idx);

	uint8_t pad[64];
	memset(pad, 0, sizeof(pad));
	pad[0] = 0x80U;

	if (!my_md5_update(ctx, pad, pad_len))
	{
		return 0;
	}
	if (!my_md5_update(ctx, bits, 8U))
	{
		return 0;
	}

	for (size_t i = 0; i < 4U; ++i)
	{
		store_le32(digest + i * 4U, ctx->state[i]);
	}

	my_md5_reset(ctx);
	return 1;
}

int my_md5_process(const uint8_t *data, size_t len, uint8_t digest[MY_MD5_DIGEST_SIZE])
{
	my_md5_ctx_t ctx;
	if (!my_md5_init(&ctx))
	{
		return 0;
	}
	if (!my_md5_update(&ctx, data, len))
	{
		my_md5_reset(&ctx);
		return 0;
	}
	return my_md5_final(&ctx, digest);
}
