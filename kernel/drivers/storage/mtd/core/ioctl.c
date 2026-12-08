/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mtd-core.h"

static int mtd_ioctl_check_access(file*fo,uint64_t action){
	switch(action){
		case MEMGETREGIONCOUNT:
		case MEMGETREGIONINFO:
		case MEMGETINFO:
		case MEMREADOOB:
		case MEMREADOOB64:
		case MEMREAD:
		case MEMISLOCKED:
		case MEMGETOOBSEL:
		case MEMGETBADBLOCK:
		case OTPSELECT:
		case OTPGETREGIONCOUNT:
		case OTPGETREGIONINFO:
		case ECCGETLAYOUT:
		case ECCGETSTATS:
		case MTDFILEMODE:
		case BLKPG:
		case BLKRRPART:
			return 0;
		case MEMERASE:
		case MEMERASE64:
		case MEMLOCK:
		case MEMUNLOCK:
		case MEMSETBADBLOCK:
		case MEMWRITEOOB:
		case MEMWRITEOOB64:
		case MEMWRITE:
		case OTPLOCK:
		case OTPERASE:
			if(unlikely(!file_has_flag(fo,FILE_WRITE)))RET(EPERM);
			return 0;
		default:
			RET(ENOTTY);
	}
}

static int mtd_ioctl_oob32(mtd_info*mtd,uint64_t action,uint64_t value,mm_struct*mm){
	struct mtd_oob_buf oob;
	void*buffer=NULL;
	size_t done=0;
	int r;
	if(unlikely(mm_copy_from_user(mm,&oob,value,sizeof(oob))!=0))RET(EFAULT);
	if(unlikely(oob.length>4096))RET(EINVAL);
	if(unlikely(action==MEMREADOOB&&oob.length>mtd->oobsize))RET(EINVAL);
	if(unlikely((action==MEMWRITEOOB&&!mtd->_write_oob)||
		(action==MEMREADOOB&&!mtd->_read_oob)))RET(ENOTSUP);
	if(unlikely(action==MEMWRITEOOB&&(mtd->flags&MTD_WRITEABLE)&&
		oob.length>mtd->oobsize))RET(EINVAL);
	if(unlikely(oob.length&&!oob.ptr))RET(EFAULT);
	if(unlikely(oob.length&&(
		(uintn_t)oob.ptr<VIRT_USER_START||
		(size_t)oob.length>UINTN_MAX-(uintn_t)oob.ptr||
		(uintn_t)oob.ptr+(size_t)oob.length>VIRT_USER_END
	)))RET(EFAULT);
	if(oob.length){
		buffer=malloc(oob.length);
		if(unlikely(!buffer))RET(ENOMEM);
	}
	if(action==MEMWRITEOOB&&oob.length){
		if(unlikely(mm_copy_from_user(mm,buffer,(uintn_t)oob.ptr,oob.length)!=0)){
			free(buffer);
			RET(EFAULT);
		}
	}
	if(action==MEMWRITEOOB)r=mtd_write_oob(mtd,oob.start,0,oob.length,&done,buffer);
	else r=mtd_read_oob(mtd,oob.start,0,oob.length,&done,buffer);
	if(!r&&action==MEMREADOOB&&done&&mm_copy_to_user(mm,(uintn_t)oob.ptr,buffer,done)!=0)r=EFAULT;
	free(buffer);
	return r;
}

static int mtd_ioctl_oob64(mtd_info*mtd,uint64_t action,uint64_t value,mm_struct*mm){
	struct mtd_oob_buf64 oob;
	void*buffer=NULL;
	size_t done=0;
	int r;
	if(unlikely(mm_copy_from_user(mm,&oob,value,sizeof(oob))!=0))RET(EFAULT);
#if WORD_SIZE==4
	if(unlikely(oob.length>SIZE_MAX))RET(EFAULT);
#endif
	if(unlikely(oob.length>4096))RET(EINVAL);
	if(unlikely(action==MEMREADOOB64&&oob.length>mtd->oobsize))RET(EINVAL);
	if(unlikely((action==MEMWRITEOOB64&&!mtd->_write_oob)||
		(action==MEMREADOOB64&&!mtd->_read_oob)))RET(ENOTSUP);
	if(unlikely(action==MEMWRITEOOB64&&(mtd->flags&MTD_WRITEABLE)&&
		oob.length>mtd->oobsize))RET(EINVAL);
	if(unlikely(oob.length&&!oob.usr_ptr))RET(EFAULT);
	if(unlikely(oob.length&&(
		oob.usr_ptr>UINTN_MAX||oob.usr_ptr<VIRT_USER_START||
		oob.length>UINTN_MAX-oob.usr_ptr||
		oob.usr_ptr+oob.length>VIRT_USER_END
	)))RET(EFAULT);
	if(oob.length){
		buffer=malloc((size_t)oob.length);
		if(unlikely(!buffer))RET(ENOMEM);
	}
	if(action==MEMWRITEOOB64&&oob.length){
		if(unlikely(mm_copy_from_user(mm,buffer,oob.usr_ptr,(size_t)oob.length)!=0)){
			free(buffer);
			RET(EFAULT);
		}
	}
	if(action==MEMWRITEOOB64)r=mtd_write_oob(mtd,oob.start,0,(size_t)oob.length,&done,buffer);
	else r=mtd_read_oob(mtd,oob.start,0,(size_t)oob.length,&done,buffer);
	if(!r&&action==MEMREADOOB64&&done&&mm_copy_to_user(mm,oob.usr_ptr,buffer,done)!=0)r=EFAULT;
	free(buffer);
	return r;
}

static int mtd_ioctl_partition(mtd_info*mtd,uint64_t value,mm_struct*mm){
	struct blkpg_ioctl_arg argument;
	struct blkpg_partition partition;
	uint64_t size;
	if(unlikely(mm_copy_from_user(mm,&argument,value,sizeof(argument))!=0||!argument.data))RET(EFAULT);
	if(unlikely(mm_copy_from_user(mm,&partition,(uintn_t)argument.data,sizeof(partition))!=0))RET(EFAULT);
	switch(argument.op){
		case BLKPG_ADD_PARTITION:
			if(unlikely(mtd->parent||partition.start<0||partition.length<0))RET(EINVAL);
			size=(uint64_t)partition.length;
			if(!size){
				if(unlikely((uint64_t)partition.start>=mtd->size||mtd->size-(uint64_t)partition.start>INT64_MAX))RET(EINVAL);
				size=mtd->size-(uint64_t)partition.start;
			}
			partition.devname[BLKPG_DEVNAMELTH-1]=0;
			return mtd_add_partition(mtd,partition.devname,(uint64_t)partition.start,size,false,NULL);
		case BLKPG_DEL_PARTITION:
			if(unlikely(partition.pno<0))RET(EINVAL);
			return mtd_del_partition(mtd,partition.pno);
		default:
			RET(EINVAL);
	}
}

int mtd_file_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	mtd_file_info*file_info=fo?fo->private:NULL;
	mtd_info*mtd=file_info?file_info->mtd:NULL;
	struct mtd_info_user info;
	struct erase_info_user erase32;
	struct erase_info_user64 erase64;
	struct mtd_write_req write_request;
	struct mtd_read_req read_request;
	struct mtd_ecc_stats stats;
	int64_t block;
	uint32_t region;
	int count=0;
	int mode;
	int r;
	if(unlikely(!mtd||!mm||!result))RET(EINVAL);
	CHKRET(mtd_ioctl_check_access(fo,action));
	switch(action){
		case MEMGETINFO:
			info=(struct mtd_info_user){
				.type=mtd->type,
				.flags=mtd->flags,
				.size=(uint32_t)mtd->size,
				.erasesize=mtd->erasesize,
				.writesize=mtd->writesize,
				.oobsize=mtd->oobsize,
				.padding=0,
			};
			return mm_copy_to_user(mm,value,&info,sizeof(info));
		case MEMGETREGIONCOUNT:
			return mm_copy_to_user(mm,value,&count,sizeof(count));
		case MEMGETREGIONINFO:
			if(unlikely(value>UINTN_MAX-offsetof(struct region_info_user,regionindex)))RET(EFAULT);
			if(unlikely(mm_copy_from_user(mm,&region,(uintn_t)value+offsetof(struct region_info_user,regionindex),sizeof(region))!=0))RET(EFAULT);
			(void)region;
			RET(EINVAL);
		case MEMGETBADBLOCK:
			if(unlikely(mm_copy_from_user(mm,&block,value,sizeof(block))!=0))RET(EFAULT);
			if(unlikely(block<0||(uint64_t)block>=mtd->size))RET(EINVAL);
			r=mtd_block_isbad(mtd,(uint64_t)block);
			if(r<0)return r;
			*result=r;
			return 0;
		case MEMSETBADBLOCK:
			if(unlikely(mm_copy_from_user(mm,&block,value,sizeof(block))!=0))RET(EFAULT);
			if(unlikely(block<0||(uint64_t)block>=mtd->size))RET(EINVAL);
			return mtd_block_markbad(mtd,(uint64_t)block);
		case MEMERASE:
		case MEMERASE64:
			if(action==MEMERASE){
				if(unlikely(mm_copy_from_user(mm,&erase32,value,sizeof(erase32))!=0))RET(EFAULT);
				erase64.start=erase32.start;
				erase64.length=erase32.length;
			}else if(unlikely(mm_copy_from_user(mm,&erase64,value,sizeof(erase64))!=0))RET(EFAULT);
			return mtd_erase(mtd,erase64.start,erase64.length);
		case MEMLOCK:
		case MEMUNLOCK:
		case MEMISLOCKED:
			if(unlikely(mm_copy_from_user(mm,&erase32,value,sizeof(erase32))!=0))RET(EFAULT);
			RET(ENOTSUP);
		case MEMWRITEOOB:
		case MEMREADOOB:
			return mtd_ioctl_oob32(mtd,action,value,mm);
		case MEMWRITEOOB64:
		case MEMREADOOB64:
			return mtd_ioctl_oob64(mtd,action,value,mm);
		case MEMWRITE:
			if(unlikely(mm_copy_from_user(mm,&write_request,value,sizeof(write_request))!=0))RET(EFAULT);
			RET(ENOTSUP);
		case MEMREAD:
			if(unlikely(mm_copy_from_user(mm,&read_request,value,sizeof(read_request))!=0))RET(EFAULT);
			RET(ENOTSUP);
		case MEMGETOOBSEL:
		case ECCGETLAYOUT:
			RET(ENOTSUP);
		case ECCGETSTATS:
			stats=(struct mtd_ecc_stats){
				.corrected=mtd->ecc_corrected,
				.failed=mtd->ecc_failed,
				.badblocks=mtd->badblocks,
				.bbtblocks=mtd->bbtblocks,
			};
			return mm_copy_to_user(mm,value,&stats,sizeof(stats));
		case OTPSELECT:
			if(unlikely(mm_copy_from_user(mm,&mode,value,sizeof(mode))!=0))RET(EFAULT);
			file_info->mode=MTD_FILE_MODE_NORMAL;
			fo->pos=0;
			if(mode==MTD_OTP_OFF)return 0;
			if(mode==MTD_OTP_FACTORY||mode==MTD_OTP_USER)RET(ENOTSUP);
			RET(EINVAL);
		case OTPGETREGIONCOUNT:
		case OTPGETREGIONINFO:
		case OTPLOCK:
		case OTPERASE:
			RET(EINVAL);
		case MTDFILEMODE:
			file_info->mode=MTD_FILE_MODE_NORMAL;
			fo->pos=0;
			if(value==MTD_FILE_MODE_NORMAL)return 0;
			if(value==MTD_FILE_MODE_OTP_FACTORY||value==MTD_FILE_MODE_OTP_USER)RET(ENOTSUP);
			if(value==MTD_FILE_MODE_RAW)RET(ENOTSUP);
			RET(EINVAL);
		case BLKPG:
			return mtd_ioctl_partition(mtd,value,mm);
		case BLKRRPART:
			return 0;
		default:
			RET(ENOTTY);
	}
}
