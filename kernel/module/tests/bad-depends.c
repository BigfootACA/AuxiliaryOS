/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/module.h>

static int initialize(void){return 0;}

module_init(initialize);
MODULE_DEPENDS("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
MODULE_LICENSE("GPL");
