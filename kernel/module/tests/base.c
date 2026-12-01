/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<kernel/core/module.h>
#include<kernel/core/log.h>

extern void module_test_note_init(const char*name);

int module_test_data=17;
const char module_test_ro[]="module";
static bool enabled=true;
static char*label="module";
module_param(module_test_data,int,0444);
module_param(enabled,bool,0444);
module_param(label,charp,0444);

int module_test_value(void){return enabled?module_test_data:0;}
EXPORT_SYMBOL_GPL(module_test_value);
EXPORT_SYMBOL(module_test_data);
EXPORT_SYMBOL(module_test_ro);

static int initialize(void){
	module_test_note_init("module-base");
	log_debug("module dynamic debug selftest site");
	return label&&label[0]=='m'?0:EINVAL;
}
static int finish(void){return 0;}
module_init(initialize);
module_exit(finish);
MODULE_LICENSE("GPL");
MODULE_ALIAS("of:N*T*Cauxiliary,module-test");
