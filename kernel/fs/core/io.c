/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * File read and write
 *
 */

#include"fs.h"

int file_pread(file*fo,off_t off,void*buff,size_t to_read){
	size_t reads=0;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(to_read==0))return 0;
	CHKRET(file_set_pos(fo,off));
	CHKRET(file_read(fo,buff,to_read,&reads));
	if(unlikely(reads!=to_read))RET(EIO);
	return 0;
}

int file_pwrite(file*fo,off_t off,const void*buff,size_t to_write){
	size_t writes=0;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(to_write==0))return 0;
	CHKRET(file_set_pos(fo,off));
	CHKRET(file_write(fo,buff,to_write,&writes));
	if(unlikely(writes!=to_write))RET(EIO);
	return 0;
}

int file_read(file*fo,void*buff,size_t to_read,size_t*reads){
	int ret;
	/*
	 * The driver's counter always starts at zero. It used to be seeded
	 * from *reads, so a caller that passed an uninitialized variable made
	 * the driver report a bogus count.
	 */
	size_t vreads=0;
	fs_driver*drv;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(reads)*reads=0;
	if(unlikely(to_read==0))return 0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_read))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_READ)))RET(EACCES);
	ret=drv->fs_read(fo,buff,to_read,&vreads);
	if(reads)*reads=vreads;
	return ret;
}

int file_write(file*fo,const void*buff,size_t to_write,size_t*writes){
	int ret;
	size_t vwrites=0;
	fs_driver*drv;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(writes)*writes=0;
	if(unlikely(to_write==0))return 0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_write))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
	ret=drv->fs_write(fo,buff,to_write,&vwrites);
	if(writes)*writes=vwrites;
	return ret;
}
