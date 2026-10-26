/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<kernel/core/module.h>

extern int module_test_value(void);

static int initialize(void){return module_test_value()>0?0:EINVAL;}
static int finish(void){return 0;}

module_init(initialize);
module_exit(finish);
MODULE_LICENSE("Dual MIT/GPL");
