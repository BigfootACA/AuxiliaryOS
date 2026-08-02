/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<linux/blkpg.h>
#include<mtd/mtd-abi.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>
#include<kernel/devtmpfs.h>
#include<kernel/mtd.h>

#define MTD_CHAR_MAJOR 90
#define BLKRRPART _IO(0x12,95)

struct mtd_file_info{
	mtd_info*mtd;
	enum mtd_file_modes mode;
};

static spinlock mtd_lock=spinlock_initiator;
static mtd_info*mtd_devices;
static int mtd_next_index;

static int mtd_get_live(mtd_info*mtd){
	int r=0;
	spinlock_lock(&mtd_lock);
	if(!mtd->registered||mtd->unregistering)r=ENODEV;
	else mtd->users++;
	spinlock_unlock(&mtd_lock);
	return r;
}

static void mtd_put_live(mtd_info*mtd){
	spinlock_lock(&mtd_lock);
	if(mtd->users)mtd->users--;
	spinlock_unlock(&mtd_lock);
}

static void mtd_unlink_locked(mtd_info*mtd){
	mtd_info**link=&mtd_devices;
	while(*link&&*link!=mtd)link=&(*link)->next;
	if(*link)*link=mtd->next;
	mtd->next=NULL;
}

static bool mtd_range_valid(mtd_info*mtd,uint64_t off,uint64_t len){
	return mtd&&off<=mtd->size&&len<=mtd->size-off;
}

mtd_info*mtd_get_by_index(int index){
	mtd_info*mtd;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&mtd->index!=index;mtd=mtd->next);
	spinlock_unlock(&mtd_lock);
	return mtd;
}

mtd_info*mtd_get_by_name(const char*name){
	mtd_info*mtd=NULL;
	if(unlikely(!name))return NULL;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&strcmp(mtd->name,name);mtd=mtd->next);
	spinlock_unlock(&mtd_lock);
	return mtd;
}

bool mtd_partition_overlaps(mtd_info*parent,uint64_t offset,uint64_t size){
	mtd_info*mtd;
	bool found=false;
	if(unlikely(!parent||!size||offset>UINT64_MAX-size))return true;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd;mtd=mtd->next){
		if(mtd->parent!=parent)continue;
		if(offset<mtd->offset+mtd->size&&mtd->offset<offset+size){
			found=true;
			break;
		}
	}
	spinlock_unlock(&mtd_lock);
	return found;
}

mtd_info*get_mtd_device(mtd_info*mtd,int index){
	if(mtd)return mtd;
	return mtd_get_by_index(index);
}

mtd_info*get_mtd_device_nm(const char*name){
	return mtd_get_by_name(name);
}

int mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!mtd->_read))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,from,len)))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_read(mtd,from,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_write))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,to,len)))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_write(mtd,to,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_erase(mtd_info*mtd,uint64_t addr,uint64_t len){
	mtd_erase_info erase={.addr=addr,.len=len};
	int r;
	if(unlikely(!mtd))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_erase))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,addr,len)))RET(EINVAL);
	if(unlikely(!mtd->erasesize||addr%mtd->erasesize||len%mtd->erasesize))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_erase(mtd,&erase);
	mtd_put_live(mtd);
	return r;
}

static int mtd_fop_open(file*fo,void*data){
	mtd_info*mtd=data;
	struct mtd_file_info*info;
	int r;
	if(unlikely(!fo||!mtd))RET(EINVAL);
	if(unlikely(has_bit(fo->flags,FILE_WRITE)&&(minor(fo->rdev)&1)))RET(EACCES);
	if(unlikely(mtd->type==MTD_ABSENT))RET(ENODEV);
	if(unlikely(has_bit(fo->flags,FILE_WRITE)&&
	   !(mtd->flags&MTD_WRITEABLE)))RET(EACCES);
	if(unlikely(!(info=zalloc(sizeof(*info)))))RET(ENOMEM);
	if(unlikely((r=mtd_get_live(mtd))!=0)){free(info);return r;}
	info->mtd=mtd,info->mode=MTD_FILE_MODE_NORMAL;
	fo->private=info;
	return 0;
}

static int mtd_fop_close(file*fo){
	struct mtd_file_info*info;
	if(unlikely(!fo||!(info=fo->private)||!info->mtd))RET(EINVAL);
	fo->private=NULL;
	mtd_put_live(info->mtd);
	free(info);
	return 0;
}

static int mtd_fop_read(file*fo,void*buf,size_t len,size_t*done){
	struct mtd_file_info*info=fo?fo->private:NULL;
	mtd_info*mtd=info?info->mtd:NULL;
	size_t count;
	int r;
	if(unlikely(!mtd||!done||fo->pos<0))RET(EINVAL);
	*done=0;
	if((uint64_t)fo->pos>=mtd->size)return 0;
	count=MIN(len,(size_t)(mtd->size-(uint64_t)fo->pos));
	r=mtd_read(mtd,(uint64_t)fo->pos,count,done,buf);
	if(*done>count)*done=count;
	if(r==EUCLEAN||r==EBADMSG)r=0;
	if(!r)fo->pos+=(off_t)*done;
	else *done=0;
	return r;
}

static int mtd_fop_write(file*fo,const void*buf,size_t len,size_t*done){
	struct mtd_file_info*info=fo?fo->private:NULL;
	mtd_info*mtd=info?info->mtd:NULL;
	size_t count;
	int r;
	if(unlikely(!mtd||!done||fo->pos<0))RET(EINVAL);
	*done=0;
	if((uint64_t)fo->pos>=mtd->size)return len?ENOSPC:0;
	count=MIN(len,(size_t)(mtd->size-(uint64_t)fo->pos));
	r=mtd_write(mtd,(uint64_t)fo->pos,count,done,buf);
	if(*done>count)*done=count;
	if(!r)fo->pos+=(off_t)*done;
	else *done=0;
	return r;
}

static int mtd_fop_get_size(file*fo,size_t*size){
	struct mtd_file_info*info=fo?fo->private:NULL;
	mtd_info*mtd=info?info->mtd:NULL;
	if(unlikely(!mtd||!size))RET(EINVAL);
	if(unlikely(mtd->size>SIZE_MAX))RET(EOVERFLOW);
	*size=(size_t)mtd->size;
	return 0;
}

static int mtd_fop_set_pos(file*fo,off_t pos){
	struct mtd_file_info*info=fo?fo->private:NULL;
	mtd_info*mtd=info?info->mtd:NULL;
	if(unlikely(!mtd||pos<0||(uint64_t)pos>mtd->size))RET(EINVAL);
	fo->pos=pos;
	return 0;
}

static int mtd_fop_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	struct mtd_file_info*file_info=fo?fo->private:NULL;
	mtd_info*mtd=file_info?file_info->mtd:NULL;
	struct mtd_info_user info;
	struct erase_info_user erase32;
	struct erase_info_user64 erase64;
	struct mtd_oob_buf oob32;
	struct mtd_oob_buf64 oob64;
	struct mtd_write_req write_request;
	struct mtd_read_req read_request;
	struct mtd_ecc_stats stats;
	struct blkpg_ioctl_arg blkarg;
	struct blkpg_partition partition;
	uint64_t partition_size;
	int64_t block;
	uint32_t region;
	int count=0;
	int mode;
	if(unlikely(!mtd||!mm||!result))RET(EINVAL);
	switch(action){
		case MEMGETREGIONCOUNT:case MEMGETREGIONINFO:case MEMGETINFO:
		case MEMREADOOB:case MEMREADOOB64:case MEMREAD:case MEMISLOCKED:
		case MEMGETOOBSEL:case MEMGETBADBLOCK:case OTPSELECT:
		case OTPGETREGIONCOUNT:case OTPGETREGIONINFO:case ECCGETLAYOUT:
		case ECCGETSTATS:case MTDFILEMODE:case BLKPG:case BLKRRPART:
			break;
		case MEMERASE:case MEMERASE64:case MEMLOCK:case MEMUNLOCK:
		case MEMSETBADBLOCK:case MEMWRITEOOB:case MEMWRITEOOB64:
		case MEMWRITE:case OTPLOCK:case OTPERASE:
			if(unlikely(!file_has_flag(fo,FILE_WRITE)))RET(EPERM);
			break;
		default:RET(ENOTTY);
	}
	switch(action){
		case MEMGETINFO:
			info=(struct mtd_info_user){
				.type=mtd->type,.flags=mtd->flags,
				.size=(uint32_t)mtd->size,.erasesize=mtd->erasesize,
				.writesize=mtd->writesize,.oobsize=0,.padding=0,
			};
			return mm_copy_to_user(mm,value,&info,sizeof(info));
		case MEMGETREGIONCOUNT:
			return mm_copy_to_user(mm,value,&count,sizeof(count));
		case MEMGETREGIONINFO:
			if(unlikely(value>UINTN_MAX-
			   offsetof(struct region_info_user,regionindex)))RET(EFAULT);
			if(unlikely(mm_copy_from_user(mm,&region,
			   (uintn_t)value+offsetof(struct region_info_user,regionindex),
			   sizeof(region))!=0))RET(EFAULT);
			/* A zero count denotes one uniform erase size in Linux. */
			(void)region;
			RET(EINVAL);
		case MEMGETBADBLOCK:
			if(unlikely(mm_copy_from_user(mm,&block,value,sizeof(block))!=0))
				RET(EFAULT);
			if(unlikely(block<0||(uint64_t)block>=mtd->size))RET(EINVAL);
			/* NOR/RAM backends have no bad-block concept. */
			*result=0;
			return 0;
		case MEMSETBADBLOCK:
			if(unlikely(mm_copy_from_user(mm,&block,value,sizeof(block))!=0))
				RET(EFAULT);
			RET(ENOTSUP);
		case MEMERASE:
		case MEMERASE64:
			if(action==MEMERASE){
				if(unlikely(mm_copy_from_user(mm,&erase32,value,
				   sizeof(erase32))!=0))RET(EFAULT);
				erase64.start=erase32.start;
				erase64.length=erase32.length;
			}else if(unlikely(mm_copy_from_user(mm,&erase64,value,
			   sizeof(erase64))!=0))RET(EFAULT);
			return mtd_erase(mtd,erase64.start,erase64.length);
		case MEMLOCK:
		case MEMUNLOCK:
		case MEMISLOCKED:
			if(unlikely(mm_copy_from_user(mm,&erase32,value,sizeof(erase32))!=0))
				RET(EFAULT);
			RET(ENOTSUP);
		case MEMWRITEOOB:
		case MEMREADOOB:
			if(unlikely(mm_copy_from_user(mm,&oob32,value,sizeof(oob32))!=0))
				RET(EFAULT);
			RET(ENOTSUP);
		case MEMWRITEOOB64:
		case MEMREADOOB64:
			if(unlikely(mm_copy_from_user(mm,&oob64,value,sizeof(oob64))!=0))
				RET(EFAULT);
			RET(ENOTSUP);
		case MEMWRITE:
			if(unlikely(mm_copy_from_user(mm,&write_request,value,
			   sizeof(write_request))!=0))RET(EFAULT);
			RET(ENOTSUP);
		case MEMREAD:
			if(unlikely(mm_copy_from_user(mm,&read_request,value,
			   sizeof(read_request))!=0))RET(EFAULT);
			RET(ENOTSUP);
		case MEMGETOOBSEL:
		case ECCGETLAYOUT:
			RET(ENOTSUP);
		case ECCGETSTATS:
			memzero(&stats,sizeof(stats));
			return mm_copy_to_user(mm,value,&stats,sizeof(stats));
		case OTPSELECT:
			if(unlikely(mm_copy_from_user(mm,&mode,value,sizeof(mode))!=0))RET(EFAULT);
			file_info->mode=MTD_FILE_MODE_NORMAL,fo->pos=0;
			if(mode==MTD_OTP_OFF)return 0;
			if(mode==MTD_OTP_FACTORY||mode==MTD_OTP_USER)RET(ENOTSUP);
			RET(EINVAL);
		case OTPGETREGIONCOUNT:
		case OTPGETREGIONINFO:
			RET(EINVAL);
		case OTPLOCK:
		case OTPERASE:
			RET(EINVAL);
		case MTDFILEMODE:
			file_info->mode=MTD_FILE_MODE_NORMAL;
			if(value==MTD_FILE_MODE_NORMAL){fo->pos=0;return 0;}
			if(value==MTD_FILE_MODE_OTP_FACTORY||value==MTD_FILE_MODE_OTP_USER){
				fo->pos=0;RET(ENOTSUP);
			}
			if(value==MTD_FILE_MODE_RAW)RET(ENOTSUP);
			fo->pos=0;
			RET(EINVAL);
		case BLKPG:
			if(unlikely(mm_copy_from_user(mm,&blkarg,value,sizeof(blkarg))!=0||
			   !blkarg.data))RET(EFAULT);
			if(unlikely(mm_copy_from_user(mm,&partition,(uintn_t)blkarg.data,
			   sizeof(partition))!=0))RET(EFAULT);
			switch(blkarg.op){
				case BLKPG_ADD_PARTITION:
					if(unlikely(mtd->parent||partition.start<0||partition.length<0))
						RET(EINVAL);
					partition_size=(uint64_t)partition.length;
					if(!partition_size){
						if(unlikely((uint64_t)partition.start>=mtd->size||
						   mtd->size-(uint64_t)partition.start>INT64_MAX))RET(EINVAL);
						partition_size=mtd->size-(uint64_t)partition.start;
					}
					partition.devname[BLKPG_DEVNAMELTH-1]=0;
					return mtd_add_partition(mtd,partition.devname,
						(uint64_t)partition.start,partition_size,
						false,NULL);
				case BLKPG_DEL_PARTITION:
					if(unlikely(partition.pno<0))RET(EINVAL);
					return mtd_del_partition(mtd,partition.pno);
				default:RET(EINVAL);
			}
		case BLKRRPART:return 0;
		default:RET(ENOTTY);
	}
}

static const file_operations mtd_fops={
	.open=mtd_fop_open,
	.close=mtd_fop_close,
	.read=mtd_fop_read,
	.write=mtd_fop_write,
	.ioctl=mtd_fop_ioctl,
	.set_pos=mtd_fop_set_pos,
	.get_size=mtd_fop_get_size,
};

int mtd_register(mtd_info*mtd){
	char devname[32],roname[32];
	mtd_info*cur;
	int index,r;
	mode_t mode;
	if(unlikely(!mtd||!mtd->name||!mtd->name[0]||mtd->size==0))RET(EINVAL);
	if(unlikely(strlen(mtd->name)>=FILE_NAME_MAX))RET(ENAMETOOLONG);
	if(unlikely(!mtd->_read||!mtd->writesize))RET(EINVAL);
	if(unlikely((mtd->flags&MTD_WRITEABLE)&&(!mtd->_write||!mtd->_erase)))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	for(cur=mtd_devices;cur;cur=cur->next)if(!strcmp(cur->name,mtd->name))break;
	if(cur||mtd->registered||mtd->unregistering||mtd->users){
		spinlock_unlock(&mtd_lock);
		RET(cur?EEXIST:EBUSY);
	}
	index=mtd_next_index++;
	mtd->index=index;
	mtd->next=mtd_devices;
	mtd_devices=mtd;
	mtd->registered=true;
	spinlock_unlock(&mtd_lock);
	if(snprintf(devname,sizeof(devname),"mtd%d",index)<=0||
	   snprintf(roname,sizeof(roname),"mtd%dro",index)<=0){r=EINVAL;goto fail;}
	mode=S_IRUSR|S_IRGRP|S_IROTH;
	if(mtd->flags&MTD_WRITEABLE)mode|=S_IWUSR|S_IWGRP;
	if(unlikely((r=devfs_register(devname,FILE_CHAR,
	   makedev(MTD_CHAR_MAJOR,index*2),mode,&mtd_fops,mtd))!=0))goto fail;
	if(unlikely((r=devfs_register(roname,FILE_CHAR,
	   makedev(MTD_CHAR_MAJOR,index*2+1),S_IRUSR|S_IRGRP|S_IROTH,
	   &mtd_fops,mtd))!=0)){
		(void)devfs_unregister(devname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,index*2));
		goto fail;
	}
	return 0;
	fail:
	spinlock_lock(&mtd_lock);
	mtd_unlink_locked(mtd);
	mtd->next=NULL,mtd->registered=false;
	spinlock_unlock(&mtd_lock);
	return r;
}

int mtd_unregister(mtd_info*mtd){
	mtd_info*cur;
	char devname[32],roname[32];
	int r;
	if(unlikely(!mtd))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	if(!mtd->registered||mtd->unregistering)r=ENODEV;
	else if(mtd->users)r=EBUSY;
	else{
		r=0;
		for(cur=mtd_devices;cur;cur=cur->next)
			if(cur->parent==mtd){r=EBUSY;break;}
		if(!r)mtd->unregistering=true;
	}
	spinlock_unlock(&mtd_lock);
	if(unlikely(r))return r;
	if(snprintf(devname,sizeof(devname),"mtd%d",mtd->index)<=0||
	   snprintf(roname,sizeof(roname),"mtd%dro",mtd->index)<=0)r=EINVAL;
	else if((r=devfs_unregister(roname,FILE_CHAR,
	   makedev(MTD_CHAR_MAJOR,mtd->index*2+1)))==0){
		r=devfs_unregister(devname,FILE_CHAR,
			makedev(MTD_CHAR_MAJOR,mtd->index*2));
		if(r)(void)devfs_register(roname,FILE_CHAR,
			makedev(MTD_CHAR_MAJOR,mtd->index*2+1),
			S_IRUSR|S_IRGRP|S_IROTH,&mtd_fops,mtd);
	}
	if(unlikely(r)){
		spinlock_lock(&mtd_lock);
		mtd->unregistering=false;
		spinlock_unlock(&mtd_lock);
		return r;
	}
	spinlock_lock(&mtd_lock);
	mtd_unlink_locked(mtd);
	mtd->next=NULL,mtd->registered=false,mtd->unregistering=false;
	spinlock_unlock(&mtd_lock);
	return 0;
}

int mtd_del_partitions(mtd_info*parent){
	mtd_info*part;
	int r;
	if(unlikely(!parent))RET(EINVAL);
	for(;;){
		spinlock_lock(&mtd_lock);
		for(part=mtd_devices;part&&part->parent!=parent;part=part->next);
		spinlock_unlock(&mtd_lock);
		if(!part)return 0;
		if(unlikely((r=mtd_unregister(part))!=0))return r;
		free((char*)part->name);
		free(part);
	}
}

int mtd_del_partition(mtd_info*parent,int index){
	mtd_info*part;
	int r;
	if(unlikely(!parent||index<0))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	for(part=mtd_devices;part;part=part->next)
		if(part->parent==parent&&part->index==index)break;
	spinlock_unlock(&mtd_lock);
	if(unlikely(!part))RET(EINVAL);
	if(unlikely((r=mtd_unregister(part))!=0))return r;
	free((char*)part->name);
	free(part);
	return 0;
}

int add_mtd_device(mtd_info*mtd){
	return mtd_register(mtd);
}
