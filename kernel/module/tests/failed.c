/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<kernel/core/module.h>

extern void module_test_note_exit(void);

static int initialize(void){
	return module_get(THIS_MODULE)?EIO:EINVAL;
}

static int finish(void){
	module_test_note_exit();
	return 0;
}

module_init(initialize);
module_exit(finish);
MODULE_LICENSE("GPL");
