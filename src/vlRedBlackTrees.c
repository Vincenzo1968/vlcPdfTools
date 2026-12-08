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

#include <stdio.h>
#include <malloc.h>
#include <string.h>

#include <wchar.h>
#include "vlRedBlackTrees.h"

#define VLRBT_ARENA_BLOCK_SIZE (64 * 1024)

static void *vlrbtArenaAlloc(vlRedBlackTree *pTree, size_t size)
{
	size_t aligned = (size + 7u) & ~(size_t)7u;
	vlrbtArenaBlock *blk = pTree->pArenaHead;

	if ( NULL == blk || (blk->used + aligned) > blk->cap )
	{
		size_t cap = (aligned > VLRBT_ARENA_BLOCK_SIZE) ? aligned : VLRBT_ARENA_BLOCK_SIZE;
		vlrbtArenaBlock *newBlk = (vlrbtArenaBlock *)malloc(sizeof(vlrbtArenaBlock) + cap);
		if ( NULL == newBlk )
			return NULL;
		newBlk->next = blk;
		newBlk->used = 0;
		newBlk->cap = cap;
		pTree->pArenaHead = newBlk;
		blk = newBlk;
	}

	void *ptr = blk->data + blk->used;
	blk->used += aligned;
	return ptr;
}

static vlrbtTreeNode *vlrbtNewNodeArena(vlRedBlackTree *pTree, const void* pKey, uint32_t keySize, void* pData, uint32_t dataSize)
{
	size_t nodeSz = (sizeof(vlrbtTreeNode) + 7u) & ~(size_t)7u;
	size_t keySz  = (keySize + 7u) & ~(size_t)7u;
	size_t dataSz = (NULL != pData && dataSize > 0) ? ((dataSize + 7u) & ~(size_t)7u) : 0;
	unsigned char *mem;
	vlrbtTreeNode *r;

	if ( NULL == pKey )
		return NULL;

	mem = (unsigned char *)vlrbtArenaAlloc(pTree, nodeSz + keySz + dataSz);
	if ( NULL == mem )
		return NULL;

	r = (vlrbtTreeNode *)mem;
	r->pKey = mem + nodeSz;
	memcpy(r->pKey, pKey, keySize);
	r->keysize = keySize;

	if ( dataSz > 0 )
	{
		r->pData = mem + nodeSz + keySz;
		memcpy(r->pData, pData, dataSize);
		r->datasize = dataSize;
	}
	else
	{
		r->pData = NULL;
		r->datasize = 0;
	}

	r->color = 'b';
	r->father = NULL;
	r->left = NULL;
	r->right = NULL;

	return r;
}

int vlrbtInit(vlRedBlackTree* pTree, pfnVlRbtCompareFunc CompareFunc, pfnVlRbtOnTraverse OnTraverseFunc)
{
	if ( NULL == pTree )
		return 0;

	pTree->pRoot = NULL;
	pTree->count = 0;
	pTree->pCompareFunc = CompareFunc;
	pTree->pOnTraverseFunc = OnTraverseFunc;
	pTree->pArenaHead = NULL;
	pTree->bHasHeapNodes = 0;

	return 1;
}

int vlrbtSetCompareFunc(vlRedBlackTree* pTree, pfnVlRbtCompareFunc CompareFunc)
{
	pTree->pCompareFunc = CompareFunc;

	return 1;
}

int vlrbtSetOnTraverseFunc(vlRedBlackTree* pTree, pfnVlRbtOnTraverse OnTraverseFunc)
{
	pTree->pOnTraverseFunc = OnTraverseFunc;

	return 1;
}

vlrbtTreeNode *vlrbtNewNode(const void* pKey, uint32_t keySize, void* pData, uint32_t dataSize)
{
	vlrbtTreeNode *r;

	r = (vlrbtTreeNode *) malloc(sizeof(vlrbtTreeNode));

	if( !r )
	{
		//printf("Insufficient memory. \n);
		return NULL;
	}

	if ( NULL == pKey )
		return NULL;

	//r->data = info;
	r->pKey = (void*)malloc(keySize);
	if ( NULL == r->pKey )
	{
		return NULL;
	}
	memcpy(r->pKey, pKey, keySize);
	r->keysize = keySize;

	if ( NULL != pData )
	{
		r->pData = (void*)malloc(dataSize);
		if ( NULL == r->pData )
		{
			free(r->pKey);
			r->pKey = NULL;
			return NULL;
		}
		memcpy(r->pData, pData, dataSize);
		r->datasize = dataSize;
	}
	else
	{
		r->pData = NULL;
		r->datasize = 0;
	}

	r->color = 'b'; // 'b' = Black; 'r' = Red 

	r->father = NULL;
	r->left = NULL;
	r->right = NULL;

	return r;
}

vlrbtTreeNode *vlrbtInsertNode(vlRedBlackTree *pTree, const void* pKey, uint32_t keySize, void* pData, uint32_t dataSize)
{
	vlrbtTreeNode *node = pTree->pRoot;
	vlrbtTreeNode *z = NULL;
	vlrbtTreeNode *y = NULL;
	vlrbtTreeNode *pRadice = NULL;

	z = vlrbtNewNodeArena(pTree, pKey, keySize, pData, dataSize);
	if ( z == NULL )
		return NULL;

	pRadice = node;

	while ( pRadice != NULL )
	{
		y = pRadice;
		//if
		if ( pTree->pCompareFunc(z->pKey, z->keysize, pRadice->pKey, pRadice->keysize) < 0 )
			pRadice = pRadice->left;
		else
			pRadice = pRadice->right;
	}

	z->father = y;
	if ( y == NULL )
	{
		//printf("I insert the root -> %dX1X", key);
		//wprintf(L"I insert the root -> '%lc'\n", ((vlrbtData t*)(pData))->c);

		node = z;
	}
	else
	{
		//if
		if ( pTree->pCompareFunc(z->pKey, z->keysize, y->pKey, y->keysize) < 0 )
		{
			//printf("I insert %d to the left of %d\n", z->data, y->data);
			//wprintf(L"I insert '%lc' to the left of '%lc'\n", ((vlrbtData t*)(pData)))->c, (vlrbtData t*)(y->pData))->c);

			y->left = z;
		}
		else
		{
			//printf("I insert %d to the right of %d\n", z->data, y->data);
			//wprintf(L"I insert '%lc' to the right of '%lc'\n", ((vlrbtData t*)(pData)))->c, (vlrbtData t*)(y->pData))->c);

			y->right = z;
		}
	}

	z->left = NULL;
	z->right = NULL;
	z->color = 'r'; /* Red */

	vlrbtInsertFixup(&node, &z);

	pTree->pRoot = node;

	pTree->count++;

	return node;
}

void vlrbtInsertFixup(vlrbtTreeNode **head, vlrbtTreeNode **z)
{
	vlrbtTreeNode *y = NULL;

	while ( (*z != NULL ) && ((*z)->father != NULL) && ((*z)->father->color == 'r') )
	{
		if ( (*z)->father == (*z)->father->father->left )
		{
			y = (*z)->father->father->right;
			if ( y != NULL && y->color == 'r' )
			{
				(*z)->father->color = 'b';
				y->color = 'b';
				(*z)->father->father->color = 'r';
				*z = (*z)->father->father;
			}
			else
			{
				if ( *z == (*z)->father->right )
				{
					*z = (*z)->father;
					*head = vlrbtTreeRotateLeft(*head, *z);
				}
				(*z)->father->color = 'b';
				(*z)->father->father->color = 'r';
				*head = vlrbtTreeRotateRight(*head, (*z)->father->father);
			}
		}
		else
		{
			y = (*z)->father->father->left;
			if ( y != NULL && y->color == 'r' )
			{
				(*z)->father->color = 'b';
				y->color = 'b';
				(*z)->father->father->color = 'r';
				*z = (*z)->father->father;
			}
			else
			{
				if ( *z == (*z)->father->left )
				{
					*z = (*z)->father;
					*head = vlrbtTreeRotateRight(*head, *z);
				}
				(*z)->father->color = 'b';
				(*z)->father->father->color = 'r';
				*head = vlrbtTreeRotateLeft(*head, (*z)->father->father);
			}
		}
	}

	(*head)->color = 'b';
}

vlrbtTreeNode *vlrbtDeleteNode(vlRedBlackTree *pTree, vlrbtTreeNode *z)
{
	vlrbtTreeNode *root = pTree->pRoot;
	vlrbtTreeNode *y = NULL;
	vlrbtTreeNode *x = NULL;

	if ( root == NULL || z == NULL )
		return root;

	if ( z->left == NULL || z->right == NULL )
		y = z;
	else
		vlrbtTreeSuccessor(z, &y);

	if ( y->left != NULL )
		x = y->left;
	else
		x = y->right;

	if ( NULL != x )
		x->father = y->father;

	if ( y->father == NULL )
	{
		root = x;
	}
	else
	{
		if ( y == y->father->left )
			y->father->left = x;
		else
			y->father->right = x;
	}

	if ( y != z )
	{
		//z->data = y->data;
		if ( z->keysize < y->keysize )
		{
			free(z->pKey);
			z->pKey = NULL;
			z->pKey = (void*)malloc(y->keysize);
			if ( NULL == z->pKey )
				return NULL;
		}
		memcpy(z->pKey, y->pKey, y->keysize);
		z->keysize = y->keysize;

		if ( NULL != y->pData )
		{
			if ( z->datasize < y->datasize )
			{
				free(z->pData);
				z->pData = NULL;
				z->pData = (void*)malloc(y->datasize);
				if ( NULL == z->pData )
				{
					free(z->pKey);
					z->pKey = NULL;
					return NULL;
				}
			}
			memcpy(z->pData, y->pData, y->datasize);
			z->datasize = y->datasize;
		}
		else
		{
			if ( NULL != z->pData )
			{
				free(z->pData);
				z->pData = NULL;
				z->datasize = 0;
			}
		}
	}

	if ( y->color == 'b' )
		vlrbtDeleteFixup(&root, &x);

	free(y);

	pTree->count--;

	return root;
}

void vlrbtDeleteFixup(vlrbtTreeNode **head, vlrbtTreeNode **x)
{
	vlrbtTreeNode *w = NULL;

	while ( (*x != NULL) && (*x != *head && (*x)->color == 'b') )
	{
		if ( *x == (*x)->father->left )
		{
			w = (*x)->father->right;
			if ( w->color == 'r' )
			{
				w->color = 'b';
				(*x)->father->color = 'r';
				*head = vlrbtTreeRotateLeft(*head, (*x)->father);
				w = (*x)->father->right;
			}

			if ( w->left->color == 'b' && w->right->color == 'b' )
			{
				w->color = 'r';
				(*x) = (*x)->father;
			}
			else
			{
				if ( w->right->color == 'b' )
				{
					w->left->color = 'b';
					w->color = 'r';
					*head = vlrbtTreeRotateRight(*head, w);
					w = (*x)->father->right;
				}

				w->color = (*x)->father->color;
				(*x)->father->color = 'b';
				w->right->color = 'b';
				*head = vlrbtTreeRotateLeft(*head, (*x)->father);
				*x = *head;
			}
		}
		else
		{
			w = (*x)->father->left;
			if ( w->color == 'r' )
			{
				w->color = 'b';
				(*x)->father->color = 'r';
				*head = vlrbtTreeRotateRight(*head, (*x)->father);
				w = (*x)->father->left;
			}

			if ( w->right->color == 'b' && w->left->color == 'b' )
			{
				w->color = 'r';
				(*x) = (*x)->father;
			}
			else
			{
				if ( w->left->color == 'b' )
				{
					w->right->color = 'b';
					w->color = 'r';
					*head = vlrbtTreeRotateLeft(*head, w);
					w = (*x)->father->left;
				}

				w->color = (*x)->father->color;
				(*x)->father->color = 'b';
				w->left->color = 'b';
				*head = vlrbtTreeRotateRight(*head, (*x)->father);
				*x = *head;
			}
		}
	}

	if ( (*x) != NULL )
		(*x)->color = 'b';
}

void vlrbtFree(vlRedBlackTree *pTree)
{
	vlrbtArenaBlock *blk;

	if ( NULL == pTree )
		return;

	blk = pTree->pArenaHead;
	while ( NULL != blk )
	{
		vlrbtArenaBlock *next = blk->next;
		free(blk);
		blk = next;
	}

	pTree->pArenaHead = NULL;
	pTree->count = 0;
	pTree->pRoot = NULL;
}

vlrbtTreeNode *vlrbtTreeRotateLeft(vlrbtTreeNode *head, vlrbtTreeNode *node)
{
	vlrbtTreeNode *y;

	if ( head == NULL || node == NULL )
		return head;

	if ( node->right == NULL )
		return head;

	y = node->right;
	node->right = y->left;

	if ( y->left != NULL )
	{
		y->left->father = node;
	}

	y->father = node->father;

	if ( node->father == NULL )
	{
		head = y;
	}
	else
	{
		if ( node == node->father->left )
		{
			node->father->left = y;
		}
		else
		{
			node->father->right = y;
		}
	}

	y->left = node;
	node->father = y;

	return head;
}

vlrbtTreeNode *vlrbtTreeRotateRight(vlrbtTreeNode *head, vlrbtTreeNode *node)
{
	vlrbtTreeNode *y;

	if ( head == NULL || node == NULL )
		return head;

	if ( node->left == NULL )
		return head;

	y = node->left;
	node->left = y->right;

	if ( y->right != NULL )
	{
		y->right->father = node;
	}

	y->father = node->father;

	if ( node->father == NULL )
	{
		head = y;
	}
	else
	{
		if ( node == node->father->right )
		{
			node->father->right = y;
		}
		else
		{
			node->father->left = y;
		}
	}

	y->right = node;
	node->father = y;

	return head;
}

void vlrbtTreeSuccessor(vlrbtTreeNode *current, vlrbtTreeNode **result)
{
	vlrbtTreeNode *nodo = current;

	*result = NULL;

	if ( nodo == NULL )
		return;

	if ( nodo->right != NULL )
	{
		nodo = nodo->right;
		while ( nodo != NULL )
		{
			*result = nodo;
			nodo = nodo->left;
		}
	}
	else
	{
		*result = nodo->father;
		while ( *result != NULL && nodo == (*result)->right )
		{
			nodo = *result;
			*result = (*result)->father;
		}
	}
}

void vlrbtTreePredecessor(vlrbtTreeNode *current, vlrbtTreeNode **result)
{
	vlrbtTreeNode *nodo = current;

	*result = NULL;

	if ( nodo == NULL )
		return;

	if ( nodo->left != NULL )
	{
		nodo = nodo->left;
		while ( nodo != NULL )
		{
			*result = nodo;
			nodo = nodo->right;
		}
	}
	else
	{
		*result = nodo->father;
		while ( *result != NULL && nodo == (*result)->left )
		{
			nodo = *result;
			*result = (*result)->father;
		}
	}
}

void vlrbtTraverseReverseInOrder(vlRedBlackTree *pTree)
{
	vlrbtTreeNode *head = pTree->pRoot;
	vlrbtTreeNode *temp;

	vlrbtTreeNode *stack[VLRBT_MAX_STACK];
	int top;
	top = -1;

	if ( head == NULL )
		return;

	temp = head;

	while ( 1 )
	{
		if ( temp != NULL )
		{
			if ( top < VLRBT_MAX_STACK )
			{
				stack[++top] = temp; // Push 
				temp = temp->right;
			}
			else
			{
				//printf("Error: the stack is full.\n");
				return;
			}
		}
		else
		{
			if ( top >= 0 )
			{
				temp = stack[top--]; // Pop 
				//printf("%d\n", temp->data);
				pTree->pOnTraverseFunc((void*)temp);
				temp = temp->left;
			}
			else
			{
				break;
			}
		}
	}
}

void vlrbtTraverseInOrder(vlRedBlackTree *pTree)
{
	vlrbtTreeNode *head = pTree->pRoot;
	vlrbtTreeNode *temp;

	vlrbtTreeNode *stack[VLRBT_MAX_STACK];
	int top;
	top = -1;

	if ( head == NULL )
		return;

	temp = head;

	while ( 1 )
	{
		if ( temp != NULL )
		{
			if ( top < VLRBT_MAX_STACK )
			{
				stack[++top] = temp; // Push 
				temp = temp->left;
			}
			else
			{
				//printf("Error: the stack is full.\n");
				return;
			}
		}
		else
		{
			if ( top >= 0 )
			{
				temp = stack[top--]; // Pop 
				//printf("%d\n", temp->data);
				pTree->pOnTraverseFunc((void*)temp);
				temp = temp->right;
			}
			else
			{
				break;
			}
		}
	}
}
