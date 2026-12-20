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

#include "vlc_Scanner.h"
#include "vlc_Crypt_rc4.h"
#include "vlc_Crypt_md5.h"
#include "vlc_Crypt_sha2.h"
#include "vlc_Crypt_aes.h"
#include "vlc_Crypt.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif defined(__linux__)
#include <sys/random.h>
#endif

#define PDF_PASSWORD_PADDING_LEN 32U
#define PDF_MAX_PASSWORD_R56 127U
#define PDF_MAX_OBJECT_KEY_LEN 16U
#define MY_MAX_MD_SIZE 64U

static const unsigned char pdf_password_padding[PDF_PASSWORD_PADDING_LEN] = {
	0x28, 0xbf, 0x4e, 0x5e, 0x4e, 0x75, 0x8a, 0x41,
	0x64, 0x00, 0x4e, 0x56, 0xff, 0xfa, 0x01, 0x08,
	0x2e, 0x2e, 0x00, 0xb6, 0xd0, 0x68, 0x3e, 0x80,
	0x2f, 0x0c, 0xa9, 0xfe, 0x64, 0x53, 0x69, 0x7a};

static void secure_cleanse(void *ptr, size_t len)
{
	if (ptr == NULL || len == 0U)
	{
		return;
	}

	volatile unsigned char *p = (volatile unsigned char *)ptr;
	while (len--)
	{
		*p++ = 0;
	}
}

static int secure_memcmp(const void *a, const void *b, size_t len)
{
	const volatile unsigned char *pa = (const volatile unsigned char *)a;
	const volatile unsigned char *pb = (const volatile unsigned char *)b;
	unsigned char diff = 0;

	for (size_t i = 0; i < len; ++i)
	{
		diff |= (unsigned char)(pa[i] ^ pb[i]);
	}

	return (int)diff;
}

static int fill_random_bytes(unsigned char *buf, size_t len)
{
	if (buf == NULL || len == 0U)
	{
		return 0;
	}

#if defined(_WIN32)
	return BCRYPT_SUCCESS(BCryptGenRandom(NULL, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) ? 1 : 0;
#elif defined(__linux__)
	size_t done = 0;
	while (done < len)
	{
		ssize_t r = getrandom(buf + done, len - done, 0);
		if (r > 0)
		{
			done += (size_t)r;
			continue;
		}
		break;
	}
	if (done == len)
	{
		return 1;
	}
	FILE *fp = fopen("/dev/urandom", "rb");
	if (fp == NULL)
	{
		return 0;
	}
	size_t read_bytes = fread(buf + done, 1U, len - done, fp);
	fclose(fp);
	return (done + read_bytes == len) ? 1 : 0;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
	arc4random_buf(buf, len);
	return 1;
#else
	FILE *fp = fopen("/dev/urandom", "rb");
	if (fp == NULL)
	{
		return 0;
	}
	size_t read_bytes = fread(buf, 1U, len, fp);
	fclose(fp);
	return (read_bytes == len) ? 1 : 0;
#endif
}

static void set_error(PdfCryptoParams *cp, const char *message)
{
	if (cp == NULL)
	{
		return;
	}

	(void)snprintf(cp->szError, sizeof(cp->szError), "%s", message ? message : "Cryptographic error.");
}

void PdfCryptoParams_FreeOutput(PdfCryptoParams *cp)
{
	if (cp == NULL)
	{
		return;
	}

	if (cp->pszStream != NULL && cp->lenStreamValue != 0U)
	{
		secure_cleanse(cp->pszStream, (size_t)cp->lenStreamValue);
	}

	free(cp->pszStream);
	cp->pszStream = NULL;
	cp->lenStreamValue = 0;
	cp->lenStream = &cp->lenStreamValue;
}

int PdfCryptoInitialize(void)
{
	return 1;
}

int PdfCryptoShutdown(void)
{
	return 1;
}

static int hash_parts(const char *name, const unsigned char *const parts[], const size_t lengths[], size_t count, unsigned char *out, size_t *out_len)
{
	if (name == NULL || out == NULL)
	{
		return 0;
	}

	if (strcmp(name, "MD5") == 0)
	{
		my_md5_ctx_t ctx;
		if (!my_md5_init(&ctx))
		{
			return 0;
		}
		for (size_t i = 0; i < count; ++i)
		{
			if (lengths[i] != 0U && parts[i] == NULL)
			{
				my_md5_reset(&ctx);
				return 0;
			}
			if (lengths[i] != 0U && !my_md5_update(&ctx, parts[i], lengths[i]))
			{
				my_md5_reset(&ctx);
				return 0;
			}
		}
		if (!my_md5_final(&ctx, out))
		{
			return 0;
		}
		if (out_len != NULL)
		{
			*out_len = MY_MD5_DIGEST_SIZE;
		}
		return 1;
	}

	if (strcmp(name, "SHA256") == 0)
	{
		my_sha256_ctx_t ctx;
		if (!my_sha256_init(&ctx))
		{
			return 0;
		}
		for (size_t i = 0; i < count; ++i)
		{
			if (lengths[i] != 0U && parts[i] == NULL)
			{
				my_sha256_reset(&ctx);
				return 0;
			}
			if (lengths[i] != 0U && !my_sha256_update(&ctx, parts[i], lengths[i]))
			{
				my_sha256_reset(&ctx);
				return 0;
			}
		}
		if (!my_sha256_final(&ctx, out))
		{
			return 0;
		}
		if (out_len != NULL)
		{
			*out_len = MY_SHA256_DIGEST_SIZE;
		}
		return 1;
	}

	if (strcmp(name, "SHA384") == 0)
	{
		my_sha512_ctx_t ctx;
		if (!my_sha384_init(&ctx))
		{
			return 0;
		}
		for (size_t i = 0; i < count; ++i)
		{
			if (lengths[i] != 0U && parts[i] == NULL)
			{
				my_sha512_reset(&ctx);
				return 0;
			}
			if (lengths[i] != 0U && !my_sha512_update(&ctx, parts[i], lengths[i]))
			{
				my_sha512_reset(&ctx);
				return 0;
			}
		}
		if (!my_sha384_final(&ctx, out))
		{
			return 0;
		}
		if (out_len != NULL)
		{
			*out_len = MY_SHA384_DIGEST_SIZE;
		}
		return 1;
	}

	if (strcmp(name, "SHA512") == 0)
	{
		my_sha512_ctx_t ctx;
		if (!my_sha512_init(&ctx))
		{
			return 0;
		}
		for (size_t i = 0; i < count; ++i)
		{
			if (lengths[i] != 0U && parts[i] == NULL)
			{
				my_sha512_reset(&ctx);
				return 0;
			}
			if (lengths[i] != 0U && !my_sha512_update(&ctx, parts[i], lengths[i]))
			{
				my_sha512_reset(&ctx);
				return 0;
			}
		}
		if (!my_sha512_final(&ctx, out))
		{
			return 0;
		}
		if (out_len != NULL)
		{
			*out_len = MY_SHA512_DIGEST_SIZE;
		}
		return 1;
	}

	return 0;
}

static int digest_one(const char *name, const unsigned char *data, size_t data_len, unsigned char *out, size_t *out_len)
{
	const unsigned char *parts[1] = {data};
	const size_t lengths[1] = {data_len};
	return hash_parts(name, parts, lengths, 1U, out, out_len);
}

static int rc4_crypt(const unsigned char *key, size_t key_len, const unsigned char *input, size_t input_len, unsigned char *output)
{
	if (key == NULL || key_len == 0U)
	{
		return 0;
	}
	if (input_len == 0U)
	{
		return 1;
	}
	if (input == NULL || output == NULL)
	{
		return 0;
	}

	return my_rc4_process(key, key_len, input, output, input_len);
}

static int aes_crypt(int encrypt, const unsigned char *key, size_t key_len, const unsigned char *iv, const unsigned char *input, size_t input_len, unsigned char *output, size_t *output_len, int padding, int ecb)
{
	return my_aes_crypt_buffer(encrypt, key, key_len, iv, input, input_len, output, output_len, padding, ecb);
}

static void pad_legacy_password(const unsigned char *password, size_t password_len, unsigned char out[PDF_PASSWORD_PADDING_LEN])
{
	size_t copy_len = password_len < PDF_PASSWORD_PADDING_LEN ? password_len : PDF_PASSWORD_PADDING_LEN;

	if (copy_len != 0U && password != NULL)
	{
		memcpy(out, password, copy_len);
	}

	if (copy_len < PDF_PASSWORD_PADDING_LEN)
	{
		memcpy(out + copy_len, pdf_password_padding, PDF_PASSWORD_PADDING_LEN - copy_len);
	}
}

static int legacy_key_length(const PdfCryptoParams *cp, size_t *key_len)
{
	int bits = cp->keyLengthBits;

	if (cp->V <= 1 || cp->R == 2)
	{
		bits = 40;
	}

	if (bits == 0)
	{
		bits = 40;
	}

	if (bits < 40 || bits > 128 || (bits % 8) != 0)
	{
		return 0;
	}

	*key_len = (size_t)bits / 8U;
	return 1;
}

static int derive_legacy_file_key(const PdfCryptoParams *cp, const unsigned char *password, size_t password_len, unsigned char key[16], size_t *key_len)
{
	unsigned char padded[32];
	unsigned char p_bytes[4];
	unsigned char digest[MY_MAX_MD_SIZE];
	const unsigned char metadata_no[4] = {0xff, 0xff, 0xff, 0xff};
	const unsigned char *parts[5];
	size_t lengths[5];
	size_t dlen = 0;
	size_t wanted = 0;
	int rounds = 0;
	uint32_t pbits = 0;
	int ok = 0;

	if (!legacy_key_length(cp, &wanted))
	{
		return 0;
	}

	if (cp->lenO < 32U || cp->pO == NULL)
	{
		return 0;
	}

	pad_legacy_password(password, password_len, padded);

	pbits = (uint32_t)cp->P;
	p_bytes[0] = (unsigned char)(pbits & 0xffU);
	p_bytes[1] = (unsigned char)((pbits >> 8) & 0xffU);
	p_bytes[2] = (unsigned char)((pbits >> 16) & 0xffU);
	p_bytes[3] = (unsigned char)((pbits >> 24) & 0xffU);

	parts[0] = padded;
	lengths[0] = sizeof(padded);
	parts[1] = cp->pO;
	lengths[1] = 32U;
	parts[2] = p_bytes;
	lengths[2] = sizeof(p_bytes);
	parts[3] = cp->pID0;
	lengths[3] = cp->lenID0;
	parts[4] = metadata_no;
	lengths[4] = (cp->R >= 4 && cp->hasEncryptMetadata && !cp->encryptMetadata) ? 4U : 0U;

	if (!hash_parts("MD5", parts, lengths, 5U, digest, &dlen) || dlen < 16U)
	{
		goto done;
	}

	rounds = cp->R >= 3 ? 50 : 0;

	for (int i = 0; i < rounds; ++i)
	{
		if (!digest_one("MD5", digest, wanted, digest, &dlen) || dlen < 16U)
		{
			goto done;
		}
	}

	memcpy(key, digest, wanted);
	*key_len = wanted;
	ok = 1;

done:
	secure_cleanse(padded, sizeof(padded));
	secure_cleanse(digest, sizeof(digest));
	return ok;
}

static int rc4_repeat(unsigned char *data, size_t data_len, const unsigned char *base_key, size_t key_len, int reverse)
{
	unsigned char *tmp = NULL;
	unsigned char key[16];
	int ok = 0;

	tmp = (unsigned char *)malloc(data_len ? data_len : 1U);
	if (tmp == NULL || key_len == 0U || key_len > sizeof(key))
	{
		goto done;
	}

	for (int i = 0; i < 20; ++i)
	{
		int v = reverse ? (19 - i) : i;
		for (size_t j = 0; j < key_len; ++j)
		{
			key[j] = (unsigned char)(base_key[j] ^ (unsigned char)v);
		}

		if (!rc4_crypt(key, key_len, data, data_len, tmp))
		{
			goto done;
		}

		if (data_len != 0U)
		{
			memcpy(data, tmp, data_len);
		}
	}

	ok = 1;

done:
	secure_cleanse(key, sizeof(key));
	if (tmp != NULL)
	{
		secure_cleanse(tmp, data_len);
		free(tmp);
	}
	return ok;
}

static int check_legacy_user(const PdfCryptoParams *cp, const unsigned char *password, size_t password_len, unsigned char out_key[32], size_t *out_key_len)
{
	unsigned char key[16];
	unsigned char padded[32];
	unsigned char ucalc[32];
	unsigned char digest[MY_MAX_MD_SIZE];
	const unsigned char *parts[2];
	size_t lengths[2];
	size_t key_len = 0;
	size_t dlen = 0;
	int ok = 0;

	if (cp->lenU < 32U || cp->pU == NULL)
	{
		goto done;
	}

	if (!derive_legacy_file_key(cp, password, password_len, key, &key_len))
	{
		goto done;
	}

	if (cp->R == 2)
	{
		memcpy(padded, pdf_password_padding, 32U);
		if (!rc4_crypt(key, key_len, padded, 32U, ucalc))
		{
			goto done;
		}
		if (secure_memcmp(ucalc, cp->pU, 32U) != 0)
		{
			goto done;
		}
	}
	else
	{
		parts[0] = pdf_password_padding;
		lengths[0] = 32U;
		parts[1] = cp->pID0;
		lengths[1] = cp->lenID0;

		if (!hash_parts("MD5", parts, lengths, 2U, digest, &dlen) || dlen < 16U)
		{
			goto done;
		}

		memcpy(ucalc, digest, 16U);
		if (!rc4_repeat(ucalc, 16U, key, key_len, 0))
		{
			goto done;
		}
		if (secure_memcmp(ucalc, cp->pU, 16U) != 0)
		{
			goto done;
		}
	}

	memcpy(out_key, key, key_len);
	*out_key_len = key_len;
	ok = 1;

done:
	secure_cleanse(key, sizeof(key));
	secure_cleanse(padded, sizeof(padded));
	secure_cleanse(ucalc, sizeof(ucalc));
	secure_cleanse(digest, sizeof(digest));
	return ok;
}

static int check_legacy_owner(const PdfCryptoParams *cp, const unsigned char *password, size_t password_len, unsigned char out_key[32], size_t *out_key_len)
{
	unsigned char padded[32];
	unsigned char owner_key[MY_MAX_MD_SIZE];
	unsigned char user_pad[32];
	unsigned char md[MY_MAX_MD_SIZE];
	size_t owner_key_len = 0;
	size_t md_len = 0;
	size_t file_key_len = 0;
	size_t wanted = 0;
	int rounds = 0;
	int ok = 0;

	if (cp->lenO < 32U || cp->pO == NULL || cp->lenU < 32U || cp->pU == NULL)
	{
		goto done;
	}

	if (!legacy_key_length(cp, &wanted))
	{
		goto done;
	}

	pad_legacy_password(password, password_len, padded);

	if (!digest_one("MD5", padded, 32U, owner_key, &owner_key_len) || owner_key_len < 16U)
	{
		goto done;
	}

	rounds = cp->R >= 3 ? 50 : 0;

	for (int i = 0; i < rounds; ++i)
	{
		if (!digest_one("MD5", owner_key, wanted, md, &md_len))
		{
			goto done;
		}
		memcpy(owner_key, md, md_len);
		owner_key_len = md_len;
	}

	memcpy(user_pad, cp->pO, 32U);

	if (cp->R >= 3)
	{
		if (!rc4_repeat(user_pad, 32U, owner_key, wanted, 1))
		{
			goto done;
		}
	}
	else
	{
		if (!rc4_crypt(owner_key, wanted, user_pad, 32U, md))
		{
			goto done;
		}
		memcpy(user_pad, md, 32U);
	}

	if (!check_legacy_user(cp, user_pad, 32U, out_key, &file_key_len))
	{
		goto done;
	}

	*out_key_len = file_key_len;
	ok = 1;

done:
	secure_cleanse(padded, sizeof(padded));
	secure_cleanse(owner_key, sizeof(owner_key));
	secure_cleanse(user_pad, sizeof(user_pad));
	secure_cleanse(md, sizeof(md));
	return ok;
}

static int hash_r56(int revision,
					const unsigned char *password, size_t password_len,
					const unsigned char salt[8],
					const unsigned char *user_data, size_t user_data_len,
					unsigned char out[32])
{
	const unsigned char *parts[3];
	size_t lens[3];
	size_t k_len = 0;
	unsigned char k[MY_MAX_MD_SIZE];
	unsigned char next[MY_MAX_MD_SIZE];
	unsigned char *round_input = NULL;
	unsigned char *e = NULL;
	size_t round_base_len = 0;
	size_t max_base_len = 0;
	size_t e_len = 0;
	unsigned int round_no = 0;
	int sum_mod3 = 0;
	int ok = 0;
	const char *hash_name = NULL;

	if (password_len > PDF_MAX_PASSWORD_R56)
	{
		password_len = PDF_MAX_PASSWORD_R56;
	}

	parts[0] = password;
	lens[0] = password_len;
	parts[1] = salt;
	lens[1] = 8U;
	parts[2] = user_data;
	lens[2] = user_data_len;

	if (!hash_parts("SHA256", parts, lens, 3U, k, &k_len) || k_len != 32U)
	{
		goto done;
	}

	if (revision == 5)
	{
		memcpy(out, k, 32U);
		ok = 1;
		goto done;
	}

	if (password_len > SIZE_MAX - 64U || password_len + 64U > SIZE_MAX - user_data_len)
	{
		goto done;
	}

	max_base_len = password_len + 64U + user_data_len;

	if (max_base_len == 0U || max_base_len > (SIZE_MAX - 16U) / 64U)
	{
		goto done;
	}

	round_input = (unsigned char *)malloc(max_base_len * 64U);
	e = (unsigned char *)malloc(max_base_len * 64U + 16U);

	if (round_input == NULL || e == NULL)
	{
		goto done;
	}

	for (;;)
	{
		unsigned char *q = round_input;

		if (password_len > SIZE_MAX - k_len || password_len + k_len > SIZE_MAX - user_data_len)
		{
			goto done;
		}

		round_base_len = password_len + k_len + user_data_len;

		for (size_t j = 0; j < 64U; ++j)
		{
			if (password_len)
			{
				memcpy(q, password, password_len);
				q += password_len;
			}

			memcpy(q, k, k_len);
			q += k_len;

			if (user_data_len)
			{
				memcpy(q, user_data, user_data_len);
				q += user_data_len;
			}
		}

		size_t enc_len = 0;
		if (!aes_crypt(1, k, 16U, k + 16, round_input, round_base_len * 64U, e, &enc_len, 0, 0))
		{
			goto done;
		}
		e_len = enc_len;

		sum_mod3 = 0;
		for (size_t i = 0; i < 16U; ++i)
		{
			sum_mod3 += e[i];
		}
		sum_mod3 %= 3;

		hash_name = sum_mod3 == 0 ? "SHA256" : (sum_mod3 == 1 ? "SHA384" : "SHA512");

		if (!digest_one(hash_name, e, e_len, next, &k_len))
		{
			goto done;
		}

		memcpy(k, next, k_len);
		++round_no;

		if (round_no >= 64U && e[e_len - 1U] <= (unsigned char)(round_no - 32U))
		{
			break;
		}

		if (round_no >= 287U)
		{
			break;
		}
	}

	memcpy(out, k, 32U);
	ok = 1;

done:
	secure_cleanse(k, sizeof(k));
	secure_cleanse(next, sizeof(next));

	if (round_input != NULL)
	{
		secure_cleanse(round_input, max_base_len * 64U);
		free(round_input);
	}

	if (e != NULL)
	{
		secure_cleanse(e, max_base_len * 64U + 16U);
		free(e);
	}

	return ok;
}

static int check_perms(const PdfCryptoParams *cp, const unsigned char file_key[32])
{
	unsigned char clear[32];
	size_t clear_len = 0;
	uint32_t pbits = 0;
	int ok = 0;

	if (cp->pPerms == NULL || cp->lenPerms < 16U)
	{
		return 1;
	}

	if (!aes_crypt(0, file_key, 32U, NULL, cp->pPerms, 16U, clear, &clear_len, 0, 1) || clear_len != 16U)
	{
		goto done;
	}

	pbits = (uint32_t)cp->P;

	if (clear[0] != (unsigned char)pbits || clear[1] != (unsigned char)(pbits >> 8) || clear[2] != (unsigned char)(pbits >> 16) || clear[3] != (unsigned char)(pbits >> 24))
	{
		goto done;
	}

	if (clear[9] != 'a' || clear[10] != 'd' || clear[11] != 'b')
	{
		goto done;
	}

	if (clear[8] != ((cp->hasEncryptMetadata && !cp->encryptMetadata) ? 'F' : 'T'))
	{
		goto done;
	}

	ok = 1;

done:
	secure_cleanse(clear, sizeof(clear));
	return ok;
}

static int authenticate_r56(const PdfCryptoParams *cp,
							const unsigned char *password, size_t password_len,
							unsigned char key[32])
{
	unsigned char hash[32];
	unsigned char intermediate[32];
	unsigned char zero_iv[16] = {0};
	size_t clear_len = 0;
	int ok = 0;

	if (cp->lenO < 48U || cp->pO == NULL || cp->lenU < 48U || cp->pU == NULL ||
		cp->lenOE < 32U || cp->pOE == NULL || cp->lenUE < 32U || cp->pUE == NULL ||
		cp->lenPerms < 16U || cp->pPerms == NULL)
	{
		return 0;
	}

	if (password_len > PDF_MAX_PASSWORD_R56)
	{
		password_len = PDF_MAX_PASSWORD_R56;
	}

	if (hash_r56(cp->R, password, password_len, cp->pO + 32, cp->pU, 48U, hash) && secure_memcmp(hash, cp->pO, 32U) == 0)
	{
		if (!hash_r56(cp->R, password, password_len, cp->pO + 40, cp->pU, 48U, intermediate))
		{
			goto done;
		}

		if (!aes_crypt(0, intermediate, 32U, zero_iv, cp->pOE, 32U, key, &clear_len, 0, 0) || clear_len != 32U)
		{
			goto done;
		}
	}
	else if (hash_r56(cp->R, password, password_len, cp->pU + 32, NULL, 0U, hash) && secure_memcmp(hash, cp->pU, 32U) == 0)
	{
		if (!hash_r56(cp->R, password, password_len, cp->pU + 40, NULL, 0U, intermediate))
		{
			goto done;
		}

		if (!aes_crypt(0, intermediate, 32U, zero_iv, cp->pUE, 32U, key, &clear_len, 0, 0) || clear_len != 32U)
		{
			goto done;
		}
	}
	else
	{
		goto done;
	}

	if (!check_perms(cp, key))
	{
		goto done;
	}

	ok = 1;

done:
	secure_cleanse(hash, sizeof(hash));
	secure_cleanse(intermediate, sizeof(intermediate));
	return ok;
}

static int try_password_candidate(const PdfCryptoParams *cp,
								  const unsigned char *password, size_t password_len,
								  unsigned char key[32], size_t *key_len)
{
	if (password_len != 0U && password == NULL)
	{
		return 0;
	}

	if (cp->R >= 2 && cp->R <= 4)
	{
		if (check_legacy_user(cp, password, password_len, key, key_len))
		{
			return 1;
		}

		return check_legacy_owner(cp, password, password_len, key, key_len);
	}

	if (cp->R == 5 || cp->R == 6)
	{
		if (authenticate_r56(cp, password, password_len, key))
		{
			*key_len = 32U;
			return 1;
		}

		return 0;
	}

	return -1;
}

static int get_file_key(PdfCryptoParams *cp, unsigned char key[32], size_t *key_len)
{
	int status = 0;

	if (cp->bUseProvidedFileKey)
	{
		if (cp->lenFileKey == 0U || cp->lenFileKey > sizeof(cp->fileKey))
		{
			set_error(cp, "Invalid file key length.");
			return 0;
		}

		memcpy(key, cp->fileKey, cp->lenFileKey);
		*key_len = cp->lenFileKey;
		return 1;
	}

	if (cp->R < 2 || cp->R > 6)
	{
		set_error(cp, "Unsupported PDF revision: R=2..R=6 are handled.");
		return 0;
	}

	if (cp->bPasswordSet)
	{
		status = try_password_candidate(cp, cp->pPassword, cp->lenPassword, key, key_len);
	}

	if (status == 0 && cp->bUserPasswordSet)
	{
		status = try_password_candidate(cp, cp->pUserPassword, cp->lenUserPassword, key, key_len);
	}

	if (status == 0 && cp->bOwnerPasswordSet)
	{
		status = try_password_candidate(cp, cp->pOwnerPassword, cp->lenOwnerPassword, key, key_len);
	}

	if (status <= 0)
	{
		set_error(cp, status < 0 ? "Unsupported PDF revision." : "Wrong password, incomplete Encrypt dictionary or unsupported algorithm.");
		return 0;
	}

	if (*key_len > sizeof(cp->fileKey))
	{
		set_error(cp, "The derived key exceeds the supported size.");
		secure_cleanse(key, 32U);
		return 0;
	}

	memcpy(cp->fileKey, key, *key_len);
	cp->lenFileKey = *key_len;
	cp->bUseProvidedFileKey = 1;

	return 1;
}

int PdfCryptoParams_Authenticate(PdfCryptoParams *cp)
{
	unsigned char key[32];
	size_t key_len = 0;
	int retValue = 0;

	memset(key, 0, sizeof(key));

	if (cp == NULL)
	{
		return 0;
	}

	cp->szError[0] = '\0';

	if (!get_file_key(cp, key, &key_len))
	{
		goto uscita;
	}

	retValue = 1;

uscita:
	secure_cleanse(key, sizeof(key));
	return retValue;
}

static PdfCryptMethod choose_method(const PdfCryptoParams *cp)
{
	PdfCryptMethod method;

	if (cp->method != PDF_CRYPT_AUTO)
	{
		return cp->method;
	}

	if (cp->V < 4)
	{
		return PDF_CRYPT_RC4;
	}

	switch (cp->target)
	{
	case PDF_CRYPT_TARGET_STRING:
		method = cp->strMethod;
		if (method == PDF_CRYPT_AUTO &&
			cp->streamMethod != PDF_CRYPT_AUTO &&
			cp->streamMethod != PDF_CRYPT_NONE)
		{
			method = cp->streamMethod;
		}
		break;

	case PDF_CRYPT_TARGET_EMBEDDED_FILE:
		method = cp->embeddedFileMethod != PDF_CRYPT_AUTO
					 ? cp->embeddedFileMethod
					 : cp->streamMethod;
		break;

	case PDF_CRYPT_TARGET_STREAM:
	default:
		method = cp->streamMethod;
		break;
	}

	return method;
}

static int derive_object_key(const PdfCryptoParams *cp,
							 const unsigned char *file_key, size_t file_key_len,
							 PdfCryptMethod method, unsigned char object_key[16], size_t *object_key_len)
{
	unsigned char id_bytes[5];
	unsigned char digest[MY_MAX_MD_SIZE];
	const unsigned char salt[] = {'s', 'A', 'l', 'T'};
	const unsigned char *parts[3];
	size_t lens[3];
	size_t digest_len = 0;
	size_t n = 0;
	uint32_t obj = cp->objectNumber;
	uint32_t gen = cp->generationNumber;
	int ok = 0;

	if (cp->V >= 5)
	{
		return 0;
	}

	if (file_key_len == 0U || file_key_len > 16U)
	{
		return 0;
	}

	id_bytes[0] = (unsigned char)(obj & 0xffU);
	id_bytes[1] = (unsigned char)((obj >> 8) & 0xffU);
	id_bytes[2] = (unsigned char)((obj >> 16) & 0xffU);
	id_bytes[3] = (unsigned char)(gen & 0xffU);
	id_bytes[4] = (unsigned char)((gen >> 8) & 0xffU);

	parts[0] = file_key;
	lens[0] = file_key_len;
	parts[1] = id_bytes;
	lens[1] = sizeof(id_bytes);
	parts[2] = salt;
	lens[2] = method == PDF_CRYPT_AESV2 ? sizeof(salt) : 0U;

	if (!hash_parts("MD5", parts, lens, 3U, digest, &digest_len) || digest_len < 16U)
	{
		goto done;
	}

	n = file_key_len + 5U;
	if (n > PDF_MAX_OBJECT_KEY_LEN)
	{
		n = PDF_MAX_OBJECT_KEY_LEN;
	}

	memcpy(object_key, digest, n);
	*object_key_len = n;
	ok = 1;

done:
	secure_cleanse(digest, sizeof(digest));
	secure_cleanse(id_bytes, sizeof(id_bytes));
	return ok;
}

static int transform(PdfCryptoParams *cp, int encrypt)
{
	PdfCryptMethod method;
	unsigned char file_key[32];
	unsigned char object_key[16];
	unsigned char iv[16];
	size_t file_key_len = 0;
	size_t object_key_len = 0;
	size_t out_len = 0;
	size_t out_cap = 0;
	unsigned char *out = NULL;
	const unsigned char *key_for_data = NULL;
	size_t key_for_data_len = 0;
	int ok = 0;

	memset(file_key, 0, sizeof(file_key));
	memset(object_key, 0, sizeof(object_key));
	memset(iv, 0, sizeof(iv));

	if (cp == NULL)
	{
		return 0;
	}

	PdfCryptoParams_FreeOutput(cp);
	cp->szError[0] = '\0';

	if (cp->lenInput != 0U && cp->pInput == NULL)
	{
		set_error(cp, "pInput is NULL but lenInput is not zero.");
		goto done;
	}

	method = choose_method(cp);

	if (method == PDF_CRYPT_AUTO)
	{
		set_error(cp, "Unresolved crypt filter: set method/strMethod/streamMethod according to /CF.");
		goto done;
	}

	if (method < PDF_CRYPT_NONE || method > PDF_CRYPT_AESV3)
	{
		set_error(cp, "Invalid encryption method.");
		goto done;
	}

	if (method == PDF_CRYPT_NONE)
	{
		out_cap = cp->lenInput ? cp->lenInput : 1U;
		out = (unsigned char *)malloc(out_cap);

		if (out == NULL)
		{
			set_error(cp, "malloc failed for the output stream.");
			goto done;
		}

		if (cp->lenInput)
		{
			memcpy(out, cp->pInput, cp->lenInput);
		}

		out_len = cp->lenInput;
		goto success;
	}

	if (!get_file_key(cp, file_key, &file_key_len))
	{
		goto done;
	}

	if (method == PDF_CRYPT_RC4 || method == PDF_CRYPT_AESV2)
	{
		if (cp->V >= 5)
		{
			set_error(cp, "RC4/AESV2 are not valid for the PDF R=5/6 path.");
			goto done;
		}

		if (!derive_object_key(cp, file_key, file_key_len, method, object_key, &object_key_len))
		{
			set_error(cp, "Unable to derive the PDF object key.");
			goto done;
		}

		key_for_data = object_key;
		key_for_data_len = object_key_len;
	}
	else if (method == PDF_CRYPT_AESV3)
	{
		if (file_key_len != 32U)
		{
			set_error(cp, "AESV3 requires a 32-byte file key.");
			goto done;
		}
		key_for_data = file_key;
		key_for_data_len = 32U;
	}

	if (method == PDF_CRYPT_RC4)
	{
		out_cap = cp->lenInput ? cp->lenInput : 1U;
		out = (unsigned char *)malloc(out_cap);

		if (out == NULL)
		{
			set_error(cp, "malloc failed for the RC4 stream.");
			goto done;
		}

		if (!rc4_crypt(key_for_data, key_for_data_len, cp->pInput, cp->lenInput, out))
		{
			set_error(cp, "RC4 decryption failed.");
			goto done;
		}

		out_len = cp->lenInput;
	}
	else if (method == PDF_CRYPT_AESV2 || method == PDF_CRYPT_AESV3)
	{
		if (encrypt)
		{
			size_t cap = 0;

			if (cp->lenInput > SIZE_MAX - 48U)
			{
				set_error(cp, "Input too large.");
				goto done;
			}

			cap = cp->lenInput + 48U;
			out_cap = cap ? cap : 1U;
			out = (unsigned char *)malloc(out_cap);

			if (out == NULL)
			{
				set_error(cp, "malloc failed for the AES stream.");
				goto done;
			}

			if (!fill_random_bytes(iv, sizeof(iv)))
			{
				set_error(cp, "Failed to generate the random IV vector.");
				goto done;
			}

			memcpy(out, iv, 16U);

			if (!aes_crypt(1, key_for_data, key_for_data_len, iv, cp->pInput, cp->lenInput, out + 16, &out_len, 1, 0))
			{
				set_error(cp, "AES-CBC encryption failed.");
				goto done;
			}

			out_len += 16U;
		}
		else
		{
			size_t encrypted_len = 0;

			if (cp->lenInput < 32U || ((cp->lenInput - 16U) % 16U) != 0U)
			{
				set_error(cp, "Malformed AES stream: expected a 16-byte IV and ciphertext in 16-byte blocks.");
				goto done;
			}

			encrypted_len = cp->lenInput - 16U;
			out_cap = encrypted_len ? encrypted_len : 1U;
			out = (unsigned char *)malloc(out_cap);

			if (out == NULL)
			{
				set_error(cp, "malloc failed for the decrypted AES stream.");
				goto done;
			}

			if (!aes_crypt(0, key_for_data, key_for_data_len, cp->pInput, cp->pInput + 16U, encrypted_len, out, &out_len, 1, 0))
			{
				set_error(cp, "AES decryption failed: wrong password, damaged ciphertext or invalid padding.");
				goto done;
			}
		}
	}
	else
	{
		set_error(cp, "Unhandled encryption method.");
		goto done;
	}

success:
	if (out_len > UINT_MAX)
	{
		set_error(cp, "The output exceeds UINT_MAX: the lenStream contract uses unsigned int.");
		goto done;
	}

	cp->pszStream = out;
	cp->lenStreamValue = (unsigned int)out_len;
	cp->lenStream = &cp->lenStreamValue;
	out = NULL;
	ok = 1;

done:
	if (out != NULL)
	{
		secure_cleanse(out, out_cap);
		free(out);
	}
	secure_cleanse(file_key, sizeof(file_key));
	secure_cleanse(object_key, sizeof(object_key));
	secure_cleanse(iv, sizeof(iv));

	return ok;
}

int Encrypt(struct tagParams *pParams)
{
	if (pParams == NULL || pParams->pCryptoParams == NULL)
	{
		return 0;
	}

	return transform(pParams->pCryptoParams, 1);
}

int Decrypt(struct tagParams *pParams)
{
	if (pParams == NULL || pParams->pCryptoParams == NULL)
	{
		return 0;
	}

	return transform(pParams->pCryptoParams, 0);
}
