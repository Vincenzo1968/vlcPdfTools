/*    Copyright (C) 2026 Vincenzo Lo Cicero

Author: Vincenzo Lo Cicero.
e-mail: vincenzolocicero68@gmail.com

This file is part of vlcpdftools.

vlcpdftools is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any side version.

vlcpdftools is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty
MERCHANTABILITY or FITNESS FOR PARTICULAR PURPOSE. See the
GNU General Public License for details.

You should have received a copy of the GNU General Public License
along with vlcpdftools. If not, see <http://www.gnu.org/licenses/>. */

/*
 * vlcpdftools.h  --  API PUBBLICA di libvlcpdftools
 *
* Rules for this API (applicable to any language: C, C++, Python/ctypes, C#, Rust, Go...):
*   - Prefixes: `vlcpdf_PascalCase` for functions and types; `VLCPDF_UPPERCASE` for constants/macros. 
*   - All strings must be UTF-8 (`char *`) and null-terminated (`'\0'`). Never use `wchar_t` (which is 16-bit on Windows and 32-bit on Linux). 
*   - Use only fixed-width integers (`int32_t`, `int64_t`, `uint32_t`) and `size_t`. Never use `long` or the C99 `bool` type. 
*   - No `FILE*` pointers, no passing structs by value, and no public structs with a "fragile" memory layout:
*     the context must be an opaque pointer. 
*   - Any function that can fail must return `vlcpdf_Status` (where `0` equals `VLCPDF_OK`). 
*   - Memory allocated by the library must be freed *only* using the library's own functions. 
*   - The library never writes to `stdout`/`stderr` and never creates files in the current working directory (CWD); all output is handled via callbacks.
*    (The CLI—`main.c`—installs callbacks that perform printing, consistent with current behavior.)
*   - The caller should set the UTF-8 locale (via `setlocale`) only if they are using C printing functions; the library itself never calls `setlocale()`. 
*   - Thread safety: Two distinct `vlcpdf_Context` instances may be used by different threads; however, a single context must *not* be accessed
*     by multiple threads simultaneously. `vlcpdf_Init` and `vlcpdf_Shutdown` should be called once per process.
 */

#ifndef VLCPDFTOOLS_H
#define VLCPDFTOOLS_H

#include <stddef.h>   /* size_t */
#include <stdint.h>   /* int32_t, int64_t */

/* ---------------------------------------------------------------------------
 * 1. Visibility / calling convention (the ONLY place where they appear)
 * -------------------------------------------------------------------------*/
#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(VLCPDF_STATIC)
#    define VLCPDF_API
#  elif defined(VLCPDF_BUILDING_DLL)
#    define VLCPDF_API __declspec(dllexport)
#  else
#    define VLCPDF_API __declspec(dllimport)
#  endif
#  define VLCPDF_CALL __cdecl
#else
#  if defined(__GNUC__) && __GNUC__ >= 4
#    define VLCPDF_API __attribute__((visibility("default")))
#  else
#    define VLCPDF_API
#  endif
#  define VLCPDF_CALL
#endif

#ifdef __cplusplus
#  define VLCPDF_BEGIN_DECLS extern "C" {
#  define VLCPDF_END_DECLS   }
#else
#  define VLCPDF_BEGIN_DECLS
#  define VLCPDF_END_DECLS
#endif

VLCPDF_BEGIN_DECLS

/* ---------------------------------------------------------------------------
 * 2. Version
 * -------------------------------------------------------------------------*/
#define VLCPDF_VERSION_MAJOR 0
#define VLCPDF_VERSION_MINOR 1
#define VLCPDF_VERSION_PATCH 0

/* Runtime version (static string, do not free), e.g., "0.1.0". 
* Useful for verifying that the loaded .so/.dll matches the headers used. */
VLCPDF_API const char * VLCPDF_CALL vlcpdf_GetVersion(void);

/* ---------------------------------------------------------------------------
 * 3. Status / errors
 * -------------------------------------------------------------------------*/
typedef enum vlcpdf_Status
{
	VLCPDF_OK                    = 0,
	VLCPDF_ERR_INVALID_ARGUMENT  = 1,   
	VLCPDF_ERR_OUT_OF_MEMORY     = 2,
	VLCPDF_ERR_FILE_OPEN         = 3,   
	VLCPDF_ERR_NOT_A_PDF         = 4,
	VLCPDF_ERR_CORRUPTED         = 5,   
	VLCPDF_ERR_ENCRYPTED         = 6,   
	VLCPDF_ERR_UNSUPPORTED       = 7,
	VLCPDF_ERR_CANCELLED         = 8,   
	VLCPDF_ERR_FILE_ERRORS       = 9,   
	VLCPDF_ERR_INTERNAL          = 99,
	VLCPDF_STATUS_FORCE_INT32    = 0x7fffffff   
} vlcpdf_Status;

VLCPDF_API const char * VLCPDF_CALL vlcpdf_StatusString(vlcpdf_Status status);

struct vlcpdf_Context;
typedef struct vlcpdf_Context vlcpdf_Context;
VLCPDF_API const char * VLCPDF_CALL vlcpdf_GetLastError(const vlcpdf_Context *ctx);

VLCPDF_API vlcpdf_Status VLCPDF_CALL vlcpdf_Init(void);
VLCPDF_API void         VLCPDF_CALL vlcpdf_Shutdown(void);

VLCPDF_API vlcpdf_Context * VLCPDF_CALL vlcpdf_CreateContext(void);
VLCPDF_API void            VLCPDF_CALL vlcpdf_DestroyContext(vlcpdf_Context *ctx);

typedef int (VLCPDF_CALL *vlcpdf_PageTextCallback)(void *user_data,
                                                 const char *file_path,
                                                 int32_t page_number,
                                                 const char *text,
                                                 size_t byte_len);

typedef int (VLCPDF_CALL *vlcpdf_WordFoundCallback)(void *user_data,
                                                  const char *file_path,
                                                  int32_t page_number,
                                                  const char *word);

typedef enum vlcpdf_MessageLevel
{
	VLCPDF_MSG_INFO    = 0,
	VLCPDF_MSG_WARNING = 1,
	VLCPDF_MSG_ERROR   = 2,
	VLCPDF_MSG_FORCE_INT32 = 0x7fffffff
} vlcpdf_MessageLevel;

typedef void (VLCPDF_CALL *vlcpdf_MessageCallback)(void *user_data,
                                                 vlcpdf_MessageLevel level,
                                                 const char *file_path,
                                                 const char *message);

typedef int (VLCPDF_CALL *vlcpdf_PasswordCallback)(void *user_data,
                                                 const char *file_path,
                                                 const char *reason,    // es. "wrong password"
                                                 char *out_password,
                                                 size_t max_len,
                                                 size_t *out_len);

typedef void (VLCPDF_CALL *vlcpdf_FileStartCallback)(void *user_data, const char *file_path);

typedef void (VLCPDF_CALL *vlcpdf_PageStartCallback)(void *user_data, const char *file_path, int32_t page_number);

VLCPDF_API void VLCPDF_CALL vlcpdf_SetPageStartCallback(vlcpdf_Context *ctx, vlcpdf_PageStartCallback cb, void *user_data);
VLCPDF_API void VLCPDF_CALL vlcpdf_SetFileStartCallback(vlcpdf_Context *ctx, vlcpdf_FileStartCallback cb, void *user_data);
VLCPDF_API void VLCPDF_CALL vlcpdf_SetPageTextCallback(vlcpdf_Context *ctx, vlcpdf_PageTextCallback cb, void *user_data);
VLCPDF_API void VLCPDF_CALL vlcpdf_SetWordFoundCallback(vlcpdf_Context *ctx, vlcpdf_WordFoundCallback cb, void *user_data);
VLCPDF_API void VLCPDF_CALL vlcpdf_SetMessageCallback(vlcpdf_Context *ctx, vlcpdf_MessageCallback cb, void *user_data);
VLCPDF_API void VLCPDF_CALL vlcpdf_SetPasswordCallback(vlcpdf_Context *ctx, vlcpdf_PasswordCallback cb, void *user_data);

VLCPDF_API vlcpdf_Status VLCPDF_CALL vlcpdf_SetSearchWords(vlcpdf_Context *ctx, const char *utf8_words);

VLCPDF_API vlcpdf_Status VLCPDF_CALL vlcpdf_SetPageRange(vlcpdf_Context *ctx, int32_t first, int32_t last);

typedef enum vlcpdf_Option
{
	VLCPDF_OPT_SORT_GLYPHS   = 1,   
	VLCPDF_OPT_SHOW_ERRORS   = 2,   
	VLCPDF_OPT_SHOW_WARNINGS = 3,   
	VLCPDF_OPT_MATCH_MODE    = 4,   // How search terms are matched: a vlcpdf_MatchMode value (CLI: --prefix, --suffix, --contains)
	VLCPDF_OPT_FORCE_INT32 = 0x7fffffff
} vlcpdf_Option;

typedef enum vlcpdf_MatchMode
{
	VLCPDF_MATCH_WORD     = 0,   
	VLCPDF_MATCH_PREFIX   = 1,   
	VLCPDF_MATCH_SUFFIX   = 2,   
	VLCPDF_MATCH_CONTAINS = 3,   
	VLCPDF_MATCH_FORCE_INT32 = 0x7fffffff
} vlcpdf_MatchMode;

VLCPDF_API vlcpdf_Status VLCPDF_CALL vlcpdf_SetOptionInt(vlcpdf_Context *ctx, vlcpdf_Option option, int64_t value);

VLCPDF_API vlcpdf_Status VLCPDF_CALL vlcpdf_ProcessFile(vlcpdf_Context *ctx, const char *utf8_path);

VLCPDF_API vlcpdf_Status VLCPDF_CALL vlcpdf_ProcessDirectory(vlcpdf_Context *ctx, const char *utf8_dir, int32_t recursive);

VLCPDF_API void VLCPDF_CALL vlcpdf_GetStats(const vlcpdf_Context *ctx,
                                         int64_t *files_processed,
                                         int64_t *files_with_errors,
                                         int64_t *files_with_warnings);

VLCPDF_API void VLCPDF_CALL vlcpdf_Free(void *ptr);

VLCPDF_END_DECLS

#endif // VLCPDFTOOLS_H 
