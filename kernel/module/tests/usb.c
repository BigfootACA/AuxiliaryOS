/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/module.h>
static int initialize(void){return 0;}
static int finish(void){return 0;}
module_init(initialize);
module_exit(finish);
MODULE_LICENSE("GPL");
MODULE_ALIAS("usb:v*p*d*dc*dsc*dp*icFFisc*ip*in*");
