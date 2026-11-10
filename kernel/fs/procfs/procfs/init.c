/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"

int procfs_init(void){
	file*proc=NULL;
	filesystem*mounted=NULL;
	int r;
	if((r=filesystem_lookup_mount_checked("/proc",&mounted))!=0)return r;
	if(mounted){
		r=mounted->drv==&proc_driver?0:EBUSY;
		filesystem_unref(mounted);
		return r;
	}
	r=file_open(NULL,&proc,"/proc",FILE_READ|FILE_CREATE|FILE_DIR);
	if(unlikely(r!=0))return r;
	r=filesystem_mount_ex(
		proc,"proc","proc",NULL,MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL,NULL
	);
	file_unref(proc);
	return r;
}
