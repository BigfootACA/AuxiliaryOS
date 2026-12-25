/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT image-backed regression tests
 */

#include"../../../fs/fat/fat.h"
#include<crc.h>
#include<stdio.h>
#include<kernel/fs/dcache.h>
#include<kernel/tests/fs-release.h>
#include"fat-selftest-private.h"

size_t fat_test_passed;
size_t fat_test_failed;

bool fat_test_check(bool ok,const char*what){
	if(ok){
		fat_test_passed++;
		log_debug("pass: %s",what);
		return true;
	}
	fat_test_failed++;
	log_error("FAIL: %s",what);
	return false;
}

static fat_test_sector*fat_test_find_sector(
	fat_test_disk*td,sector_t sector,bool create
){
	fat_test_sector*item;
	for(item=td->sectors;item;item=item->next)
		if(item->sector==sector)return item;
	if(!create||!(item=zalloc(sizeof(*item))))return NULL;
	item->sector=sector,item->next=td->sectors,td->sectors=item;
	return item;
}

static int fat_test_image_io(
	fat_test_disk*td,uint64_t off,void*data,size_t len,bool write
){
	uint8_t*at=data;
	uint64_t bytes;
	size_t inside,chunk;
	sector_t sector;
	fat_test_sector*item;
	if(unlikely(!td||(!data&&len)))RET(EINVAL);
	if(unlikely(td->disk.capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	bytes=td->disk.capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(off>bytes||len>bytes-off))RET(EIO);
	while(len){
		sector=off/BLOCK_SECTOR_SIZE;
		inside=(size_t)(off%BLOCK_SECTOR_SIZE);
		chunk=MIN(len,(size_t)BLOCK_SECTOR_SIZE-inside);
		item=fat_test_find_sector(td,sector,write);
		if(write){
			if(unlikely(!item))RET(ENOMEM);
			memcpy(item->data+inside,at,chunk);
		}else if(item)memcpy(at,item->data+inside,chunk);
		else memzero(at,chunk);
		off+=chunk,at+=chunk,len-=chunk;
	}
	return 0;
}

int fat_test_image_read(fat_test_disk*td,uint64_t off,void*data,size_t len){
	return fat_test_image_io(td,off,data,len,false);
}

int fat_test_image_write(fat_test_disk*td,uint64_t off,const void*data,size_t len){
	return fat_test_image_io(td,off,(void*)data,len,true);
}

static int fat_test_submit(gendisk*disk,bio*b){
	fat_test_disk*td=disk?disk->private:NULL;
	uint64_t off;
	sector_t fail_from;
	size_t i;
	bool partial_error=false;
	int r;
	if(unlikely(!td||!b))RET(EINVAL);
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE))RET(EINVAL);
	if(td->crashed&&b->op==BIO_WRITE)RET(ECANCELED);
	if(b->op==BIO_READ)td->reads++;
	__atomic_add_fetch(&td->submits,1,__ATOMIC_RELAXED);
	if(b->op==BIO_WRITE&&td->fail_write&&b->sector<=td->fail_write_sector&&
		td->fail_write_sector-b->sector<b->bytes/BLOCK_SECTOR_SIZE){
		td->failed_writes++;
		if(td->fail_write_partial_once){
			td->fail_write_partial_once=false;
			partial_error=true;
		}else{
			if(td->fail_write_once)td->fail_write=false;
			RET(EIO);
		}
	}
	if(b->op==BIO_READ&&td->fail_read&&b->sector<=td->fail_read_sector&&
		td->fail_read_sector-b->sector<b->bytes/BLOCK_SECTOR_SIZE)
		RET(td->fail_read_enomem?ENOMEM:EIO);
	fail_from=__atomic_load_n(&td->fail_write_from,__ATOMIC_RELAXED);
	if(b->op==BIO_WRITE&&fail_from!=(sector_t)-1&&b->sector>=fail_from){
		td->failed_writes++;
		if(td->fail_write_once)td->fail_write_from=(sector_t)-1;
		RET(EIO);
	}
	if(unlikely(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	off=b->sector*BLOCK_SECTOR_SIZE;
	for(i=0;i<b->vec_count;i++){
		r=fat_test_image_io(td,off,bio_vec_data(&b->vecs[i]),b->vecs[i].len,b->op==BIO_WRITE);
		if(unlikely(r))return r;
		off+=b->vecs[i].len;
	}
	if(partial_error)RET(EIO);
	if(b->op==BIO_WRITE){
		td->writes++;
			if(
				td->crash_write_sector==b->sector&&
				td->crash_write_count
			){
				if(!--td->crash_write_count){
					td->crash_write_sector=(sector_t)-1;
					td->crashed=true;
					RET(ECANCELED);
				}
			}
		if(td->cancel_write_once){
			td->cancel_write_once=false;
			RET(ECANCELED);
		}
		if(td->crash_after&&td->writes>=td->crash_after){
			td->crashed=true;
			RET(ECANCELED);
		}
	}
	bio_endio(b,0);
	return 0;
}

static int fat_test_flush(gendisk*disk){
	fat_test_disk*td=disk?disk->private:NULL;
	if(unlikely(!td))RET(EINVAL);
	td->flushes++;
	return 0;
}

static const block_device_operations fat_test_disk_ops={
	.submit=fat_test_submit,
	.flush=fat_test_flush,
};

void fat_test_disk_destroy(fat_test_disk*td){
	fat_test_sector*item,*next;
	if(!td)return;
	if(td->closing_fs){
		/* The private medium is going away now, while its backing still exists. */
		spinlock_lock(&td->disk.lifetime_lock);
		td->disk.no_media=true;
		spinlock_unlock(&td->disk.lifetime_lock);
		/* The callers free the disk next, which a volume still using it must not see. */
		if(!selftest_filesystem_release(td->closing_fs))
			panic("fat selftest: %s is still in use",td->disk.name);
		td->closing_fs=NULL;
	}
	for(item=td->sectors;item;item=next){
		next=item->next;
		free(item);
	}
	td->sectors=NULL;
}

static int fat_test_set_image_entry(
	fat_test_disk*td,fat_kind kind,uint16_t reserved,uint32_t spf,
	uint8_t fats,uint32_t cluster,uint32_t value
){
	uint8_t raw[4];
	uint64_t rel,off;
	uint32_t old;
	unsigned copy;
	size_t len;
	int r;
	if(kind==FAT_KIND_12)rel=cluster+cluster/2;
	else if(kind==FAT_KIND_16)rel=(uint64_t)cluster*2;
	else rel=(uint64_t)cluster*4;
	len=kind==FAT_KIND_32?4:2;
	for(copy=0;copy<fats;copy++){
		off=((uint64_t)reserved+(uint64_t)copy*spf)*BLOCK_SECTOR_SIZE+rel;
		if(unlikely((r=fat_test_image_io(td,off,raw,len,false))!=0))RET(r);
		old=len==4?fat_get_le32(raw):fat_get_le16(raw);
		if(kind==FAT_KIND_12){
			if(cluster&1)old=(old&0x000f)|((value&0x0fff)<<4);
			else old=(old&0xf000)|(value&0x0fff);
			fat_put_le16(raw,(uint16_t)old);
		}else if(kind==FAT_KIND_16)fat_put_le16(raw,(uint16_t)value);
		else fat_put_le32(raw,(old&0xf0000000)|(value&0x0fffffff));
		if(unlikely((r=fat_test_image_io(td,off,raw,len,true))!=0))RET(r);
	}
	return 0;
}

int fat_test_image_entry(fat_test_disk*td,fat_kind kind,uint32_t cluster,uint32_t value){
	uint8_t boot[BLOCK_SECTOR_SIZE];
	uint16_t reserved;
	uint32_t spf;
	uint8_t fats;
	if(!td||fat_test_image_io(td,0,boot,sizeof(boot),false))return EIO;
	reserved=fat_get_le16(boot+14),fats=boot[16];
	spf=kind==FAT_KIND_32?fat_get_le32(boot+36):fat_get_le16(boot+22);
	return fat_test_set_image_entry(td,kind,reserved,spf,fats,cluster,value);
}


int fat_test_image_entry_get(
	fat_test_disk*td,fat_kind kind,unsigned copy,uint32_t cluster,
	uint32_t*value
){
	uint8_t boot[BLOCK_SECTOR_SIZE],raw[4]={0};
	uint16_t reserved;
	uint32_t spf;
	uint8_t fats;
	uint64_t rel,off;
	size_t len;
	if(!td||!value||fat_test_image_io(td,0,boot,sizeof(boot),false))return EIO;
	reserved=fat_get_le16(boot+14),fats=boot[16];
	spf=kind==FAT_KIND_32?fat_get_le32(boot+36):fat_get_le16(boot+22);
	if(copy>=fats)RET(EINVAL);
	if(kind==FAT_KIND_12)rel=cluster+cluster/2;
	else if(kind==FAT_KIND_16)rel=(uint64_t)cluster*2;
	else rel=(uint64_t)cluster*4;
	len=kind==FAT_KIND_32?4:2;
	off=((uint64_t)reserved+(uint64_t)copy*spf)*BLOCK_SECTOR_SIZE+rel;
	if(fat_test_image_io(td,off,raw,len,false))return EIO;
	if(kind==FAT_KIND_12){
		uint32_t packed=fat_get_le16(raw);
		*value=(cluster&1)?packed>>4:packed&0x0fff;
	}else if(kind==FAT_KIND_16)*value=fat_get_le16(raw);
	else *value=fat_get_le32(raw)&0x0fffffff;
	return 0;
}

int fat_test_image_entry_set_copy(
	fat_test_disk*td,fat_kind kind,unsigned copy,uint32_t cluster,
	uint32_t value
){
	uint8_t boot[BLOCK_SECTOR_SIZE],raw[4]={0};
	uint16_t reserved;
	uint32_t spf,old;
	uint8_t fats;
	uint64_t rel,off;
	size_t len;
	int r;
	if(!td||fat_test_image_io(td,0,boot,sizeof(boot),false))return EIO;
	reserved=fat_get_le16(boot+14),fats=boot[16];
	spf=kind==FAT_KIND_32?fat_get_le32(boot+36):fat_get_le16(boot+22);
	if(copy>=fats)RET(EINVAL);
	if(kind==FAT_KIND_12)rel=cluster+cluster/2;
	else if(kind==FAT_KIND_16)rel=(uint64_t)cluster*2;
	else rel=(uint64_t)cluster*4;
	len=kind==FAT_KIND_32?4:2;
	off=((uint64_t)reserved+(uint64_t)copy*spf)*BLOCK_SECTOR_SIZE+rel;
	if((r=fat_test_image_io(td,off,raw,len,false))!=0)return r;
	old=len==4?fat_get_le32(raw):fat_get_le16(raw);
	if(kind==FAT_KIND_12){
		if(cluster&1)old=(old&0x000f)|((value&0x0fff)<<4);
		else old=(old&0xf000)|(value&0x0fff);
		fat_put_le16(raw,(uint16_t)old);
	}else if(kind==FAT_KIND_16)fat_put_le16(raw,(uint16_t)value);
	else fat_put_le32(raw,(old&0xf0000000)|(value&0x0fffffff));
	return fat_test_image_io(td,off,raw,len,true);
}

int fat_test_image_fsinfo_get(fat_test_disk*td,uint32_t*value){
	if(!td||!value)RET(EINVAL);
	return fat_test_image_io(td,BLOCK_SECTOR_SIZE+488,value,4,false);
}

int fat_test_image_fsinfo_set(fat_test_disk*td,uint32_t value){
	if(!td)RET(EINVAL);
	return fat_test_image_io(td,BLOCK_SECTOR_SIZE+488,&value,4,true);
}

int fat_test_disk_init_geometry(
	fat_test_disk*td,fat_kind kind,uint32_t total,uint32_t spf,
	uint16_t reserved,uint16_t root_entries,uint8_t fats
){
	uint8_t boot[BLOCK_SECTOR_SIZE],info[BLOCK_SECTOR_SIZE];
	int r;
	if(unlikely(!td))RET(EINVAL);
	memzero(td,sizeof(*td));
	td->fail_write_sector=(sector_t)-1;
	td->fail_read_sector=(sector_t)-1;
	td->fail_write_from=(sector_t)-1;
	td->crash_write_sector=(sector_t)-1;
	blk_queue_init(&td->queue);
	spinlock_init(&td->disk.claim_lock);
	spinlock_init(&td->disk.lifetime_lock);
	snprintf(td->disk.name,sizeof(td->disk.name),"fat%u-selftest",(unsigned)kind);
	td->disk.capacity=total;
	/* This fixture is already a kernel-owned volatile media copy. */
	td->disk.private_copy=true;
	td->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	td->disk.write_caching=true;
	td->disk.queue=&td->queue,td->disk.ops=&fat_test_disk_ops;
	td->disk.private=td;
	td->disk.registered=true;
	memzero(boot,sizeof(boot));
	boot[0]=0xeb,boot[1]=0x3c,boot[2]=0x90;
	memcpy(boot+3,"KERNEL  ",8);
	fat_put_le16(boot+11,BLOCK_SECTOR_SIZE);
	boot[13]=1;
	fat_put_le16(boot+14,reserved);
	boot[16]=fats;
	fat_put_le16(boot+17,root_entries);
	if(total<=UINT16_MAX)fat_put_le16(boot+19,(uint16_t)total);
	else fat_put_le32(boot+32,total);
	boot[21]=0xf8;
	if(kind!=FAT_KIND_32)fat_put_le16(boot+22,(uint16_t)spf);
	else{
		fat_put_le32(boot+36,spf);
		fat_put_le16(boot+40,0);
		fat_put_le32(boot+44,2);
		fat_put_le16(boot+48,1);
		fat_put_le16(boot+50,6);
		boot[64]=0x80,boot[65]=0,boot[66]=0x29;
		memcpy(boot+71,"FAT32TEST  ",11);
		memcpy(boot+82,"FAT32   ",8);
	}
	if(kind!=FAT_KIND_32){
		boot[36]=0x80,boot[37]=0,boot[38]=0x29;
		memcpy(boot+43,"FAT12TEST  ",11);
		memcpy(boot+54,kind==FAT_KIND_12?"FAT12   ":"FAT16   ",8);
	}
	boot[510]=0x55,boot[511]=0xaa;
	if(unlikely((r=fat_test_image_io(td,0,boot,sizeof(boot),true))!=0))RET(r);
	if(kind==FAT_KIND_32){
		if(unlikely((r=fat_test_image_io(
			td,6U*BLOCK_SECTOR_SIZE,boot,sizeof(boot),true
		))!=0))RET(r);
		memzero(info,sizeof(info));
		fat_put_le32(info,0x41615252);
		fat_put_le32(info+484,0x61417272);
		fat_put_le32(info+488,0xffffffff);
		fat_put_le32(info+492,3);
		fat_put_le32(info+508,0xaa550000);
		if(unlikely((r=fat_test_image_io(
			td,BLOCK_SECTOR_SIZE,info,sizeof(info),true
		))!=0))RET(r);
		if(unlikely((r=fat_test_image_io(
			td,7U*BLOCK_SECTOR_SIZE,info,sizeof(info),true
		))!=0))RET(r);
	}
	if(kind==FAT_KIND_12){
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,0,0x0ff8
		))!=0))RET(r);
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,1,0x0fff
		))!=0))RET(r);
	}else if(kind==FAT_KIND_16){
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,0,0xfff8
		))!=0))RET(r);
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,1,0xffff
		))!=0))RET(r);
	}else{
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,0,0x0ffffff8
		))!=0))RET(r);
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,1,0x0fffffff
		))!=0))RET(r);
		if(unlikely((r=fat_test_set_image_entry(
			td,kind,reserved,spf,fats,2,0x0fffffff
		))!=0))RET(r);
	}
	return 0;
}

int fat_test_disk_init(fat_test_disk*td,fat_kind kind){
	switch(kind){
		case FAT_KIND_12:
			return fat_test_disk_init_geometry(
				td,kind,1024,3,1,32,2
			);
		case FAT_KIND_16:
			return fat_test_disk_init_geometry(
				td,kind,8192,32,1,512,2
			);
		case FAT_KIND_32:
			/* 65,528 data clusters: just over the FAT32 threshold. */
			return fat_test_disk_init_geometry(
				td,kind,66600,520,32,0,2
			);
		default:RET(EINVAL);
	}
}

/* Wrap the sparse FAT fixture in a GPT with one logfs partition. */
int fat_test_disk_logfs(fat_test_disk*td){
	const uint32_t first=34,entries_bytes=128U*128U;
	uint8_t sector[BLOCK_SECTOR_SIZE]={0},*entries;
	uint32_t last,backup,entries_crc;
	int r=fat_test_disk_init(td,FAT_KIND_16);
	if(r)return r;
	for(fat_test_sector*item=td->sectors;item;item=item->next)item->sector+=first;
	last=first+td->disk.capacity-1;
	backup=last+33;
	td->disk.capacity=backup+1;
	td->disk.registered=false;
	strlcpy(td->disk.name,"klog-test",sizeof(td->disk.name));
	td->disk.dev=makedev(244,0);
	if(!(entries=zalloc(entries_bytes)))return ENOMEM;
	/* Microsoft Basic Data type and a fixture-local partition GUID. */
	static const uint8_t type[]={0xa2,0xa0,0xd0,0xeb,0xe5,0xb9,0x33,0x44,
		0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7};
	memcpy(entries,type,sizeof(type));
	entries[16]=1;
	fat_put_le32(entries+32,first);
	fat_put_le32(entries+40,last);
	for(unsigned i=0;i<5;i++)entries[56+2*i]="logfs"[i];
	entries_crc=crc32(entries,entries_bytes);
	r=fat_test_image_io(td,2U*BLOCK_SECTOR_SIZE,entries,BLOCK_SECTOR_SIZE,true);
	if(!r)r=fat_test_image_io(td,(uint64_t)(last+1)*BLOCK_SECTOR_SIZE,entries,BLOCK_SECTOR_SIZE,true);
	free(entries);
	if(r)return r;
	sector[446+4]=0xee;
	fat_put_le32(sector+446+8,1);
	fat_put_le32(sector+446+12,backup);
	sector[510]=0x55,sector[511]=0xaa;
	if((r=fat_test_image_io(td,0,sector,sizeof(sector),true))!=0)return r;
	memzero(sector,sizeof(sector));
	memcpy(sector,"EFI PART",8);
	fat_put_le32(sector+8,0x00010000);
	fat_put_le32(sector+12,92);
	fat_put_le32(sector+40,first);
	fat_put_le32(sector+48,last);
	sector[56]=2;
	fat_put_le32(sector+80,128);
	fat_put_le32(sector+84,128);
	fat_put_le32(sector+88,entries_crc);
	for(unsigned copy=0;copy<2;copy++){
		uint32_t current=copy?backup:1;
		fat_put_le32(sector+24,current);
		fat_put_le32(sector+32,copy?1:backup);
		fat_put_le32(sector+72,copy?last+1:2);
		fat_put_le32(sector+16,0);
		fat_put_le32(sector+16,crc32(sector,92));
		if((r=fat_test_image_io(td,(uint64_t)current*BLOCK_SECTOR_SIZE,sector,sizeof(sector),true))!=0)return r;
	}
	return 0;
}

static void fat_test_mount_cleanup(fat_test_mount*mount){
	if(!mount)return;
	if(mount->root)file_unref(mount->root),mount->root=NULL;
	/* Nothing was mounted, so nothing can be written back and the release is immediate. */
	if(mount->fs){
		if(!selftest_filesystem_release(mount->fs))panic("fat selftest: a volume which did not mount is in use");
		mount->fs=NULL;
	}
}

static int fat_test_mount_backing(
	gendisk*disk,fat_test_mount*mount,uint64_t flags,const char*options
){
	int r;
	if(unlikely(!disk||!mount))RET(EINVAL);
	memzero(mount,sizeof(*mount));
	if(unlikely(!(mount->fs=filesystem_new())))RET(ENOMEM);
	mount->fs->drv=&fat_driver,mount->fs->source=disk;
	mount->fs->request_flags=flags;
	mount->fs->mount_flags=flags;
	strlcpy(mount->fs->name,disk->name,sizeof(mount->fs->name));
	if(options)
		strlcpy(mount->fs->mount_options,options,sizeof(mount->fs->mount_options));
	if(unlikely(!(mount->root=file_new()))){
		fat_test_mount_cleanup(mount);
		RET(ENOMEM);
	}
	mount->root->fs=filesystem_ref(mount->fs);
	mount->root->type=FILE_FOLDER,mount->root->flags=FILE_RW;
	if(unlikely((r=fat_super_mount(mount->fs,mount->root))!=0)){
		fat_test_mount_cleanup(mount);
		return r;
	}
	return 0;
}

static int fat_test_mount_open_internal(
	fat_test_disk*td,fat_test_mount*mount,uint64_t flags,const char*options
){
	if(unlikely(!td))RET(EINVAL);
	return fat_test_mount_backing(&td->disk,mount,flags,options);
}

int fat_test_mount_disk(gendisk*disk,fat_test_mount*mount,uint64_t flags){
	return fat_test_mount_backing(disk,mount,flags,NULL);
}

int fat_test_mount_open_flags(fat_test_disk*td,fat_test_mount*mount,uint64_t flags){
	return fat_test_mount_open_internal(td,mount,flags,NULL);
}

int fat_test_mount_open_options(
	fat_test_disk*td,fat_test_mount*mount,const char*options
){
	return fat_test_mount_open_internal(td,mount,0,options);
}

int fat_test_mount_open(fat_test_disk*td,fat_test_mount*mount){
	return fat_test_mount_open_options(td,mount,NULL);
}

int fat_test_mount_close(fat_test_mount*mount){
	int r=0,close_r;
	fat_super*sb;
	bool poisoned;
	if(unlikely(!mount||!mount->fs))RET(EINVAL);
	sb=mount->fs->userdata;
	poisoned=sb&&(sb->crashed||sb->failed);
	if(mount->fs->userdata)
		r=writeback_global_sync_scope(mount->fs);
	if(poisoned)r=0;
	if(mount->root)file_unref(mount->root),mount->root=NULL;
	if(mount->fs->userdata){
		dcache_invalidate(mount->fs);
		if((close_r=fat_super_umount(mount->fs))&&!r)r=close_r;
	}
	if(r&&mount->fs->userdata){
		fat_test_disk*td=container_of((gendisk*)mount->fs->source,fat_test_disk,disk);
		/* A failed writable mount still has the exclusive claim on this disk. */
		td->closing_fs=mount->fs;
	}else if(!selftest_filesystem_release(mount->fs)&&!r)r=EBUSY;
	mount->fs=NULL;
	return r;
}

int fat_test_create(file*root,const char*name,file**out){
	return file_create(root,out,name,FILE_RW,S_IRUSR|S_IWUSR);
}

uint8_t fat_test_pattern(size_t i){
	return (uint8_t)(i*37U+11U);
}

bool fat_test_is_zero(const uint8_t*data,size_t len){
	size_t i;
	for(i=0;i<len;i++)if(data[i])return false;
	return true;
}

int fat_test_fat12_entries(fat_test_mount*mount){
	fat_super*sb=mount->fs->userdata;
	uint8_t first[2],second[2];
	uint32_t value;
	uint64_t off;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(unlikely((r=fat_entry_set(sb,4,0x123))!=0))RET(r);
	if(unlikely((r=fat_entry_set(sb,5,0xabc))!=0))RET(r);
	fat_test_check(fat_entry_get(sb,4,&value)==0&&value==0x123,"FAT12 even entry preserves its value");
	fat_test_check(fat_entry_get(sb,5,&value)==0&&value==0xabc,"FAT12 odd entry preserves the neighbouring nibble");
	/* Entry 341 starts at byte 511 and its packed value crosses a sector. */
	if(unlikely((r=fat_entry_set(sb,340,0x456))!=0))RET(r);
	if(unlikely((r=fat_entry_set(sb,341,0x789))!=0))RET(r);
	fat_test_check(fat_entry_get(sb,340,&value)==0&&value==0x456,"FAT12 cross-sector write preserves the even neighbour");
	fat_test_check(fat_entry_get(sb,341,&value)==0&&value==0x789,"FAT12 packed entry crosses a block boundary");
	off=(uint64_t)sb->first_fat_sector*sb->bytes_per_sector+511;
	uint64_t reads=sb->disk->read_ops,writes=sb->disk->write_ops;
	fat_test_check(!fat_entry_get(sb,341,&value)&&value==0x789&&sb->disk->read_ops==reads,
		"a repeated packed FAT entry read performs no device I/O");
	for(unsigned i=0;i<32;i++){
		if((r=fat_entry_set(sb,341,i)))return r;
	}
	if((r=fat_entry_set(sb,341,0x789)))return r;
	if((r=fat_flush_media(sb)))return r;
	fat_test_check(sb->disk->write_ops-writes<=8,
		"one sync coalesces repeated updates to both packed FAT mirrors");
	if(unlikely((r=fat_test_image_io(
		(fat_test_disk*)sb->disk->private,off,first,sizeof(first),false
	))!=0))RET(r);
	off+=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	if(unlikely((r=fat_test_image_io(
		(fat_test_disk*)sb->disk->private,off,second,sizeof(second),false
	))!=0))RET(r);
	fat_test_check(!memcmp(first,second,sizeof(first)),"FAT12 boundary update is mirrored to the second FAT");
	return 0;
}

int fat_test_cross_cluster(file*root){
	file*fo=NULL;
	uint8_t*input=NULL,*output=NULL;
	size_t i,done=0,size=0;
	int r=0;
	if(unlikely(!(input=malloc(1300))||!(output=malloc(1300)))){
		r=ENOMEM;
		goto out;
	}
	for(i=0;i<1300;i++)input[i]=fat_test_pattern(i);
	if(unlikely((r=fat_test_create(root,"cross.bin",&fo))!=0))goto out;
	fat_test_check(file_write(fo,input,1300,&done)==0&&done==1300,"write a file across three clusters");
	fat_test_check(file_get_size(fo,&size)==0&&size==1300,"cross-cluster write publishes the file size");
	fat_test_check(file_set_pos(fo,0)==0,"seek across-cluster file to its start");
	fat_test_check(file_read(fo,output,1300,&done)==0&&done==1300&&!memcmp(input,output,1300),"read a file across three clusters");
	fat_test_check(file_truncate(fo,600)==0&&file_get_size(fo,&size)==0&&size==600,"truncate releases the tail clusters");
	fat_test_check(file_truncate(fo,900)==0&&file_get_size(fo,&size)==0&&size==900,"truncate grows a file with zeroes");
	memset(output,0xa5,300);
	fat_test_check(file_pread(fo,600,output,300)==0&&fat_test_is_zero(output,300),"truncate growth zero-fills the new range");
out:
	if(fo)file_unref(fo);
	if(input)free(input);
	if(output)free(output);
	return r;
}

int fat_test_sparse(file*root){
	static const uint8_t tail[]={0xde,0xad,0xbe,0xef,0x5a};
	const size_t offset=2*BLOCK_SECTOR_SIZE+17;
	file*fo=NULL;
	uint8_t*data=NULL;
	size_t size=0,done=0;
	int r=0;
	if(unlikely((r=fat_test_create(root,"sparse.bin",&fo))!=0))goto out;
	fat_test_check(file_pwrite(fo,(off_t)offset,tail,sizeof(tail))==0,"write beyond EOF creates a sparse-style gap");
	fat_test_check(file_get_size(fo,&size)==0&&size==offset+sizeof(tail),"sparse-style write publishes its final size");
	if(unlikely(!(data=malloc(size)))){
		r=ENOMEM;
		goto out;
	}
	if(unlikely((r=file_set_pos(fo,0))!=0))goto out;
	fat_test_check(file_read(fo,data,size,&done)==0&&done==size,"read the sparse-style file");
	fat_test_check(fat_test_is_zero(data,offset),"the hole before a sparse-style write reads as zero");
	fat_test_check(!memcmp(data+offset,tail,sizeof(tail)),"the sparse-style tail survives zero filling");
out:
	if(data)free(data);
	if(fo)file_unref(fo);
	return r;
}

int fat_test_lfn(file*root){
	static const char name[]="A long VFAT filename spanning several slots.txt";
	static const char payload[]="long-name-data";
	file*fo=NULL,*again=NULL;
	char listed[FILE_NAME_MAX];
	uint64_t ino=0;
	size_t i,done=0;
	bool found=false;
	int r=0;
	if(unlikely((r=fat_test_create(root,name,&fo))!=0))goto out;
	fat_test_check(file_write(fo,payload,sizeof(payload),&done)==0&&done==sizeof(payload),"write a multi-slot VFAT long name");
	file_unref(fo),fo=NULL;
	fat_test_check(file_lookup(root,&again,name,FILE_READ)==0,"look up a multi-slot VFAT long name");
	if(again)ino=again->ino,file_unref(again),again=NULL;
	fat_test_check(
		ino&&file_lookup(root,&again,name,FILE_READ)==0&&again->ino==ino,
		"FAT inode remains stable after the final handle is closed"
	);
	if(again)file_unref(again),again=NULL;
	size_t pos=0;
	for(i=0;i<32;i++){
		if(file_readdir(root,&pos,listed,sizeof(listed))!=0)break;
		if(!strcmp(listed,name)){
			found=true;
			break;
		}
	}
	fat_test_check(found,"readdir reconstructs a multi-slot VFAT long name");
out:
	if(again)file_unref(again);
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_alias_expect(
	file*dir,const char*name,const char*short_name,
	bool need_lfn,const char*what
){
	file*fo=NULL;
	fat_node*node;
	bool ok;
	int r=file_create(dir,&fo,name,FILE_RW,0600);
	if(r)return r;
	node=fat_file_node(fo);
	ok=node&&!memcmp(node->short_name,short_name,11)&&
		(need_lfn?node->lfn_count>0:node->lfn_count==0);
	if(!fat_test_check(ok,what))r=EIO;
	file_unref(fo);
	if(r)return r;
	fo=NULL;
	r=file_lookup(dir,&fo,name,FILE_READ);
	if(!r)file_unref(fo);
	return r;
}

static int fat_test_rename_cycle(
	file*dir,const char*first,const char*second,const char*what
){
	file*fo=NULL;
	fat_dirent de;
	fat_node*node;
	uint8_t payload[128];
	size_t done=0,owners=0;
	uint32_t start=0;
	int r;
	for(size_t i=0;i<sizeof(payload);i++)payload[i]=(uint8_t)(i*31U+9U);
	r=file_create(dir,&fo,first,FILE_RW,0600);
	if(!r)r=file_write(fo,payload,sizeof(payload),&done);
	if(!r&&done!=sizeof(payload))r=EIO;
	if(!r){
		node=fat_file_node(fo);
		start=node?node->start:0;
		if(!start)r=EIO;
	}
	if(!r)r=file_rename(fo,dir,second);
	if(!r&&(
		strcmp(fo->name,second)||
		fat_dir_find(fat_file_node(dir),second,&de)!=0||
		strcmp(de.name,second)
	))r=EIO;
	if(r){
		fat_test_check(false,what);
		goto out;
	}
	for(size_t i=0;;i++){
		int nr=fat_dir_nth(fat_file_node(dir),i,&de);
		if(nr==ENOENT)break;
		if(nr){r=nr;goto out;}
		if(de.start==start)owners++;
	}
	if(!fat_test_check(owners==1,"case-only rename keeps one owner")){
		r=EIO;
		goto out;
	}
	r=file_rename(fo,dir,first);
	if(!r&&(
		strcmp(fo->name,first)||
		fat_dir_find(fat_file_node(dir),first,&de)!=0||
		strcmp(de.name,first)
	))r=EIO;
	if(r){
		fat_test_check(false,what);
		goto out;
	}
	r=0;
out:
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_write_named(
	file*dir,const char*name,const char*data,file**out
){
	file*fo=NULL;
	size_t done=0,len=strlen(data);
	int r=file_create(dir,&fo,name,FILE_RW,0600);
	if(!r)r=file_write(fo,data,len,&done);
	if(!r&&done!=len)r=EIO;
	if(r){
		if(fo)file_unref(fo);
		return r;
	}
	*out=fo;
	return 0;
}

static int fat_test_read_named(
	file*dir,const char*name,char*data,size_t capacity
){
	file*fo=NULL;
	size_t done=0;
	int r=file_lookup(dir,&fo,name,FILE_READ);
	if(!r)r=file_read(fo,data,capacity-1,&done);
	if(!r){
		if(done>=capacity)r=EIO;
		else data[done]=0;
	}
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_rename_replace(file*dir){
	static const char source_data[]="source payload";
	static const char victim_data[]="victim payload";
	static const char cross_data[]="cross-directory payload";
	file*src=NULL,*victim=NULL,*first=NULL,*second=NULL,*other=NULL;
	file*keep=NULL,*nope=NULL,*suba=NULL,*subb=NULL;
	fat_dirent de;
	uint8_t victim_short[11],dotdot[2][32];
	char data[64];
	size_t done=0,owners=0;
	uint32_t src_start=0;
	uint64_t src_ino=0,first_ino=0,second_ino=0;
	int r=0;
	if((r=fat_test_write_named(
		dir,"SRC.TXT",source_data,&src
	)))goto out;
	if((r=fat_test_write_named(
		dir,"DST.TXT",victim_data,&victim
	)))goto out;
	src_start=fat_file_node(src)->start;
	src_ino=src->ino;
	if(!fat_test_check(
		file_rename(src,dir,"DST.TXT")==0,
		"rename replaces an existing 8.3 destination"
	)){r=EIO;goto out;}
	if(!fat_test_check(
		file_lookup(dir,&other,"SRC.TXT",FILE_READ)==ENOENT&&
		fat_test_read_named(dir,"DST.TXT",data,sizeof(data))==0&&
		!strcmp(data,source_data)&&
		fat_file_node(src)->start==src_start&&
		src->ino==src_ino,
		"replacement keeps the source data and inode at the destination"
	)){r=EIO;goto out;}
	if(other)file_unref(other),other=NULL;
	if(victim)file_unref(victim),victim=NULL;
	file_unref(src),src=NULL;
	if((r=fat_test_write_named(
		dir,"src-low.txt","lower source",&src
	)))goto out;
	if((r=fat_test_write_named(
		dir,"dst-low.txt","lower victim",&victim
	)))goto out;
	memcpy(victim_short,fat_file_node(victim)->short_name,11);
	if(!fat_test_check(
		file_rename(src,dir,"dst-low.txt")==0&&
		file_lookup(dir,&other,"src-low.txt",FILE_READ)==ENOENT&&
		fat_test_read_named(
			dir,"dst-low.txt",data,sizeof(data)
		)==0&&!strcmp(data,"lower source")&&
		!memcmp(fat_file_node(src)->short_name,victim_short,11),
		"lowercase replacement reuses the victim 8.3 alias"
	)){r=EIO;goto out;}
	if(other)file_unref(other),other=NULL;
	file_unref(victim),victim=NULL;
	file_unref(src),src=NULL;
	if((r=fat_test_write_named(
		dir,"keep.txt","keep data",&keep
	)))goto out;
	if((r=fat_test_write_named(
		dir,"nope.txt","nope data",&nope
	)))goto out;
	if(!fat_test_check(
		file_rename_flags(
			nope,dir,"keep.txt",FILE_RENAME_NOREPLACE
		)==EEXIST&&
		fat_test_read_named(dir,"keep.txt",data,sizeof(data))==0&&
		!strcmp(data,"keep data")&&
		fat_test_read_named(dir,"nope.txt",data,sizeof(data))==0&&
		!strcmp(data,"nope data"),
		"NOREPLACE keeps both rename destinations intact"
	)){r=EIO;goto out;}
	file_unref(keep),keep=NULL;
	file_unref(nope),nope=NULL;
	if((r=fat_test_write_named(
		dir,"EXCH-A.TXT","exchange a",&first
	)))goto out;
	if((r=fat_test_write_named(
		dir,"EXCH-B.TXT","exchange b",&second
	)))goto out;
	first_ino=first->ino;
	second_ino=second->ino;
	if(!fat_test_check(
		file_rename_flags(
			first,dir,"EXCH-B.TXT",FILE_RENAME_EXCHANGE
		)==0&&
		fat_test_read_named(dir,"EXCH-A.TXT",data,sizeof(data))==0&&
		!strcmp(data,"exchange b")&&
		fat_test_read_named(dir,"EXCH-B.TXT",data,sizeof(data))==0&&
		!strcmp(data,"exchange a"),
		"FILE_RENAME_EXCHANGE swaps two files"
	)){r=EIO;goto out;}
	memzero(data,sizeof(data));
	owners=0;
	if(!fat_test_check(
		file_set_pos(first,0)==0&&
		file_read(first,data,sizeof(data),&owners)==0&&
		owners==strlen("exchange a")&&
		!strcmp(data,"exchange a"),
		"exchange leaves live handles on their own data"
	)){r=EIO;goto out;}
	memzero(data,sizeof(data));
	done=0;
	if(!fat_test_check(
		file_set_pos(second,0)==0&&
		file_read(second,data,sizeof(data),&done)==0&&
		done==strlen("exchange b")&&
		!strcmp(data,"exchange b")&&
		first->ino==first_ino&&second->ino==second_ino,
		"exchange keeps both live inode identities"
	)){r=EIO;goto out;}
	if(!fat_test_check(
		fat_file_node(first)->start!=fat_file_node(second)->start,
		"exchange keeps separate allocation chains"
	)){r=EIO;goto out;}
	owners=0;
	file_unref(first),first=NULL;
	file_unref(second),second=NULL;
	if((r=file_create(
		dir,&suba,"R1",FILE_RW|FILE_DIR,0700
	)))goto out;
	if((r=file_create(
		dir,&subb,"R2",FILE_RW|FILE_DIR,0700
	)))goto out;
	if((r=fat_test_write_named(
		suba,"CROSS.TXT",cross_data,&src
	)))goto out;
	if((r=fat_test_write_named(
		subb,"CROSS.TXT",victim_data,&victim
	)))goto out;
	memcpy(victim_short,fat_file_node(victim)->short_name,11);
	if(!fat_test_check(
		file_rename(src,subb,"CROSS.TXT")==0&&
		fat_test_read_named(
			subb,"CROSS.TXT",data,sizeof(data)
		)==0&&!strcmp(data,cross_data)&&
		!memcmp(fat_file_node(src)->short_name,victim_short,11),
		"cross-directory replacement keeps the victim alias and data"
	)){r=EIO;goto out;}
	file_unref(victim),victim=NULL;
	file_unref(src),src=NULL;
	if((r=file_create(suba,&first,"XA",FILE_RW|FILE_DIR,0700)))goto out;
	if((r=file_create(subb,&second,"XB",FILE_RW|FILE_DIR,0700)))goto out;
	if((r=fat_test_write_named(first,"IN.TXT","inside a",&src)))goto out;
	file_unref(src),src=NULL;
	if((r=fat_test_write_named(second,"IN.TXT","inside b",&src)))goto out;
	file_unref(src),src=NULL;
	if((r=file_rename_flags(first,subb,"XB",FILE_RENAME_EXCHANGE)))goto out;
	if((r=file_lookup(subb,&other,"XB",FILE_READ)))goto out;
	if((r=fat_dir_slot_read(fat_file_super(first),fat_file_node(first),1,dotdot[0])))goto out;
	if((r=fat_dir_slot_read(fat_file_super(second),fat_file_node(second),1,dotdot[1])))goto out;
	if(!fat_test_check(
		fat_test_read_named(other,"IN.TXT",data,sizeof(data))==0&&
		!strcmp(data,"inside a")&&
		fat_dirent_start(fat_file_super(first),dotdot[0])==fat_file_node(subb)->start&&
		fat_dirent_start(fat_file_super(second),dotdot[1])==fat_file_node(suba)->start,
		"directories exchanged between parents follow their new parent"
	)){r=EIO;goto out;}
	file_unref(other),other=NULL;
	file_unref(first),first=NULL;
	file_unref(second),second=NULL;
	for(size_t i=0;;i++){
		int nr=fat_dir_nth(fat_file_node(dir),i,&de);
		if(nr==ENOENT)break;
		if(nr){r=nr;goto out;}
		if(!memcmp(de.short_name,"DST     TXT",11))owners++;
	}
	for(size_t i=0;;i++){
		int nr=fat_dir_nth(fat_file_node(subb),i,&de);
		if(nr==ENOENT)break;
		if(nr){r=nr;goto out;}
		if(!memcmp(de.short_name,"CROSS   TXT",11))owners++;
	}
	if(!fat_test_check(
		owners==2,
		"replacement leaves exactly one short-name owner per destination"
	)){r=EIO;goto out;}
	r=0;
out:
	if(nope)file_unref(nope);
	if(keep)file_unref(keep);
	if(subb)file_unref(subb);
	if(suba)file_unref(suba);
	if(victim)file_unref(victim);
	if(src)file_unref(src);
	if(first)file_unref(first);
	if(second)file_unref(second);
	if(other)file_unref(other);
	return r;
}

int fat_test_aliases(file*root){
	static const char cjk_name[]="\xe6\xaa\x94" "\xe6\xa1\x88.txt";
	file*dir=NULL,*renames=NULL,*fo=NULL;
	uint8_t seen[11][11];
	size_t seen_count=0;
	int r=0;
	r=file_create(root,&dir,"ALIASES",FILE_RW|FILE_DIR,0700);
	if(r)return r;
	if((r=fat_test_alias_expect(
		dir,"UPPER.TXT","UPPER   TXT",false,
		"an upper-case 8.3 name uses no LFN or tail"
	)))goto out;
	if((r=fat_test_alias_expect(
		dir,"lower.txt","LOWER   TXT",true,
		"a lower-case 8.3 name is not forced to a numeric tail"
	)))goto out;
	if((r=fat_test_alias_expect(
		dir,"MiXeD.TxT","MIXED   TXT",true,
		"a mixed-case 8.3 name keeps an LFN without a numeric tail"
	)))goto out;
	if((r=fat_test_alias_expect(
		dir,"a b.txt","AB~1    TXT",true,
		"spaces are skipped before the Linux numeric tail"
	)))goto out;
	if((r=fat_test_alias_expect(
		dir,"a[b.txt","A_B~1   TXT",true,
		"replaced characters start a Linux numeric tail"
	)))goto out;
	if((r=fat_test_alias_expect(
		dir,"a]b.txt","A_B~2   TXT",true,
		"numeric tails increment after the base"
	)))goto out;
	if((r=fat_test_alias_expect(
		dir,cjk_name,"__~1    TXT",true,
		"non-ASCII characters map once per codepoint"
	)))goto out;
	for(unsigned i=0;i<11U;i++){
		char name[64];
		snprintf(name,sizeof(name),"collision-name-%02u.txt",i);
		if((r=file_create(dir,&fo,name,FILE_RW,0600)))goto out;
		fat_node*node=fat_file_node(fo);
		if(i<9U){
			char expected[12];
			memset(expected,' ',11);
			memcpy(expected,"COLLIS~",7);
			expected[7]=(char)('1'+i);
			memcpy(expected+8,"TXT",3);
			if(!fat_test_check(
				node&&!memcmp(node->short_name,expected,11)&&
				node->lfn_count>0,
				"colliding long names allocate the next Linux ~N alias"
			)){r=EIO;goto out;}
		}else{
			bool hex=node!=NULL,ok;
			for(unsigned k=2;hex&&k<6U;k++){
				uint8_t c=node->short_name[k];
				if(!(
					(c>='0'&&c<='9')||(c>='A'&&c<='F')
				))hex=false;
			}
			ok=node&&hex&&node->short_name[0]=='C'&&
				node->short_name[1]=='O'&&node->short_name[6]=='~'&&
				node->short_name[7]>='1'&&node->short_name[7]<='8'&&
				!memcmp(node->short_name+8,"TXT",3)&&node->lfn_count>0;
			if(!fat_test_check(
				ok,
				"after nine aliases the Linux four-hex fallback is used"
			)){r=EIO;goto out;}
		}
		for(size_t k=0;k<seen_count;k++)if(
			!memcmp(seen[k],node->short_name,11)
		){
			fat_test_check(false,"long-name aliases stay unique");
			r=EIO;
			goto out;
		}
		memcpy(seen[seen_count++],node->short_name,11);
		file_unref(fo),fo=NULL;
		if((r=file_lookup(dir,&fo,name,FILE_READ)))goto out;
		file_unref(fo),fo=NULL;
	}
	if((r=file_create(dir,&renames,"RENAMES",FILE_RW|FILE_DIR,0700)))goto out;
	if((r=fat_test_rename_cycle(
		renames,"foo.txt","FOO.TXT",
		"case-only rename foo.txt <-> FOO.TXT"
	)))goto out;
	if((r=fat_test_rename_cycle(
		renames,"a.b","A.B",
		"case-only rename a.b <-> A.B"
	)))goto out;
	if((r=fat_test_rename_cycle(
		renames,".foo",".FOO",
		"leading-dot case-only rename .foo <-> .FOO"
	)))goto out;
	if((r=fat_test_rename_cycle(
		renames,"a.verylongext","A.VERYLONGEXT",
		"long-extension case-only rename"
	)))goto out;
	if((r=fat_test_rename_replace(renames)))goto out;
	r=0;
out:
	if(fo)file_unref(fo);
	if(renames)file_unref(renames);
	if(dir)file_unref(dir);
	return r;
}

int fat_test_unlink_open(file*root){
	static const char payload[]="open-after-unlink";
	file*fo=NULL,*missing=NULL;
	fat_node*node;
	char data[sizeof(payload)];
	uint32_t cluster=0,value=0;
	size_t done=0;
	int r=0;
	if(unlikely((r=fat_test_create(root,"held-open.bin",&fo))!=0))goto out;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0)||done!=sizeof(payload))goto out;
	node=fat_file_node(fo),cluster=node?node->start:0;
	fat_test_check(file_remove(fo)==0,"unlink an open FAT file");
	fat_test_check(file_lookup(root,&missing,"held-open.bin",FILE_READ)==ENOENT,"an unlinked file disappears from its directory");
	if(missing)file_unref(missing),missing=NULL;
	memzero(data,sizeof(data));
	fat_test_check(
		file_set_pos(fo,0)==0&&file_read(fo,data,sizeof(data),&done)==0&&done==sizeof(data)&&!memcmp(data,payload,sizeof(data)),
		"an unlinked open handle keeps its data"
	);
	fat_test_check(cluster&&fat_entry_get(node->sb,cluster,&value)==0&&value!=0,"unlink defers cluster release while a handle is open");
	file_unref(fo),fo=NULL;
	fat_test_check(fat_entry_get(fat_file_super(root),cluster,&value)==0&&value==0,"the final close releases an unlinked file chain");
out:
	if(missing)file_unref(missing);
	if(fo)file_unref(fo);
	return r;
}
