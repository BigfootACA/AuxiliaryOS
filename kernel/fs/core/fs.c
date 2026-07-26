/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem object life cycle
 *
 */

#include"fs.h"

filesystem*filesystem_ref(filesystem*f){
	if(unlikely(!f))return f;
	WARN_ON(f->refcnt<0);
	f->refcnt++;
	return f;
}

void filesystem_unref(filesystem*f){
	file*mount;
	if(unlikely(!f))return;
	if(WARN_ON(f->refcnt<=0))return;
	if(--f->refcnt!=0)return;
	/*
	 * The mount point holds a reference on us and we hold one on it, so
	 * filesystem_umount() has to break the cycle before this can be
	 * reached. Clear it out anyway so an unbalanced refcount does not
	 * leave a dangling pointer behind.
	 */
	mount=f->mount;
	f->mount=NULL,f->drv=NULL,f->userdata=NULL;
	mm_mem_free(f);
	if(mount)file_unref(mount);
}

filesystem*filesystem_new(void){
	filesystem*f;
	if(unlikely(!(f=mm_mem_alloc(sizeof(filesystem)))))EPRET(ENOMEM);
	memset(f,0,sizeof(filesystem));
	filesystem_ref(f);
	return f;
}
