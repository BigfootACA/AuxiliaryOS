/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/module.h>

static int duplicate(void){return 0;}
static const module_symbol duplicate_memcpy __attribute__((used,section(".module.exports"))) =
	{"memcpy",&duplicate,false};

module_init(duplicate);
MODULE_LICENSE("GPL");
