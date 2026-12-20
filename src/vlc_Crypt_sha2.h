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

#ifndef VLC_CRYPT_SHA2_H
#define VLC_CRYPT_SHA2_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define MY_SHA256_DIGEST_SIZE 32U
#define MY_SHA256_BLOCK_SIZE 64U

#define MY_SHA384_DIGEST_SIZE 48U
#define MY_SHA512_DIGEST_SIZE 64U
#define MY_SHA512_BLOCK_SIZE 128U

	typedef struct
	{
		uint32_t state[8];
		uint64_t count;
		uint8_t buffer[MY_SHA256_BLOCK_SIZE];
	} my_sha256_ctx_t;

	typedef struct
	{
		uint64_t state[8];
		uint64_t count_low;
		uint64_t count_high;
		uint8_t buffer[MY_SHA512_BLOCK_SIZE];
		size_t digest_len;
	} my_sha512_ctx_t;

	// SHA-256 API
	int my_sha256_init(my_sha256_ctx_t *ctx);
	int my_sha256_update(my_sha256_ctx_t *ctx, const uint8_t *data, size_t len);
	int my_sha256_final(my_sha256_ctx_t *ctx, uint8_t digest[MY_SHA256_DIGEST_SIZE]);
	void my_sha256_reset(my_sha256_ctx_t *ctx);
	int my_sha256_process(const uint8_t *data, size_t len, uint8_t digest[MY_SHA256_DIGEST_SIZE]);

	// SHA-384 / SHA-512 API (same 64-bit compression core)
	int my_sha384_init(my_sha512_ctx_t *ctx);
	int my_sha384_final(my_sha512_ctx_t *ctx, uint8_t digest[MY_SHA384_DIGEST_SIZE]);
	int my_sha384_process(const uint8_t *data, size_t len, uint8_t digest[MY_SHA384_DIGEST_SIZE]);

	int my_sha512_init(my_sha512_ctx_t *ctx);
	int my_sha512_update(my_sha512_ctx_t *ctx, const uint8_t *data, size_t len);
	int my_sha512_final(my_sha512_ctx_t *ctx, uint8_t digest[MY_SHA512_DIGEST_SIZE]);
	void my_sha512_reset(my_sha512_ctx_t *ctx);
	int my_sha512_process(const uint8_t *data, size_t len, uint8_t digest[MY_SHA512_DIGEST_SIZE]);

#ifdef __cplusplus
}
#endif

#endif // VLC_CRYPT_SHA2_H
