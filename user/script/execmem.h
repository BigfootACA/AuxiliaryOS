/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SCRIPT_EXECMEM_H
#define SCRIPT_EXECMEM_H
#include<stdint.h>
#include<stddef.h>

extern void*script_exec_alloc(size_t size);
extern int script_exec_protect(void*address,size_t size,int protection);
extern void script_exec_free(void*address,size_t size);
#endif
