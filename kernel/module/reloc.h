/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MODULE_RELOC_H
#define _MODULE_RELOC_H
#include<stdint.h>
#include<stddef.h>
extern size_t module_reloc_size(unsigned machine,unsigned type);
extern int module_reloc_apply(unsigned machine,unsigned type,void*place,uint64_t symbol,int64_t addend,uint64_t address);
#endif
