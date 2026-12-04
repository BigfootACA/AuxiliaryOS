/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<assert.h>
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<linux/blkpg.h>
#include<mtd/mtd-abi.h>
#include<kernel/fs/filesystem.h>
#include<kernel/storage/mtd.h>
#include<kernel/mm/vma.h>
#include<kernel/task/perm.h>
#include<kernel/core/log.h>

#define BLKRRPART _IO(0x12,95)

static bool mtd_node_private(const char *path)
{
	perm_cred cred = {.uid = 1000, .gid = 1000};
	file_perm perm;
	file *node = NULL;
	bool valid;

	if (file_open(NULL, &node, path, FILE_PATH))
		return false;
	valid = file_get_perm(node, &perm) == 0;
	if (valid) {
		valid = perm.uid == 0 && perm.gid == 0 && (perm.mode & 0777) == 0600;
		file_perm_fini(&perm);
	}
	security_subject_capture(NULL, &cred.security);
	valid = valid && file_permission_cred(node, &cred, PERM_READ) == EACCES &&
		file_permission_cred(node, &cred, PERM_WRITE) == EACCES;
	file_unref(node);
	return valid;
}

static int mtd_ioctl_selftest(mtd_info*mtd,const char*path,uint8_t*memory){
	const uintn_t base=0x10000000;
	struct mtd_info_user info;
	struct erase_info_user erase32={.start=0,.length=64};
	struct erase_info_user64 erase64={.start=0,.length=64};
	struct mtd_oob_buf oob={0};
	struct mtd_oob_buf64 oob64={0};
	struct mtd_write_req write_request={0};
	struct mtd_read_req read_request={0};
	struct mtd_ecc_stats stats;
	struct region_info_user region={.regionindex=0};
	struct blkpg_partition partition={.start=64,.length=0};
	struct blkpg_ioctl_arg blkarg={
		.op=BLKPG_ADD_PARTITION,
		.datalen=sizeof(partition),
		.data=(void*)(base+256),
	};
	mtd_info*added;
	int64_t block=0;
	mm_struct*mm=NULL;
	file*ro=NULL,*rw=NULL;
	int count=-1,r=EIO;
	intn_t result=-1;
	off_t pos;
	if(unlikely(!(mm=mm_new())))return ENOMEM;
	if(unlikely(mm_map_area(mm,base,4096,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0))goto out;
	if(unlikely(file_open(NULL,&ro,path,FILE_READ)!=0||!ro))goto out;
	if(unlikely(
		file_ioctl(ro,MEMGETINFO,base,mm,&result)!=0||
		mm_copy_from_user(mm,&info,base,sizeof(info))!=0||
		info.type!=mtd->type||info.flags!=mtd->flags||
		info.size!=mtd->size||info.erasesize!=mtd->erasesize||
		info.writesize!=mtd->writesize||info.oobsize||info.padding
	))goto out;
	if(unlikely(
		file_ioctl(ro,MEMGETREGIONCOUNT,base,mm,&result)!=0||mm_copy_from_user(mm,&count,base,sizeof(count))!=0||count!=0
	))goto out;
	if(unlikely(
		mm_write_user(mm,base,&region,sizeof(region))!=0||file_ioctl(ro,MEMGETREGIONINFO,base,mm,&result)!=EINVAL
	))goto out;
	if(unlikely(
		mm_write_user(mm,base,&block,sizeof(block))!=0||file_ioctl(ro,MEMGETBADBLOCK,base,mm,&result)!=0||result!=0
	))goto out;
	block=256;
	if(unlikely(
		mm_write_user(mm,base,&block,sizeof(block))!=0||file_ioctl(ro,MEMGETBADBLOCK,base,mm,&result)!=EINVAL
	))goto out;
	if(unlikely(
		mm_write_user(mm,base,&erase32,sizeof(erase32))!=0||file_ioctl(ro,MEMERASE,base,mm,&result)!=EPERM
	))goto out;
	if(unlikely(
		file_ioctl(ro,MEMLOCK,base+8192,mm,&result)!=EPERM||
		file_ioctl(ro,MEMSETBADBLOCK,base+8192,mm,&result)!=EPERM||
		mm_write_user(mm,base,&read_request,sizeof(read_request))!=0||
		file_ioctl(ro,MEMREAD,base,mm,&result)!=ENOTSUP||
		file_ioctl(ro,MEMREAD,base+8192,mm,&result)!=EFAULT||
		file_ioctl(ro,MEMGETOOBSEL,base+8192,mm,&result)!=ENOTSUP||
		mm_write_user(mm,base,&erase32,sizeof(erase32))!=0||
		file_ioctl(ro,MEMISLOCKED,base,mm,&result)!=ENOTSUP
	))goto out;
	memset(&stats,0xff,sizeof(stats));
	if(unlikely(
		mm_write_user(mm,base,&stats,sizeof(stats))!=0||
		file_ioctl(ro,ECCGETSTATS,base,mm,&result)!=0||
		mm_copy_from_user(mm,&stats,base,sizeof(stats))!=0||
		stats.corrected||stats.failed||stats.badblocks||stats.bbtblocks||
		file_set_pos(ro,32)!=0||
		file_ioctl(ro,MTDFILEMODE,MTD_FILE_MODE_NORMAL,mm,&result)!=0||
		file_get_pos(ro,&pos)!=0||pos!=0||
		file_ioctl(ro,MTDFILEMODE,MTD_FILE_MODE_RAW,mm,&result)!=ENOTSUP||
		file_ioctl(ro,BLKRRPART,0,mm,&result)!=0
	))goto out;
	strlcpy(partition.devname,"ioctl-part",sizeof(partition.devname));
	if(unlikely(
		mm_write_user(mm,base+256,&partition,sizeof(partition))!=0||
		mm_write_user(mm,base,&blkarg,sizeof(blkarg))!=0||
		file_ioctl(ro,BLKPG,base,mm,&result)!=0||
		!(added=mtd_get_by_name("ioctl-part"))||added->size!=mtd->size-64
	))goto out;
	partition.pno=added->index,blkarg.op=BLKPG_DEL_PARTITION;
	if(unlikely(
		mm_write_user(mm,base+256,&partition,sizeof(partition))!=0||
		mm_write_user(mm,base,&blkarg,sizeof(blkarg))!=0||
		file_ioctl(ro,BLKPG,base,mm,&result)!=0||
		mtd_get_by_name("ioctl-part")
	))goto out;
	blkarg.data=(void*)(base+8192);
	if(unlikely(
		mm_write_user(mm,base,&blkarg,sizeof(blkarg))!=0||file_ioctl(ro,BLKPG,base,mm,&result)!=EFAULT
	))goto out;
	file_unref(ro),ro=NULL;
	if(unlikely(file_open(NULL,&rw,path,FILE_RW)!=0||!rw))goto out;
	memory[0]=0;
	if(unlikely(
		mm_write_user(mm,base,&erase64,sizeof(erase64))!=0||file_ioctl(rw,MEMERASE64,base,mm,&result)!=0||memory[0]!=0xff
	))goto out;
	erase32.start=1;
	block=0;
	if(unlikely(
		mm_write_user(mm,base,&erase32,sizeof(erase32))!=0||
		file_ioctl(rw,MEMERASE,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMLOCK,base,mm,&result)!=ENOTSUP||
		mm_write_user(mm,base,&block,sizeof(block))!=0||
		file_ioctl(rw,MEMSETBADBLOCK,base,mm,&result)!=ENOTSUP||
		mm_write_user(mm,base,&oob,sizeof(oob))!=0||
		file_ioctl(rw,MEMWRITEOOB,base,mm,&result)!=ENOTSUP
	))goto out;
	oob=(struct mtd_oob_buf){.start=0,.length=1,.ptr=(void*)base};
	if(unlikely(
		mm_write_user(mm,base,&oob,sizeof(oob))!=0||
		file_ioctl(rw,MEMREADOOB,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMWRITEOOB,base,mm,&result)!=ENOTSUP
	))goto out;
	oob64=(struct mtd_oob_buf64){.start=0,.length=1,.usr_ptr=base};
	if(unlikely(
		mm_write_user(mm,base,&oob64,sizeof(oob64))!=0||
		file_ioctl(rw,MEMREADOOB64,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMWRITEOOB64,base,mm,&result)!=ENOTSUP
	))goto out;
	oob.ptr=(void*)1;
	if(unlikely(
		mm_write_user(mm,base,&oob,sizeof(oob))!=0||
		file_ioctl(rw,MEMREADOOB,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMWRITEOOB,base,mm,&result)!=ENOTSUP
	))goto out;
	oob64.usr_ptr=1;
	if(unlikely(
		mm_write_user(mm,base,&oob64,sizeof(oob64))!=0||
		file_ioctl(rw,MEMREADOOB64,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMWRITEOOB64,base,mm,&result)!=ENOTSUP
	))goto out;
	oob=(struct mtd_oob_buf){.start=0,.length=UINT32_MAX,.ptr=(void*)base};
	if(unlikely(
		mm_write_user(mm,base,&oob,sizeof(oob))!=0||
		file_ioctl(rw,MEMREADOOB,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMWRITEOOB,base,mm,&result)!=EINVAL
	))goto out;
	oob64=(struct mtd_oob_buf64){.start=0,.length=UINT32_MAX,.usr_ptr=base};
	if(unlikely(
		mm_write_user(mm,base,&oob64,sizeof(oob64))!=0||
		file_ioctl(rw,MEMREADOOB64,base,mm,&result)!=EINVAL||
		file_ioctl(rw,MEMWRITEOOB64,base,mm,&result)!=EINVAL
	))goto out;
	if(unlikely(
		mm_write_user(mm,base,&write_request,sizeof(write_request))!=0||
		file_ioctl(rw,MEMWRITE,base,mm,&result)!=ENOTSUP||
		file_set_pos(rw,(off_t)mtd->size)!=0||
		file_set_pos(rw,(off_t)mtd->size+1)!=EINVAL||
		file_ioctl(rw,MEMGETINFO,base+8192,mm,&result)!=EFAULT||
		file_ioctl(rw,0,base,mm,&result)!=ENOTTY
	))goto out;
	r=0;
	out:
	if(ro)file_unref(ro);
	if(rw)file_unref(rw);
	mm_unref(mm);
	return r;
}

static int mtd_selftest(void){
	static unsigned id;
	uint8_t*memory;
	uint8_t in[4]={0xf0,0x0f,0xaa,0x55},out[4];
	mtd_info*mtd,*part=NULL,*overlap=NULL,*unaligned=NULL;
	file*fo=NULL;
	char*name,*partname,devpath[32],ropath[32];
	size_t done=0;
	bool allocation_failed;
	int r;
	memory=malloc(256);
	mtd=zalloc(sizeof(*mtd));
	name=malloc(32);
	partname=malloc(32);
	allocation_failed=!memory||!mtd||!name||!partname;
	if(unlikely(allocation_failed)){
		free(memory),free(mtd),free(name),free(partname);
		RET(ENOMEM);
	}
	snprintf(name,32,"ram-nor-test-%u",id);
	snprintf(partname,32,"ram-nor-test-%u-ro",id++);
	memset(memory,0xff,256),memset(out,0,sizeof(out));
	if(unlikely((r=mtd_ram_register(mtd,name,memory,256,64))!=0))return r;
	if(unlikely((r=mtd_write(mtd,0,sizeof(in),&done,in))!=0||done!=sizeof(in)))RET(EIO);
	if(unlikely((r=mtd_read(mtd,0,sizeof(out),&done,out))!=0||done!=sizeof(out)||memcmp(in,out,sizeof(in))))RET(EIO);
	out[0]=0xff;
	if(unlikely(mtd_write(mtd,0,1,&done,out)!=EIO))RET(EIO);
	if(unlikely(mtd_erase(mtd,0,64)!=0||memory[0]!=0xff))RET(EIO);
	if(unlikely(mtd_erase(mtd,1,64)!=EINVAL))RET(EIO);
	if(unlikely(mtd_add_partition(mtd,partname,64,64,true,&part)!=0||!part))RET(EIO);
	if(unlikely(mtd_write(part,0,1,&done,in)!=EROFS))RET(EIO);
	if(unlikely(mtd_add_partition(mtd,"overlap",64,64,false,&overlap)!=0||!overlap||(overlap->flags&MTD_WRITEABLE)==0))RET(EIO);
	if(unlikely(mtd_add_partition(mtd,"unaligned",129,63,false,&unaligned)!=0||!unaligned||(unaligned->flags&MTD_WRITEABLE)))RET(EIO);
	if(unlikely(mtd_get_by_name(name)!=mtd||mtd_get_by_index(mtd->index)!=mtd))RET(EIO);
	if(unlikely(mtd_del_partitions(mtd)!=0||mtd_get_by_name(partname)||mtd_get_by_name("overlap")||mtd_get_by_name("unaligned")))RET(EIO);
	part=NULL,overlap=NULL,unaligned=NULL;
	if(unlikely(
		snprintf(devpath,sizeof(devpath),"/dev/mtd%d",mtd->index)<=0||snprintf(ropath,sizeof(ropath),"/dev/mtd%dro",mtd->index)<=0||
		file_open(NULL,&fo,ropath,FILE_RW)!=EACCES||fo||file_open(NULL,&fo,ropath,FILE_READ)!=0||!fo
	))RET(EIO);
	file_unref(fo),fo=NULL;
	if (!mtd_node_private(devpath) || !mtd_node_private(ropath)) {
		log_error("synthetic MTD nodes allow unprivileged access");
		RET(EACCES);
	}
	if(unlikely(mtd_ioctl_selftest(mtd,devpath,memory)!=0))RET(EIO);
	if(unlikely(file_open(NULL,&fo,devpath,FILE_READ)!=0||!fo))RET(EIO);
	if(unlikely(mtd_unregister(mtd)!=EBUSY))RET(EIO);
	file_unref(fo),fo=NULL;
	if(unlikely(
		mtd_unregister(mtd)!=0||mtd_get_by_name(name)||mtd_read(mtd,0,sizeof(out),&done,out)!=ENODEV||
		file_open(NULL,&fo,devpath,FILE_READ)!=ENOENT||file_open(NULL,&fo,ropath,FILE_READ)!=ENOENT
	))RET(EIO);
	free(mtd->priv),free(memory),free(mtd),free(name),free(partname);
	return 0;
}

REGISTER_DRIVER_SELFTEST(mtd,"mtd","MTD self test",mtd_selftest,SELFTEST_DEFAULT);
