/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/module.h>

extern void module_test_note_init(const char*name);

static int initialize(void){
	module_test_note_init("module-dependent");
	return 0;
}

static int finish(void){return 0;}

module_init(initialize);
module_exit(finish);
MODULE_DEPENDS("module-base");
MODULE_LICENSE("GPL");
