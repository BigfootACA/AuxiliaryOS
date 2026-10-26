/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/module.h>

extern int module_test_value(void);

static int initialize(void){return module_test_value()>0?0:1;}

module_init(initialize);
static const char modinfo[] __attribute__((used,section(".modinfo")))=
	"license=test-only\0license=GPL";
