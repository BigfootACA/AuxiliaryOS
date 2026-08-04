/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT image-backed regression tests
 */

#include"fat.h"
#include<stdio.h>

typedef struct fat_test_sector fat_test_sector;
typedef struct fat_test_disk fat_test_disk;
typedef struct fat_test_mount fat_test_mount;

struct fat_test_sector{
	fat_test_sector*next;
	sector_t sector;
	uint8_t data[BLOCK_SECTOR_SIZE];
};

struct fat_test_disk{
	gendisk disk;
	request_queue queue;
	fat_test_sector*sectors;
	unsigned flushes;
};

struct fat_test_mount{
	filesystem*fs;
	file*root;
};

static size_t fat_test_passed;
static size_t fat_test_failed;

static bool fat_test_check(bool ok,const char*what){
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

static int fat_test_submit(gendisk*disk,bio*b){
	fat_test_disk*td=disk?disk->private:NULL;
	uint64_t off;
	size_t i;
	int r;
	if(unlikely(!td||!b))RET(EINVAL);
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE))RET(EINVAL);
	if(unlikely(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	off=b->sector*BLOCK_SECTOR_SIZE;
	for(i=0;i<b->vec_count;i++){
		r=fat_test_image_io(td,off,b->vecs[i].data,b->vecs[i].len,
			b->op==BIO_WRITE);
		if(unlikely(r))return r;
		off+=b->vecs[i].len;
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

static void fat_test_disk_destroy(fat_test_disk*td){
	fat_test_sector*item,*next;
	if(!td)return;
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

static int fat_test_disk_init(fat_test_disk*td,fat_kind kind){
	uint8_t boot[BLOCK_SECTOR_SIZE],info[BLOCK_SECTOR_SIZE];
	uint32_t total,spf;
	uint16_t reserved,root_entries;
	uint8_t fats=2;
	int r;
	if(unlikely(!td))RET(EINVAL);
	memzero(td,sizeof(*td));
	switch(kind){
		case FAT_KIND_12:
			total=1024,spf=3,reserved=1,root_entries=32;
			break;
		case FAT_KIND_16:
			total=8192,spf=32,reserved=1,root_entries=512;
			break;
		case FAT_KIND_32:
			/* 65,528 data clusters: just over the FAT32 threshold. */
			total=66600,spf=520,reserved=32,root_entries=0;
			break;
		default:RET(EINVAL);
	}
	blk_queue_init(&td->queue);
	spinlock_init(&td->disk.claim_lock);
	snprintf(td->disk.name,sizeof(td->disk.name),"fat%u-selftest",(unsigned)kind);
	td->disk.capacity=total;
	td->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	td->disk.queue=&td->queue,td->disk.ops=&fat_test_disk_ops;
	td->disk.private=td;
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
	}
	boot[510]=0x55,boot[511]=0xaa;
	if(unlikely((r=fat_test_image_io(td,0,boot,sizeof(boot),true))!=0))RET(r);
	if(kind==FAT_KIND_32){
		memzero(info,sizeof(info));
		fat_put_le32(info,0x41615252);
		fat_put_le32(info+484,0x61417272);
		fat_put_le32(info+488,0xffffffff);
		fat_put_le32(info+492,3);
		fat_put_le32(info+508,0xaa550000);
		if(unlikely((r=fat_test_image_io(
			td,BLOCK_SECTOR_SIZE,info,sizeof(info),true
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

static void fat_test_mount_cleanup(fat_test_mount*mount){
	if(!mount)return;
	if(mount->root)file_unref(mount->root),mount->root=NULL;
	if(mount->fs)filesystem_unref(mount->fs),mount->fs=NULL;
}

static int fat_test_mount_open(fat_test_disk*td,fat_test_mount*mount){
	int r;
	if(unlikely(!td||!mount))RET(EINVAL);
	memzero(mount,sizeof(*mount));
	if(unlikely(!(mount->fs=filesystem_new())))RET(ENOMEM);
	mount->fs->drv=&fat_driver,mount->fs->source=&td->disk;
	strlcpy(mount->fs->name,td->disk.name,sizeof(mount->fs->name));
	if(unlikely(!(mount->root=file_new()))){
		filesystem_unref(mount->fs),mount->fs=NULL;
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

static int fat_test_mount_close(fat_test_mount*mount){
	int r=0;
	if(unlikely(!mount||!mount->fs))RET(EINVAL);
	if(mount->root)file_unref(mount->root),mount->root=NULL;
	if(mount->fs->userdata)r=fat_super_umount(mount->fs);
	filesystem_unref(mount->fs),mount->fs=NULL;
	return r;
}

static int fat_test_create(file*root,const char*name,file**out){
	return file_create(root,out,name,FILE_RW,S_IRUSR|S_IWUSR);
}

static uint8_t fat_test_pattern(size_t i){
	return (uint8_t)(i*37U+11U);
}

static bool fat_test_is_zero(const uint8_t*data,size_t len){
	size_t i;
	for(i=0;i<len;i++)if(data[i])return false;
	return true;
}

static int fat_test_fat12_entries(fat_test_mount*mount){
	fat_super*sb=mount->fs->userdata;
	uint8_t first[2],second[2];
	uint32_t value;
	uint64_t off;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(unlikely((r=fat_entry_set(sb,4,0x123))!=0))RET(r);
	if(unlikely((r=fat_entry_set(sb,5,0xabc))!=0))RET(r);
	fat_test_check(fat_entry_get(sb,4,&value)==0&&value==0x123,
		"FAT12 even entry preserves its value");
	fat_test_check(fat_entry_get(sb,5,&value)==0&&value==0xabc,
		"FAT12 odd entry preserves the neighbouring nibble");
	/* Entry 341 starts at byte 511 and its packed value crosses a sector. */
	if(unlikely((r=fat_entry_set(sb,340,0x456))!=0))RET(r);
	if(unlikely((r=fat_entry_set(sb,341,0x789))!=0))RET(r);
	fat_test_check(fat_entry_get(sb,340,&value)==0&&value==0x456,
		"FAT12 cross-sector write preserves the even neighbour");
	fat_test_check(fat_entry_get(sb,341,&value)==0&&value==0x789,
		"FAT12 packed entry crosses a block boundary");
	off=(uint64_t)sb->first_fat_sector*sb->bytes_per_sector+511;
	if(unlikely((r=fat_test_image_io(
		(fat_test_disk*)sb->disk->private,off,first,sizeof(first),false
	))!=0))RET(r);
	off+=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	if(unlikely((r=fat_test_image_io(
		(fat_test_disk*)sb->disk->private,off,second,sizeof(second),false
	))!=0))RET(r);
	fat_test_check(!memcmp(first,second,sizeof(first)),
		"FAT12 boundary update is mirrored to the second FAT");
	return 0;
}

static int fat_test_cross_cluster(file*root){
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
	fat_test_check(file_write(fo,input,1300,&done)==0&&done==1300,
		"write a file across three clusters");
	fat_test_check(file_get_size(fo,&size)==0&&size==1300,
		"cross-cluster write publishes the file size");
	fat_test_check(file_set_pos(fo,0)==0,"seek across-cluster file to its start");
	fat_test_check(file_read(fo,output,1300,&done)==0&&done==1300&&
		!memcmp(input,output,1300),"read a file across three clusters");
	fat_test_check(file_truncate(fo,600)==0&&
		file_get_size(fo,&size)==0&&size==600,"truncate releases the tail clusters");
	fat_test_check(file_truncate(fo,900)==0&&
		file_get_size(fo,&size)==0&&size==900,"truncate grows a file with zeroes");
	memset(output,0xa5,300);
	fat_test_check(file_pread(fo,600,output,300)==0&&fat_test_is_zero(output,300),
		"truncate growth zero-fills the new range");
out:
	if(fo)file_unref(fo);
	if(input)free(input);
	if(output)free(output);
	return r;
}

static int fat_test_sparse(file*root){
	static const uint8_t tail[]={0xde,0xad,0xbe,0xef,0x5a};
	const size_t offset=2*BLOCK_SECTOR_SIZE+17;
	file*fo=NULL;
	uint8_t*data=NULL;
	size_t size=0,done=0;
	int r=0;
	if(unlikely((r=fat_test_create(root,"sparse.bin",&fo))!=0))goto out;
	fat_test_check(file_pwrite(fo,(off_t)offset,tail,sizeof(tail))==0,
		"write beyond EOF creates a sparse-style gap");
	fat_test_check(file_get_size(fo,&size)==0&&size==offset+sizeof(tail),
		"sparse-style write publishes its final size");
	if(unlikely(!(data=malloc(size)))){r=ENOMEM;goto out;}
	if(unlikely((r=file_set_pos(fo,0))!=0))goto out;
	fat_test_check(file_read(fo,data,size,&done)==0&&done==size,
		"read the sparse-style file");
	fat_test_check(fat_test_is_zero(data,offset),
		"the hole before a sparse-style write reads as zero");
	fat_test_check(!memcmp(data+offset,tail,sizeof(tail)),
		"the sparse-style tail survives zero filling");
out:
	if(data)free(data);
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_lfn(file*root){
	static const char name[]="A long VFAT filename spanning several slots.txt";
	static const char payload[]="long-name-data";
	file*fo=NULL,*again=NULL;
	char listed[FILE_NAME_MAX];
	uint64_t ino=0;
	size_t i,done=0;
	bool found=false;
	int r=0;
	if(unlikely((r=fat_test_create(root,name,&fo))!=0))goto out;
	fat_test_check(file_write(fo,payload,sizeof(payload),&done)==0&&
		done==sizeof(payload),"write a multi-slot VFAT long name");
	file_unref(fo),fo=NULL;
	fat_test_check(file_lookup(root,&again,name,FILE_READ)==0,
		"look up a multi-slot VFAT long name");
	if(again)ino=again->ino,file_unref(again),again=NULL;
	fat_test_check(
		ino&&file_lookup(root,&again,name,FILE_READ)==0&&again->ino==ino,
		"FAT inode remains stable after the final handle is closed"
	);
	if(again)file_unref(again),again=NULL;
	for(i=0;i<32;i++){
		if(file_readdir(root,i,listed,sizeof(listed))!=0)break;
		if(!strcmp(listed,name)){found=true;break;}
	}
	fat_test_check(found,"readdir reconstructs a multi-slot VFAT long name");
out:
	if(again)file_unref(again);
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_unlink_open(file*root){
	static const char payload[]="open-after-unlink";
	file*fo=NULL,*missing=NULL;
	fat_node*node;
	char data[sizeof(payload)];
	uint32_t cluster=0,value=0;
	size_t done=0;
	int r=0;
	if(unlikely((r=fat_test_create(root,"held-open.bin",&fo))!=0))goto out;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0)||
	   done!=sizeof(payload))goto out;
	node=fat_file_node(fo),cluster=node?node->start:0;
	fat_test_check(file_remove(fo)==0,"unlink an open FAT file");
	fat_test_check(file_lookup(root,&missing,"held-open.bin",FILE_READ)==ENOENT,
		"an unlinked file disappears from its directory");
	if(missing)file_unref(missing),missing=NULL;
	memzero(data,sizeof(data));
	fat_test_check(file_set_pos(fo,0)==0&&
		file_read(fo,data,sizeof(data),&done)==0&&done==sizeof(data)&&
		!memcmp(data,payload,sizeof(data)),"an unlinked open handle keeps its data");
	fat_test_check(cluster&&fat_entry_get(node->sb,cluster,&value)==0&&value!=0,
		"unlink defers cluster release while a handle is open");
	file_unref(fo),fo=NULL;
	fat_test_check(fat_entry_get(fat_file_super(root),cluster,&value)==0&&value==0,
		"the final close releases an unlinked file chain");
out:
	if(missing)file_unref(missing);
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_rename(file*root){
	static const char old_name[]="before rename.txt";
	static const char new_name[]="renamed result.txt";
	static const char payload[]="rename-data";
	file*fo=NULL,*check_file=NULL;
	char data[sizeof(payload)];
	size_t done=0;
	int r=0;
	if(unlikely((r=fat_test_create(root,old_name,&fo))!=0))goto out;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0)||
	   done!=sizeof(payload))goto out;
	fat_test_check(file_rename(fo,root,new_name)==0,
		"rename publishes the destination before deleting the source");
	fat_test_check(file_lookup(root,&check_file,old_name,FILE_READ)==ENOENT,
		"rename removes the old long name");
	if(check_file)file_unref(check_file),check_file=NULL;
	fat_test_check(file_lookup(root,&check_file,new_name,FILE_READ)==0,
		"rename creates the new long name");
	if(check_file){
		memzero(data,sizeof(data));
		fat_test_check(check_file->ino==fo->ino,
			"FAT rename preserves the inode identity");
		fat_test_check(file_read(check_file,data,sizeof(data),&done)==0&&
			done==sizeof(data)&&!memcmp(data,payload,sizeof(data)),
			"rename preserves file contents");
	}
out:
	if(check_file)file_unref(check_file);
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_verify_persistence(file*root){
	static const char lfn[]="A long VFAT filename spanning several slots.txt";
	static const char renamed[]="renamed result.txt";
	static const char lfn_data[]="long-name-data";
	static const char renamed_data[]="rename-data";
	static const uint8_t sparse_tail[]={0xde,0xad,0xbe,0xef,0x5a};
	const size_t sparse_offset=2*BLOCK_SECTOR_SIZE+17;
	file*fo=NULL;
	uint8_t*data=NULL;
	size_t i,size,done;
	int r=0;
	if(unlikely(!(data=malloc(1400))))RET(ENOMEM);
	if(unlikely((r=file_lookup(root,&fo,"cross.bin",FILE_READ))!=0))goto out;
	fat_test_check(file_get_size(fo,&size)==0&&size==900,
		"remount keeps the truncated file size");
	memset(data,0xa5,900),done=0;
	fat_test_check(file_read(fo,data,900,&done)==0&&done==900,
		"remount reads the cross-cluster file");
	for(i=0;i<600&&data[i]==fat_test_pattern(i);i++);
	fat_test_check(i==600,"remount keeps cross-cluster payload bytes");
	fat_test_check(fat_test_is_zero(data+600,300),
		"remount keeps the zero-filled truncate tail");
	file_unref(fo),fo=NULL;
	if(unlikely((r=file_lookup(root,&fo,"sparse.bin",FILE_READ))!=0))goto out;
	memset(data,0xa5,sparse_offset+sizeof(sparse_tail)),done=0;
	fat_test_check(file_read(fo,data,sparse_offset+sizeof(sparse_tail),&done)==0&&
		done==sparse_offset+sizeof(sparse_tail)&&fat_test_is_zero(data,sparse_offset)&&
		!memcmp(data+sparse_offset,sparse_tail,sizeof(sparse_tail)),
		"remount keeps sparse zero filling and tail data");
	file_unref(fo),fo=NULL;
	if(unlikely((r=file_lookup(root,&fo,lfn,FILE_READ))!=0))goto out;
	memzero(data,sizeof(lfn_data)),done=0;
	fat_test_check(file_read(fo,data,sizeof(lfn_data),&done)==0&&
		done==sizeof(lfn_data)&&!memcmp(data,lfn_data,sizeof(lfn_data)),
		"remount reconstructs and reads the VFAT long name");
	file_unref(fo),fo=NULL;
	if(unlikely((r=file_lookup(root,&fo,renamed,FILE_READ))!=0))goto out;
	memzero(data,sizeof(renamed_data)),done=0;
	fat_test_check(file_read(fo,data,sizeof(renamed_data),&done)==0&&
		done==sizeof(renamed_data)&&
		!memcmp(data,renamed_data,sizeof(renamed_data)),
		"remount keeps renamed file metadata and contents");
	file_unref(fo),fo=NULL;
	fat_test_check(file_lookup(root,&fo,"before rename.txt",FILE_READ)==ENOENT,
		"remount does not resurrect the rename source");
	if(fo)file_unref(fo),fo=NULL;
	fat_test_check(file_lookup(root,&fo,"held-open.bin",FILE_READ)==ENOENT,
		"remount does not resurrect an unlinked file");
out:
	if(fo)file_unref(fo);
	free(data);
	return r;
}

static int fat_test_repeated_claim(fat_test_disk*td,fat_test_mount*mount){
	fat_test_mount other;
	file*alias=NULL;
	int r;
	r=fat_test_mount_open(td,&other);
	fat_test_check(r==EBUSY,"a second FAT mount cannot claim the same disk");
	if(!r)fat_test_mount_close(&other);
	fat_test_check(blk_claimed(&td->disk)&&td->disk.claim_count==1,
		"a rejected duplicate claim leaves the original claim intact");
	if(unlikely(!(alias=file_new())))RET(ENOMEM);
	alias->fs=filesystem_ref(mount->fs),alias->type=FILE_FOLDER;
	r=fat_super_mount(mount->fs,alias);
	fat_test_check(r==0&&td->disk.claim_count==1,
		"mounting another root handle reuses the existing superblock claim");
	file_unref(alias);
	return r;
}

static int fat_test_fat12_suite(void){
	fat_test_disk td;
	fat_test_mount mount,remount;
	struct statfs st;
	unsigned flushes;
	int r=0,close_r;
	memzero(&mount,sizeof(mount)),memzero(&remount,sizeof(remount));
	if(unlikely((r=fat_test_disk_init(&td,FAT_KIND_12))!=0))goto out;
	if(unlikely((r=fat_test_mount_open(&td,&mount))!=0))goto out;
	fat_test_check(((fat_super*)mount.fs->userdata)->kind==FAT_KIND_12,
		"mount a synthetic FAT12 BPB");
	fat_test_check(
		file_statfs(mount.root,&st)==0&&st.f_type==0x4d44&&
		st.f_bsize==BLOCK_SECTOR_SIZE&&st.f_blocks>0&&
		st.f_bfree<=st.f_blocks&&mount.root->ino==1,
		"FAT statfs and root inode expose Linux-compatible identities"
	);
	if(unlikely((r=fat_test_repeated_claim(&td,&mount))!=0))goto mounted_out;
	if(unlikely((r=fat_test_fat12_entries(&mount))!=0))goto mounted_out;
	if(unlikely((r=fat_test_cross_cluster(mount.root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_sparse(mount.root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_lfn(mount.root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_unlink_open(mount.root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_rename(mount.root))!=0))goto mounted_out;
	flushes=td.flushes;
	fat_test_check(file_sync(mount.root)==0,"sync the synthetic FAT volume");
	fat_test_check(blk_flush(&td.disk)==0&&td.flushes>flushes,
		"sync reaches the synthetic block backend");
mounted_out:
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
	fat_test_check(!blk_claimed(&td.disk),"unmount releases the FAT disk claim");
	if(r)goto out;
	if(unlikely((r=fat_test_mount_open(&td,&remount))!=0))goto out;
	fat_test_check(((fat_super*)remount.fs->userdata)->kind==FAT_KIND_12,
		"remount the persisted synthetic FAT12 image");
	if(unlikely((r=fat_test_verify_persistence(remount.root))!=0))goto remount_out;
remount_out:
	close_r=fat_test_mount_close(&remount);
	if(!r)r=close_r;
out:
	if(remount.fs)fat_test_mount_close(&remount);
	if(mount.fs)fat_test_mount_close(&mount);
	fat_test_disk_destroy(&td);
	return r;
}

static int fat_test_mount_smoke(fat_kind kind,const char*mount_what,
	const char*remount_what){
	static const char payload[]="persistent";
	fat_test_disk td;
	fat_test_mount mount,remount;
	file*fo=NULL;
	char data[sizeof(payload)];
	size_t done=0;
	int r=0,close_r;
	memzero(&mount,sizeof(mount)),memzero(&remount,sizeof(remount));
	if(unlikely((r=fat_test_disk_init(&td,kind))!=0))goto out;
	if(unlikely((r=fat_test_mount_open(&td,&mount))!=0))goto out;
	fat_test_check(((fat_super*)mount.fs->userdata)->kind==kind,mount_what);
	if(unlikely((r=fat_test_create(mount.root,"SMOKE.TXT",&fo))!=0))goto mounted_out;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0)||
	   done!=sizeof(payload))goto mounted_out;
	file_unref(fo),fo=NULL;
mounted_out:
	if(fo)file_unref(fo),fo=NULL;
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
	if(r)goto out;
	if(unlikely((r=fat_test_mount_open(&td,&remount))!=0))goto out;
	fat_test_check(((fat_super*)remount.fs->userdata)->kind==kind,remount_what);
	if(unlikely((r=file_lookup(remount.root,&fo,"SMOKE.TXT",FILE_READ))!=0))
		goto remounted_out;
	memzero(data,sizeof(data)),done=0;
	fat_test_check(file_read(fo,data,sizeof(data),&done)==0&&
		done==sizeof(data)&&!memcmp(data,payload,sizeof(data)),
		kind==FAT_KIND_16?"FAT16 fixed-root data survives remount":
		"FAT32 cluster-root data survives remount");
remounted_out:
	if(fo)file_unref(fo),fo=NULL;
	close_r=fat_test_mount_close(&remount);
	if(!r)r=close_r;
out:
	if(fo)file_unref(fo);
	if(remount.fs)fat_test_mount_close(&remount);
	if(mount.fs)fat_test_mount_close(&mount);
	fat_test_disk_destroy(&td);
	return r;
}

int fat_selftest(void){
	int r12,r16,r32;
	fat_test_passed=fat_test_failed=0;
	log_info("=== FAT self test start ===");
	r12=fat_test_fat12_suite();
	fat_test_check(r12==0,"complete FAT12 file and directory regressions");
	r16=fat_test_mount_smoke(FAT_KIND_16,
		"mount a synthetic FAT16 BPB","remount the persisted FAT16 image");
	fat_test_check(r16==0,"complete FAT16 fixed-root regression");
	r32=fat_test_mount_smoke(FAT_KIND_32,
		"mount a synthetic FAT32 BPB","remount the persisted FAT32 image");
	fat_test_check(r32==0,"complete FAT32 cluster-root regression");
	log_info("=== FAT self test: %"FMT_S" passed, %"FMT_S" failed ===",
		fat_test_passed,fat_test_failed);
	return fat_test_failed?EIO:0;
}
