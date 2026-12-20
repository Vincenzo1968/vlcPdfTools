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

#ifndef VLC_CRYPT_AES_H
#define VLC_CRYPT_AES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define MY_AES_BLOCK_SIZE 16U
#define MY_AES_MAX_ROUND_KEYS 60U

	typedef struct
	{
		uint32_t enc_round_keys[MY_AES_MAX_ROUND_KEYS];
		uint32_t dec_round_keys[MY_AES_MAX_ROUND_KEYS];
		int rounds;
	} my_aes_ctx_t;

	// Initialize AES context for 128-bit (16 bytes) or 256-bit (32 bytes) keys.
	int my_aes_init(my_aes_ctx_t *ctx, const uint8_t *key, size_t key_len);

	// Clear sensitive key material from memory.
	void my_aes_reset(my_aes_ctx_t *ctx);

	// Single 16-byte block operations (ECB primitive).
	int my_aes_encrypt_block(const my_aes_ctx_t *ctx, const uint8_t in[MY_AES_BLOCK_SIZE], uint8_t out[MY_AES_BLOCK_SIZE]);
	int my_aes_decrypt_block(const my_aes_ctx_t *ctx, const uint8_t in[MY_AES_BLOCK_SIZE], uint8_t out[MY_AES_BLOCK_SIZE]);

	// Buffer operations matching PDF encryption needs:
	// - ecb != 0: ECB mode (iv ignored); ecb == 0: CBC mode (16-byte iv required).
	// - padding != 0: PKCS#7 padding; padding == 0: raw multiple of 16 bytes.
	int my_aes_crypt_buffer(
		int encrypt,
		const uint8_t *key,
		size_t key_len,
		const uint8_t *iv,
		const uint8_t *input,
		size_t input_len,
		uint8_t *output,
		size_t *output_len,
		int padding,
		int ecb);

#ifdef __cplusplus
}
#endif

#endif // VLC_CRYPT_AES_H
