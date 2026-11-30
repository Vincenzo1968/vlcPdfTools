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

#ifndef	MY_SCOPEHASHTABLE_INCLUDED
#define	MY_SCOPEHASHTABLE_INCLUDED

#ifdef __cplusplus
#  define BEGIN_C_DECLS extern "C" {
#  define END_C_DECLS   }
#else // ! 
#  define BEGIN_C_DECLS
#  define END_C_DECLS
#endif //  

#ifdef _MSC_VER
#define INLINE __forceinline // use   forceinline (VC++ specific) 
#else
#define INLINE inline        // use standard inline 
#endif



#define HT_SIZE 251
// #define HT SIZE 509
// #define HT SIZE 1021
// #define HT SIZE 2039
// #define HT SIZE 4093
// #define HT SIZE 8191
// #define HT SIZE 16381
// #define HT SIZE 32749

//#define SCOPE SIZE 4096
//#define SCOPE SIZE 1024
#define SCOPE_SIZE 128

#include <stdint.h>
#include "vlcpdf_internal.h"


typedef struct tagHashTable* HTptr;

typedef int (*pfnHashFunc)(HTptr p, const void* pKey, uint32_t keysize);

typedef int (*pfnCompareFunc)(const void* pKey1, uint32_t keysize1, const void* pKey2, uint32_t keysize2);

typedef int (*pfnOnTraverse)(const void* pKey, uint32_t keysize, void* pData, uint32_t dataSize, uint32_t bContentAlreadyProcessed);


typedef struct tagHashTableItem
{
	void*    pKey;
	uint32_t keysize;
	void*    pData;
	uint32_t datasize;
	uint32_t bContentAlreadyProcessed;
	struct tagHashTableItem *next;
} HashTableItem_t;

typedef struct tagHashTable
{
	HashTableItem_t** pHashTable;
	uint32_t          htSize;
	pfnHashFunc       HashFunc;
	pfnCompareFunc    CompareFunc;
} HashTable_t;

typedef struct tagScope
{
	int top;
	HashTable_t** stack[SCOPE_SIZE];
} Scope;

BEGIN_C_DECLS

// ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

int htInit(HashTable_t* p, uint32_t htSize,
           pfnHashFunc HashFunc, pfnCompareFunc CompareFunc);

int htSetHashFunc(HashTable_t* p, pfnHashFunc HashFunc);

int htSetCompareFunc(HashTable_t* p, pfnCompareFunc CompareFunc);

int htFind(HashTable_t* p, const void* pKey, uint32_t keysize,
           void* pData, uint32_t* datasize,
           uint32_t* bContentAlreadyProcessed);

int htUpdateData(HashTable_t* p, const void* pKey, uint32_t keysize,
                 const void* pData, uint32_t datasize,
                 uint32_t bContentAlreadyProcessed,
                 int bUpdateOnlyContentState);

int htDeleteKey(HashTable_t* p, const void* pKey, uint32_t keysize);

int htInsert(HashTable_t* p, const void* pKey, uint32_t keysize,
             const void* pData, uint32_t datasize,
             uint32_t bContentAlreadyProcessed);

void htFree(HashTable_t* p);

void htTraverse(HashTable_t* p, pfnOnTraverse OnTraverse);

HashTableItem_t* htNewNode(const void* pKey, uint32_t keysize,
                           const void* pData, uint32_t datasize,
                           uint32_t bContentAlreadyProcessed);

void htFreeList(HashTableItem_t* first);

int StringHashFunc(HashTable_t* p, const void* pKey, uint32_t keysize);

int StringCompareFunc(const void* pKey1, uint32_t keysize1,
                      const void* pKey2, uint32_t keysize2);

// ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

int scopeInit(Scope* pScope);

void scopeFree(Scope* pScope);

int scopePush(Scope* pScope);

int scopePop(Scope* pScope);

int scopeFind(Scope* pScope, void* pKey, uint32_t keysize,
              void* pData, uint32_t* datasize,
              uint32_t* bContentAlreadyProcessed, int bOnlyTop);

int scopeInsert(Scope* pScope, void* pKey, uint32_t keysize,
                void* pData, uint32_t datasize,
                uint32_t bContentAlreadyProcessed);

int scopeUpdateValue(Scope* pScope, const void* pKey, uint32_t keysize,
                     const void* pData, uint32_t datasize,
                     uint32_t bContentAlreadyProcessed,
                     int bUpdateOnlyContentState, int bOnlyTop);

void scopeTraverse(Scope* pScope, pfnOnTraverse OnTraverse, int bOnlyTop);

END_C_DECLS

#endif // MY_SCOPEHASHTABLE_INCLUDED
