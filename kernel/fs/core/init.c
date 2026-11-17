/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem initialization
 *
 */

#include"fs.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

/*
 * The root starts life as a bare folder with no filesystem behind it, so
 * every lookup below it fails with ENOENT until something is mounted on it.
 * Its name is empty on purpose: file_get_path() builds an absolute path from
 * the leading separator plus each named ancestor.
 */
static file*fs_root=NULL;

void filesystem_init(void){
	fs_driver*drv;
	int r;
	if(unlikely(fs_root))return;
	dcache_init();
	fs_root=file_new();
	PANIC_IF(!fs_root,"cannot initialize filesystem");
	fs_root->type=FILE_FOLDER;
	fs_root->mode=S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH;
	fs_root->flags=FILE_ROX;
	fs_root->fs=filesystem_new();
	PANIC_IF(!fs_root->fs,"cannot initialize root filesystem");
	fs_root->fs->mount_flags=0;
	fs_root->fs->mount=file_ref(fs_root);
	fs_root->name[0]=0;
	FOREACH_INITDATA(INITDATA_FILESYSTEM,l){
		if(unlikely(!(drv=l.data->value)))continue;
		r=fs_driver_register(drv);
		PANIC_IF(r&&r!=EEXIST,"register filesystem %s failed: %s",drv->name,strerror(r));
	}
	log_info("Initialized filesystem");
}

file*filesystem_get_root(void){
	return fs_root;
}
