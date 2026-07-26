#include"fs.h"

int file_add_pos(file*fo,int64_t pos){
	off_t off=0;
	if(unlikely(!fo))RET(EINVAL);
	CHKRET(file_get_pos(fo,&off));
	off+=pos;
	CHKRET(file_set_pos(fo,off));
	return 0;
}

int file_set_pos(file*fo,off_t pos){
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!fo->fs||!fo->fs->drv))RET(EBADF);
	if(unlikely(!fo->fs->drv->fs_set_pos))RET(ENOTSUP);
	return fo->fs->drv->fs_set_pos(fo,pos);
}

int file_get_pos(file*fo,off_t*pos){
	if(unlikely(!fo||!pos))RET(EINVAL);
	if(unlikely(!fo->fs||!fo->fs->drv))RET(EBADF);
	if(unlikely(!fo->fs->drv->fs_get_pos))RET(ENOTSUP);
	return fo->fs->drv->fs_get_pos(fo,pos);
}

int file_get_size(file*fo,size_t*pos){
	if(unlikely(!fo||!pos))RET(EINVAL);
	if(unlikely(!fo->fs||!fo->fs->drv))RET(EBADF);
	if(unlikely(!fo->fs->drv->fs_get_size))RET(ENOTSUP);
	return fo->fs->drv->fs_get_size(fo,pos);
}
