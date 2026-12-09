/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "9p-fid-test"
#include"../../fs/9p/9p/p9-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

static int selftest(void){
	p9_super super={0};
	p9_file cloned={0},root={.super=&super,.fid=7,.root=true};
	p9_file_init_mount_clone(&cloned,&super,8);
	if(cloned.super!=&super||cloned.fid!=8||cloned.root||
		!p9_file_owns_fid(&cloned)||p9_file_owns_fid(&root))return EIO;
	if(p9_test_rename_flags(FILE_RENAME_NOREPLACE)!=ENOTSUP||
		p9_test_rename_flags(FILE_RENAME_EXCHANGE)!=EINVAL)return EIO;
	log_debug("9p cloned mount root owns and releases its fid");
	return 0;
}

REGISTER_DRIVER_SELFTEST(p9_fid,"9p-fid","9P mount-root fid ownership",selftest,
	SELFTEST_DEFAULT);
