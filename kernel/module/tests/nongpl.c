/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/module.h>
extern int module_test_value(void);
static int initialize(void){return module_test_value();}
static int finish(void){return 0;}
module_init(initialize);
module_exit(finish);
MODULE_DEPENDS("module-base");
MODULE_LICENSE("test-only");
