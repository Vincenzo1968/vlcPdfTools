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

#include "vlc_Flate.h"
#include <stdlib.h>
#include <string.h>

#define FLATE_MAX_BITS 15U
#define FLATE_FAST_BITS 9U
#define FLATE_FAST_SIZE (1U << FLATE_FAST_BITS)
#define FLATE_MAX_LCODES 286U
#define FLATE_MAX_SYMBOLS 288U // the fixed literal/length tree has two more codes (286 and 287)
#define FLATE_MAX_DCODES 30U
#define FLATE_MAX_CODES (FLATE_MAX_LCODES + FLATE_MAX_DCODES)

static const uint16_t flate_len_base[29] = {
	3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 13U, 15U, 17U, 19U, 23U, 27U, 31U,
	35U, 43U, 51U, 59U, 67U, 83U, 99U, 115U, 131U, 163U, 195U, 227U, 258U};

static const uint8_t flate_len_extra[29] = {
	0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U, 1U, 1U, 1U, 2U, 2U, 2U, 2U,
	3U, 3U, 3U, 3U, 4U, 4U, 4U, 4U, 5U, 5U, 5U, 5U, 0U};

static const uint16_t flate_dist_base[30] = {
	1U, 2U, 3U, 4U, 5U, 7U, 9U, 13U, 17U, 25U, 33U, 49U, 65U, 97U, 129U, 193U,
	257U, 385U, 513U, 769U, 1025U, 1537U, 2049U, 3073U, 4097U, 6145U,
	8193U, 12289U, 16385U, 24577U};

static const uint8_t flate_dist_extra[30] = {
	0U, 0U, 0U, 0U, 1U, 1U, 2U, 2U, 3U, 3U, 4U, 4U, 5U, 5U, 6U, 6U,
	7U, 7U, 8U, 8U, 9U, 9U, 10U, 10U, 11U, 11U, 12U, 12U, 13U, 13U};

static const uint8_t flate_clen_order[19] = {
	16U, 17U, 18U, 0U, 8U, 7U, 9U, 6U, 10U, 5U, 11U, 4U, 12U, 3U, 13U, 2U, 14U, 1U, 15U};

typedef struct
{
	const uint8_t *src;
	size_t src_len;
	size_t byte_pos;
	uint64_t bit_buf;
	unsigned int bit_cnt;
} flate_bitreader_t;

typedef struct
{
	uint16_t fast[FLATE_FAST_SIZE];
	uint16_t count[FLATE_MAX_BITS + 1U];
	uint16_t symbol[FLATE_MAX_SYMBOLS];
	uint16_t first_code[FLATE_MAX_BITS + 1U];
	uint16_t first_sym[FLATE_MAX_BITS + 1U];
} flate_huff_t;

static void br_init(flate_bitreader_t *br, const uint8_t *src, size_t len)
{
	br->src = src;
	br->src_len = len;
	br->byte_pos = 0U;
	br->bit_buf = 0ULL;
	br->bit_cnt = 0U;
}

static void br_fill(flate_bitreader_t *br)
{
	while (br->bit_cnt <= 56U && br->byte_pos < br->src_len)
	{
		br->bit_buf |= ((uint64_t)br->src[br->byte_pos++]) << br->bit_cnt;
		br->bit_cnt += 8U;
	}
}

static int br_read_bits(flate_bitreader_t *br, unsigned int n, uint32_t *out)
{
	if (n == 0U)
	{
		*out = 0U;
		return 1;
	}

	if (br->bit_cnt < n)
	{
		br_fill(br);
		if (br->bit_cnt < n)
		{
			return 0;
		}
	}

	*out = (uint32_t)(br->bit_buf & ((1ULL << n) - 1ULL));
	br->bit_buf >>= n;
	br->bit_cnt -= n;
	return 1;
}

static void br_align_byte(flate_bitreader_t *br)
{
	unsigned int discard = br->bit_cnt & 7U;
	br->bit_buf >>= discard;
	br->bit_cnt -= discard;
}

static uint16_t reverse_bits(uint16_t code, unsigned int len)
{
	uint16_t res = 0U;
	for (unsigned int i = 0U; i < len; ++i)
	{
		res = (uint16_t)((res << 1U) | (code & 1U));
		code >>= 1U;
	}
	return res;
}

static int huff_build(flate_huff_t *h, const uint8_t *lengths, unsigned int num_syms)
{
	memset(h, 0, sizeof(*h));

	for (unsigned int i = 0U; i < num_syms; ++i)
	{
		uint8_t len = lengths[i];
		if (len > FLATE_MAX_BITS)
		{
			return 0;
		}
		if (len > 0U)
		{
			h->count[len]++;
		}
	}

	uint16_t offs[FLATE_MAX_BITS + 1U];
	uint16_t code = 0U;
	uint16_t sym_idx = 0U;
	int left = 1;

	for (unsigned int bits = 1U; bits <= FLATE_MAX_BITS; ++bits)
	{
		code = (uint16_t)((code + h->count[bits - 1U]) << 1U);
		h->first_code[bits] = code;
		h->first_sym[bits] = sym_idx;
		offs[bits] = sym_idx;
		sym_idx = (uint16_t)(sym_idx + h->count[bits]);

		left = (left << 1) - (int)h->count[bits];
		if (left < 0)
		{
			return 0;
		}
	}

	for (unsigned int i = 0U; i < num_syms; ++i)
	{
		uint8_t len = lengths[i];
		if (len > 0U)
		{
			h->symbol[offs[len]++] = (uint16_t)i;
		}
	}

	for (unsigned int bits = 1U; bits <= FLATE_FAST_BITS; ++bits)
	{
		uint16_t c = h->first_code[bits];
		uint16_t s = h->first_sym[bits];
		uint16_t cnt = h->count[bits];

		for (uint16_t k = 0U; k < cnt; ++k)
		{
			uint16_t sym = h->symbol[s + k];
			uint16_t rev = reverse_bits((uint16_t)(c + k), bits);
			uint16_t entry = (uint16_t)((bits << 10U) | (sym & 0x03ffU));
			unsigned int step = 1U << bits;

			for (unsigned int idx = rev; idx < FLATE_FAST_SIZE; idx += step)
			{
				h->fast[idx] = entry;
			}
		}
	}

	return 1;
}

static int huff_decode(flate_bitreader_t *br, const flate_huff_t *h, uint16_t *sym_out)
{
	if (br->bit_cnt < FLATE_MAX_BITS)
	{
		br_fill(br);
	}

	uint16_t entry = h->fast[br->bit_buf & (FLATE_FAST_SIZE - 1U)];
	if (entry != 0U)
	{
		unsigned int len = (unsigned int)(entry >> 10U);
		if (br->bit_cnt < len)
		{
			return 0;
		}
		*sym_out = (uint16_t)(entry & 0x03ffU);
		br->bit_buf >>= len;
		br->bit_cnt -= len;
		return 1;
	}

	uint32_t code = 0U;
	for (unsigned int bits = 1U; bits <= FLATE_MAX_BITS; ++bits)
	{
		uint32_t bit = 0U;
		if (!br_read_bits(br, 1U, &bit))
		{
			return 0;
		}
		code = (code << 1U) | bit;

		uint32_t first = h->first_code[bits];
		uint32_t cnt = h->count[bits];
		if (code >= first && (code - first) < cnt)
		{
			*sym_out = h->symbol[h->first_sym[bits] + (code - first)];
			return 1;
		}
	}

	return 0;
}

typedef struct
{
	uint8_t *data;
	size_t size;
	size_t cap;
} flate_outbuf_t;

static int out_ensure(flate_outbuf_t *ob, size_t extra)
{
	if (extra > SIZE_MAX - ob->size - 1U)
	{
		return 0;
	}

	size_t needed = ob->size + extra + 1U;
	if (needed <= ob->cap)
	{
		return 1;
	}

	size_t new_cap = (ob->cap == 0U) ? 65536U : ob->cap;
	while (new_cap < needed)
	{
		if (new_cap > SIZE_MAX / 2U)
		{
			new_cap = needed;
			break;
		}
		new_cap *= 2U;
	}

	uint8_t *p = (uint8_t *)realloc(ob->data, new_cap);
	if (p == NULL)
	{
		return 0;
	}

	ob->data = p;
	ob->cap = new_cap;
	return 1;
}

static int decode_block_data(flate_bitreader_t *br, const flate_huff_t *lit_huff, const flate_huff_t *dist_huff, flate_outbuf_t *ob)
{
	for (;;)
	{
		uint16_t sym = 0U;
		if (!huff_decode(br, lit_huff, &sym))
		{
			return 0;
		}

		if (sym < 256U)
		{
			if (!out_ensure(ob, 1U))
			{
				return 0;
			}
			ob->data[ob->size++] = (uint8_t)sym;
		}
		else if (sym == 256U)
		{
			return 1;
		}
		else
		{
			unsigned int len_idx = (unsigned int)sym - 257U;
			if (len_idx >= 29U)
			{
				return 0;
			}

			uint32_t extra = 0U;
			if (!br_read_bits(br, flate_len_extra[len_idx], &extra))
			{
				return 0;
			}
			size_t length = (size_t)flate_len_base[len_idx] + (size_t)extra;

			uint16_t dist_sym = 0U;
			if (!huff_decode(br, dist_huff, &dist_sym) || dist_sym >= 30U)
			{
				return 0;
			}

			uint32_t dist_extra = 0U;
			if (!br_read_bits(br, flate_dist_extra[dist_sym], &dist_extra))
			{
				return 0;
			}
			size_t distance = (size_t)flate_dist_base[dist_sym] + (size_t)dist_extra;

			if (distance == 0U || distance > ob->size)
			{
				return 0;
			}

			if (!out_ensure(ob, length))
			{
				return 0;
			}

			uint8_t *dst_ptr = ob->data + ob->size;
			const uint8_t *src_ptr = dst_ptr - distance;
			if (distance >= length)
			{
				memcpy(dst_ptr, src_ptr, length);
			}
			else
			{
				size_t copied = distance;
				memcpy(dst_ptr, src_ptr, copied);
				while (copied < length)
				{
					size_t step = length - copied;
					if (step > copied)
					{
						step = copied;
					}
					memcpy(dst_ptr + copied, dst_ptr, step);
					copied += step;
				}
			}
			ob->size += length;
		}
	}
}

static int build_fixed_trees(flate_huff_t *lit_huff, flate_huff_t *dist_huff)
{
	uint8_t lit_lens[288];
	uint8_t dist_lens[32];

	for (unsigned int i = 0U; i <= 143U; ++i)
	{
		lit_lens[i] = 8U;
	}
	for (unsigned int i = 144U; i <= 255U; ++i)
	{
		lit_lens[i] = 9U;
	}
	for (unsigned int i = 256U; i <= 279U; ++i)
	{
		lit_lens[i] = 7U;
	}
	for (unsigned int i = 280U; i <= 287U; ++i)
	{
		lit_lens[i] = 8U;
	}
	for (unsigned int i = 0U; i < 32U; ++i)
	{
		dist_lens[i] = 5U;
	}

	return huff_build(lit_huff, lit_lens, 288U) && huff_build(dist_huff, dist_lens, 32U);
}

static int build_dynamic_trees(flate_bitreader_t *br, flate_huff_t *lit_huff, flate_huff_t *dist_huff)
{
	uint32_t hlit_raw = 0U;
	uint32_t hdist_raw = 0U;
	uint32_t hclen_raw = 0U;

	if (!br_read_bits(br, 5U, &hlit_raw) ||
		!br_read_bits(br, 5U, &hdist_raw) ||
		!br_read_bits(br, 4U, &hclen_raw))
	{
		return 0;
	}

	unsigned int hlit = (unsigned int)hlit_raw + 257U;
	unsigned int hdist = (unsigned int)hdist_raw + 1U;
	unsigned int hclen = (unsigned int)hclen_raw + 4U;

	if (hlit > FLATE_MAX_LCODES || hdist > FLATE_MAX_DCODES)
	{
		return 0;
	}

	uint8_t clen_lens[19];
	memset(clen_lens, 0, sizeof(clen_lens));

	for (unsigned int i = 0U; i < hclen; ++i)
	{
		uint32_t v = 0U;
		if (!br_read_bits(br, 3U, &v))
		{
			return 0;
		}
		clen_lens[flate_clen_order[i]] = (uint8_t)v;
	}

	flate_huff_t clen_huff;
	if (!huff_build(&clen_huff, clen_lens, 19U))
	{
		return 0;
	}

	uint8_t all_lens[FLATE_MAX_CODES];
	memset(all_lens, 0, sizeof(all_lens));
	unsigned int total_codes = hlit + hdist;
	unsigned int idx = 0U;

	while (idx < total_codes)
	{
		uint16_t sym = 0U;
		if (!huff_decode(br, &clen_huff, &sym))
		{
			return 0;
		}

		if (sym < 16U)
		{
			all_lens[idx++] = (uint8_t)sym;
		}
		else if (sym == 16U)
		{
			uint32_t rep = 0U;
			if (idx == 0U || !br_read_bits(br, 2U, &rep))
			{
				return 0;
			}
			unsigned int count = (unsigned int)rep + 3U;
			if (idx + count > total_codes)
			{
				return 0;
			}
			uint8_t prev = all_lens[idx - 1U];
			for (unsigned int k = 0U; k < count; ++k)
			{
				all_lens[idx++] = prev;
			}
		}
		else if (sym == 17U)
		{
			uint32_t rep = 0U;
			if (!br_read_bits(br, 3U, &rep))
			{
				return 0;
			}
			unsigned int count = (unsigned int)rep + 3U;
			if (idx + count > total_codes)
			{
				return 0;
			}
			for (unsigned int k = 0U; k < count; ++k)
			{
				all_lens[idx++] = 0U;
			}
		}
		else if (sym == 18U)
		{
			uint32_t rep = 0U;
			if (!br_read_bits(br, 7U, &rep))
			{
				return 0;
			}
			unsigned int count = (unsigned int)rep + 11U;
			if (idx + count > total_codes)
			{
				return 0;
			}
			for (unsigned int k = 0U; k < count; ++k)
			{
				all_lens[idx++] = 0U;
			}
		}
		else
		{
			return 0;
		}
	}

	if (all_lens[256] == 0U)
	{
		return 0;
	}

	return huff_build(lit_huff, all_lens, hlit) && huff_build(dist_huff, all_lens + hlit, hdist);
}

static int inflate_raw_deflate(const uint8_t *src, size_t src_len, flate_outbuf_t *ob, size_t *bytes_consumed)
{
	flate_bitreader_t br;
	br_init(&br, src, src_len);

	uint32_t bfinal = 0U;
	do
	{
		uint32_t btype = 0U;
		if (!br_read_bits(&br, 1U, &bfinal) || !br_read_bits(&br, 2U, &btype))
		{
			return MY_FLATE_DATA_ERROR;
		}

		if (btype == 0U)
		{
			br_align_byte(&br);
			size_t unread_bytes = br.bit_cnt / 8U;
			br.byte_pos -= unread_bytes;
			br.bit_buf = 0ULL;
			br.bit_cnt = 0U;

			if (br.byte_pos + 4U > br.src_len)
			{
				return MY_FLATE_DATA_ERROR;
			}

			uint16_t len = (uint16_t)((uint16_t)br.src[br.byte_pos] | ((uint16_t)br.src[br.byte_pos + 1U] << 8U));
			uint16_t nlen = (uint16_t)((uint16_t)br.src[br.byte_pos + 2U] | ((uint16_t)br.src[br.byte_pos + 3U] << 8U));
			br.byte_pos += 4U;

			if ((uint16_t)(len ^ nlen) != 0xffffU)
			{
				return MY_FLATE_DATA_ERROR;
			}

			if (br.byte_pos + (size_t)len > br.src_len)
			{
				return MY_FLATE_DATA_ERROR;
			}

			if (len > 0U)
			{
				if (!out_ensure(ob, (size_t)len))
				{
					return MY_FLATE_MEM_ERROR;
				}
				memcpy(ob->data + ob->size, br.src + br.byte_pos, (size_t)len);
				ob->size += (size_t)len;
				br.byte_pos += (size_t)len;
			}
		}
		else if (btype == 1U)
		{
			flate_huff_t lit_huff;
			flate_huff_t dist_huff;
			if (!build_fixed_trees(&lit_huff, &dist_huff))
			{
				return MY_FLATE_DATA_ERROR;
			}
			if (!decode_block_data(&br, &lit_huff, &dist_huff, ob))
			{
				return MY_FLATE_DATA_ERROR;
			}
		}
		else if (btype == 2U)
		{
			flate_huff_t lit_huff;
			flate_huff_t dist_huff;
			if (!build_dynamic_trees(&br, &lit_huff, &dist_huff))
			{
				return MY_FLATE_DATA_ERROR;
			}
			if (!decode_block_data(&br, &lit_huff, &dist_huff, ob))
			{
				return MY_FLATE_DATA_ERROR;
			}
		}
		else
		{
			return MY_FLATE_DATA_ERROR;
		}
	} while (!bfinal);

	br_align_byte(&br);
	if (bytes_consumed != NULL)
	{
		*bytes_consumed = br.byte_pos - (br.bit_cnt / 8U);
	}

	return MY_FLATE_OK;
}

uint32_t my_flate_adler32(uint32_t adler, const uint8_t *buf, size_t len)
{
	const uint32_t MOD_ADLER = 65521U;
	uint32_t s1 = adler & 0xffffU;
	uint32_t s2 = (adler >> 16U) & 0xffffU;

	if (buf == NULL)
	{
		return 1U;
	}

	while (len > 0U)
	{
		size_t chunk = (len > 5552U) ? 5552U : len;
		len -= chunk;
		while (chunk >= 16U)
		{
			s1 += buf[0];
			s2 += s1;
			s1 += buf[1];
			s2 += s1;
			s1 += buf[2];
			s2 += s1;
			s1 += buf[3];
			s2 += s1;
			s1 += buf[4];
			s2 += s1;
			s1 += buf[5];
			s2 += s1;
			s1 += buf[6];
			s2 += s1;
			s1 += buf[7];
			s2 += s1;
			s1 += buf[8];
			s2 += s1;
			s1 += buf[9];
			s2 += s1;
			s1 += buf[10];
			s2 += s1;
			s1 += buf[11];
			s2 += s1;
			s1 += buf[12];
			s2 += s1;
			s1 += buf[13];
			s2 += s1;
			s1 += buf[14];
			s2 += s1;
			s1 += buf[15];
			s2 += s1;
			buf += 16U;
			chunk -= 16U;
		}
		while (chunk > 0U)
		{
			s1 += *buf++;
			s2 += s1;
			--chunk;
		}
		s1 %= MOD_ADLER;
		s2 %= MOD_ADLER;
	}

	return (s2 << 16U) | s1;
}

int my_flate_inflate(unsigned char **dest, size_t *destLen, const unsigned char *source, size_t sourceLen)
{
	if (dest == NULL || destLen == NULL || source == NULL || sourceLen == 0U)
	{
		return MY_FLATE_DATA_ERROR;
	}

	flate_outbuf_t ob;
	ob.data = *dest;
	ob.size = 0U;
	ob.cap = *destLen;

	int has_zlib_hdr = 0;
	size_t payload_offset = 0U;

	if (sourceLen >= 2U)
	{
		uint8_t cmf = source[0];
		uint8_t flg = source[1];
		uint16_t check = (uint16_t)(((uint16_t)cmf << 8U) | (uint16_t)flg);

		if ((cmf & 0x0fU) == 8U && ((cmf >> 4U) <= 7U) && (check % 31U) == 0U)
		{
			has_zlib_hdr = 1;
			payload_offset = 2U;
			if (flg & 0x20U)
			{
				if (sourceLen < 6U)
				{
					return MY_FLATE_DATA_ERROR;
				}
				payload_offset += 4U;
			}
		}
	}

	size_t consumed = 0U;
	int rc = MY_FLATE_DATA_ERROR;

	if (has_zlib_hdr && payload_offset < sourceLen)
	{
		rc = inflate_raw_deflate(source + payload_offset, sourceLen - payload_offset, &ob, &consumed);
		if (rc == MY_FLATE_OK)
		{
			size_t trailer_pos = payload_offset + consumed;
			if (trailer_pos + 4U <= sourceLen)
			{
				uint32_t expected_adler =
					((uint32_t)source[trailer_pos + 0U] << 24U) |
					((uint32_t)source[trailer_pos + 1U] << 16U) |
					((uint32_t)source[trailer_pos + 2U] << 8U) |
					((uint32_t)source[trailer_pos + 3U]);
				uint32_t actual_adler = my_flate_adler32(1U, ob.data, ob.size);
				if (expected_adler != actual_adler)
				{
					rc = MY_FLATE_DATA_ERROR;
				}
			}
		}
	}

	if (rc != MY_FLATE_OK)
	{
		ob.size = 0U;
		rc = inflate_raw_deflate(source, sourceLen, &ob, &consumed);
	}

	if (rc != MY_FLATE_OK)
	{
		*dest = ob.data;
		*destLen = 0U;
		return rc;
	}

	if (!out_ensure(&ob, 0U))
	{
		*dest = ob.data;
		*destLen = 0U;
		return MY_FLATE_MEM_ERROR;
	}

	uint8_t *trimmed = (uint8_t *)realloc(ob.data, ob.size + 1U);
	if (trimmed != NULL)
	{
		ob.data = trimmed;
	}
	ob.data[ob.size] = '\0';

	*dest = ob.data;
	*destLen = ob.size;
	return MY_FLATE_OK;
}

size_t my_flate_compressBound(size_t sourceLen)
{
	size_t blocks = (sourceLen == 0U) ? 1U : ((sourceLen + 65534U) / 65535U);
	return 2U + (blocks * 5U) + sourceLen + 4U;
}

int my_flate_compress2(unsigned char *dest, size_t *destLen, const unsigned char *source, size_t sourceLen)
{
	if (dest == NULL || destLen == NULL || (sourceLen > 0U && source == NULL))
	{
		return MY_FLATE_STREAM_ERROR;
	}

	size_t needed = my_flate_compressBound(sourceLen);
	if (*destLen < needed)
	{
		return MY_FLATE_DATA_ERROR;
	}

	size_t pos = 0U;
	dest[pos++] = 0x78U;
	dest[pos++] = 0x01U;

	size_t remaining = sourceLen;
	size_t src_pos = 0U;

	do
	{
		uint16_t chunk = (remaining > 65535U) ? 65535U : (uint16_t)remaining;
		remaining -= (size_t)chunk;
		uint8_t bfinal = (remaining == 0U) ? 1U : 0U;

		dest[pos++] = bfinal;
		dest[pos++] = (uint8_t)(chunk & 0xffU);
		dest[pos++] = (uint8_t)((chunk >> 8U) & 0xffU);
		uint16_t nlen = (uint16_t)(~chunk);
		dest[pos++] = (uint8_t)(nlen & 0xffU);
		dest[pos++] = (uint8_t)((nlen >> 8U) & 0xffU);

		if (chunk > 0U)
		{
			memcpy(dest + pos, source + src_pos, (size_t)chunk);
			pos += (size_t)chunk;
			src_pos += (size_t)chunk;
		}
	} while (remaining > 0U);

	uint32_t adler = my_flate_adler32(1U, source, sourceLen);
	dest[pos++] = (uint8_t)((adler >> 24U) & 0xffU);
	dest[pos++] = (uint8_t)((adler >> 16U) & 0xffU);
	dest[pos++] = (uint8_t)((adler >> 8U) & 0xffU);
	dest[pos++] = (uint8_t)(adler & 0xffU);

	*destLen = pos;
	return MY_FLATE_OK;
}
