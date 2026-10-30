/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mtd-core.h"

static mtd_file_info*mtd_get_file_info(file*fo){
	if(!fo)return NULL;
	return fo->private;
}

static int mtd_fop_open(file*fo,void*data){
	mtd_info*mtd=data;
	mtd_file_info*info;
	int r;
	if(unlikely(!fo||!mtd))RET(EINVAL);
	if(unlikely(has_bit(fo->flags,FILE_WRITE)&&(minor(fo->rdev)&1)))RET(EACCES);
	if(unlikely(mtd->type==MTD_ABSENT))RET(ENODEV);
	if(unlikely(has_bit(fo->flags,FILE_WRITE)&&!(mtd->flags&MTD_WRITEABLE)))RET(EACCES);
	info=zalloc(sizeof(*info));
	if(unlikely(!info))RET(ENOMEM);
	if(unlikely((r=mtd_get_live(mtd))!=0)){
		free(info);
		return r;
	}
	info->mtd=mtd;
	info->mode=MTD_FILE_MODE_NORMAL;
	fo->private=info;
	return 0;
}

static int mtd_fop_close(file*fo){
	mtd_file_info*info=mtd_get_file_info(fo);
	if(unlikely(!info||!info->mtd))RET(EINVAL);
	fo->private=NULL;
	mtd_put_live(info->mtd);
	free(info);
	return 0;
}

static int mtd_fop_read(file*fo,void*buf,size_t len,size_t*done,off_t*pos){
	mtd_file_info*info=mtd_get_file_info(fo);
	mtd_info*mtd=info?info->mtd:NULL;
	size_t count;
	off_t start=file_io_offset(fo,pos);
	int r;
	if(unlikely(!mtd||!done||start<0))RET(EINVAL);
	*done=0;
	if((uint64_t)start>=mtd->size)return 0;
	count=MIN(len,(size_t)(mtd->size-(uint64_t)start));
	r=mtd_read(mtd,(uint64_t)start,count,done,buf);
	if(*done>count)*done=count;
	if(r==EUCLEAN||r==EBADMSG)r=0;
	if(!r)file_io_advance(fo,pos,*done);
	else *done=0;
	return r;
}

static int mtd_fop_write(
	file*fo,const void*buf,size_t len,size_t*done,off_t*pos
){
	mtd_file_info*info=mtd_get_file_info(fo);
	mtd_info*mtd=info?info->mtd:NULL;
	size_t count;
	off_t start=file_io_offset(fo,pos);
	int r;
	if(unlikely(!mtd||!done||start<0))RET(EINVAL);
	*done=0;
	if((uint64_t)start>=mtd->size)return len?ENOSPC:0;
	count=MIN(len,(size_t)(mtd->size-(uint64_t)start));
	r=mtd_write(mtd,(uint64_t)start,count,done,buf);
	if(*done>count)*done=count;
	if(!r)file_io_advance(fo,pos,*done);
	else *done=0;
	return r;
}

static int mtd_fop_get_size(file*fo,size_t*size){
	mtd_file_info*info=mtd_get_file_info(fo);
	mtd_info*mtd=info?info->mtd:NULL;
	if(unlikely(!mtd||!size))RET(EINVAL);
	if(unlikely(mtd->size>SIZE_MAX))RET(EOVERFLOW);
	*size=(size_t)mtd->size;
	return 0;
}

static int mtd_fop_set_pos(file*fo,off_t pos){
	mtd_file_info*info=mtd_get_file_info(fo);
	mtd_info*mtd=info?info->mtd:NULL;
	if(unlikely(!mtd||pos<0||(uint64_t)pos>mtd->size))RET(EINVAL);
	fo->pos=pos;
	return 0;
}

const file_operations mtd_file_operations={
	.open=mtd_fop_open,
	.close=mtd_fop_close,
	.read=mtd_fop_read,
	.write=mtd_fop_write,
	.ioctl=mtd_file_ioctl,
	.positional_io=true,
	.set_pos=mtd_fop_set_pos,
	.get_size=mtd_fop_get_size,
};
