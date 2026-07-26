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
	size_t vreads=0;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(!fo->fs||!fo->fs->drv))RET(EBADF);
	if(unlikely(!fo->fs->drv->fs_read))RET(ENOTSUP);
	if(reads)vreads=*reads;
	int ret=fo->fs->drv->fs_read(fo,buff,to_read,&vreads);
	if(reads)*reads=vreads;
	return ret;
}

int file_write(file*fo,const void*buff,size_t to_write,size_t*writes){
	size_t vwrites=0;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(!fo->fs||!fo->fs->drv))RET(EBADF);
	if(unlikely(!fo->fs->drv->fs_write))RET(ENOTSUP);
	if(writes)vwrites=*writes;
	int ret=fo->fs->drv->fs_write(fo,buff,to_write,&vwrites);
	if(writes)*writes=vwrites;
	return ret;
}

