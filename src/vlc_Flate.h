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

#ifndef VLC_FLATE_H
#define VLC_FLATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define MY_FLATE_OK 0
#define MY_FLATE_STREAM_END 1
#define MY_FLATE_ERRNO (-1)
#define MY_FLATE_STREAM_ERROR (-2)
#define MY_FLATE_DATA_ERROR (-3)
#define MY_FLATE_MEM_ERROR (-4)
#define MY_FLATE_VERSION_ERROR (-6)

	// Compute RFC 1950 Adler-32 checksum.
	uint32_t my_flate_adler32(uint32_t adler, const uint8_t *buf, size_t len);

	// Decompress a zlib-wrapped (RFC 1950) or raw Deflate (RFC 1951) stream into *dest.
	// Reallocates *dest as needed and appends a trailing '\0' byte at (*dest)[*destLen].
	// Returns MY_FLATE_OK on success, or MY_FLATE_DATA_ERROR / MY_FLATE_MEM_ERROR on failure.
	int my_flate_inflate(unsigned char **dest, size_t *destLen, const unsigned char *source, size_t sourceLen);

	// Upper bound for my_flate_compress2 output buffer size.
	size_t my_flate_compressBound(size_t sourceLen);

	// Wrap sourceLen bytes into a valid RFC 1950 stream (stored Deflate blocks + Adler-32).
	int my_flate_compress2(unsigned char *dest, size_t *destLen, const unsigned char *source, size_t sourceLen);

#ifdef __cplusplus
}
#endif

#endif // VLC_FLATE_H
