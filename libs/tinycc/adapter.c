/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"compat.h"
#define ONE_SOURCE 1
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wundef"
#endif
#include"upstream/tcc.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include<sys/stat.h>
#include<sys/mman.h>

#ifndef SCRIPT_HOST_TEST
static char*tcc_file_key(const char*path,char*buffer){
	struct stat st;
	(void)buffer;
	if(stat(path,&st))return NULL;
	char key[64];
	snprintf(key,sizeof(key),"%llu:%llu",(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);
	return (strdup)(key);
}
#define realpath tcc_file_key
#endif

/* Reuse upstream's page allocation hooks without selecting the PE target. */
#define VirtualAlloc(address,size,allocation,protection) script_exec_alloc(size)
#define VirtualFree(address,size,operation) script_exec_free(address,size)
#define mprotect script_exec_protect
static void tcc_cache_published(void*begin,void*end){ (void)begin;(void)end; }
#define __clear_cache tcc_cache_published
#define tcc_new tcc_native_new
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wundef"
#endif
#include"upstream/libtcc.c"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#undef tcc_new

TCCState*tcc_new(void){
	TCCState*t=tcc_native_new();
	if(t){
		tcc_define_symbol(t,"__SIZE_MAX__","0xffffffffffffffffUL");
		tcc_define_symbol(t,"__UINTPTR_MAX__","0xffffffffffffffffUL");
		tcc_define_symbol(t,"__INTPTR_MAX__","0x7fffffffffffffffL");
		tcc_define_symbol(t,"__PTRDIFF_MAX__","0x7fffffffffffffffL");
	}
	return t;
}
