/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Remaining file operations
 *
 */

#include"fs.h"

bool file_has_flag(file*fo,file_flag flag){
	if(unlikely(!fo))return false;
	return has_bit(fo->flags,flag);
}

int file_remove(file*fo){
	fs_driver*drv;
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_remove))RET(ENOTSUP);
	// removing the folder a filesystem is mounted on would orphan it
	if(unlikely(fo->fs->mount==fo))RET(EBUSY);
	return drv->fs_remove(fo);
}

int file_move(file*fo,file*folder){
	fs_driver*drv;
	if(unlikely(!fo||!folder))RET(EINVAL);
	if(unlikely(folder->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_move))RET(ENOTSUP);
	// a driver can only move within its own filesystem
	if(unlikely(fo->fs!=folder->fs))RET(EXDEV);
	if(unlikely(fo->fs->mount==fo))RET(EBUSY);
	return drv->fs_move(fo,folder);
}

int file_ioctl(file*fo,uint64_t action,uint64_t value){
	fs_driver*drv;
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_ioctl))RET(ENOTSUP);
	return drv->fs_ioctl(fo,action,value);
}

int file_readdir(file*fo,size_t index,char*name,size_t len){
	fs_driver*drv;
	if(unlikely(!fo||!name||len==0))RET(EINVAL);
	if(unlikely(fo->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_readdir))RET(ENOTSUP);
	memset(name,0,len);
	return drv->fs_readdir(fo,index,name,len);
}
