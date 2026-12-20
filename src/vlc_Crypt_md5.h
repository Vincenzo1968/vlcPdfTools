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

#ifndef VLC_CRYPT_MD5_H
#define VLC_CRYPT_MD5_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define MY_MD5_DIGEST_SIZE 16U
#define MY_MD5_BLOCK_SIZE 64U

	typedef struct
	{
		uint32_t state[4];
		uint64_t count;
		uint8_t buffer[MY_MD5_BLOCK_SIZE];
	} my_md5_ctx_t;

	int my_md5_init(my_md5_ctx_t *ctx);
	int my_md5_update(my_md5_ctx_t *ctx, const uint8_t *data, size_t len);
	int my_md5_final(my_md5_ctx_t *ctx, uint8_t digest[MY_MD5_DIGEST_SIZE]);
	void my_md5_reset(my_md5_ctx_t *ctx);
	int my_md5_process(const uint8_t *data, size_t len, uint8_t digest[MY_MD5_DIGEST_SIZE]);

#ifdef __cplusplus
}
#endif

#endif // VLC_CRYPT_MD5_H
