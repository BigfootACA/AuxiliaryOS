/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * ext4 on volumes mkfs.ext4 made: utils/tests/ext4-disk.py makes one per
 * case, labelled with its name, boots this test with them, and has e2fsck
 * look at what it left behind.
 */
#include"../../fs/ext4/ext4.h"
#include<stdio.h>
#include<kernel/fs/dcache.h>
#include<kernel/tests/fs-release.h>
#include<kernel/tests/selftest.h>

#define NAME_LENGTH 255U
#define LEAF_NAMES 15U
// in groups of 16 inodes, each adding a bitmap or two and an inode table block to a transaction
#define ORPHANS 60U
#define ORPHAN_JOURNAL 14U

typedef struct ext4_disk{
	gendisk*disk;
	filesystem*fs;
	file*root;
	ext_super*sb;
}ext4_disk;

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

// the disk with the volume of that label, in whatever order they were found
static gendisk*disk_labelled(const char*label){
	char name[]="vda";
	uint8_t raw[1024];
	for(;name[2]<='z';name[2]++){
		gendisk*disk=blk_disk_get_by_name(name);
		if(!disk)continue;
		if(!blk_read(disk,1024U/BLOCK_SECTOR_SIZE,raw,sizeof(raw))&&!strncmp((const char*)raw+120,label,16))return disk;
		blk_disk_put(disk);
	}
	return NULL;
}

static int disk_mount(ext4_disk*volume,const char*label){
	int r;
	if(!volume->disk&&!(volume->disk=disk_labelled(label)))return ENODEV;
	if(!(volume->fs=filesystem_new()))return ENOMEM;
	volume->fs->drv=&ext4_driver;
	volume->fs->source=volume->disk;
	if(!(volume->root=file_new()))return ENOMEM;
	volume->root->fs=filesystem_ref(volume->fs);
	volume->root->flags=FILE_RW;
	r=ext_super_mount(volume->fs,volume->root);
	volume->sb=r?NULL:volume->fs->userdata;
	return r;
}

static int disk_unmount(ext4_disk*volume){
	int r=0;
	if(volume->root)file_unref(volume->root),volume->root=NULL;
	if(volume->fs){
		dcache_invalidate(volume->fs);
		r=writeback_global_sync_scope(volume->fs);
		if(!r&&volume->fs->userdata)r=ext_super_umount(volume->fs);
		if(!r&&!selftest_filesystem_release(volume->fs))r=EBUSY;
		volume->fs=NULL;
	}
	volume->sb=NULL;
	return r;
}

static bool disk_open(ext4_disk*volume,const char*name,bool journal){
	int r=disk_mount(volume,name);
	log_info("%s: %s",name,r?strerror(r):"mounted");
	return check(!r&&!volume->sb->read_only,"mount a volume of mkfs.ext4 writable")&&
		check(volume->sb->journal_active==journal,"with a journal if the case is about one");
}

static void disk_close(ext4_disk*volume){
	int r=disk_unmount(volume);
	if(r)log_error("unmount: %s",strerror(r));
	check(!r,"unmount it cleanly");
	if(volume->disk)blk_disk_put(volume->disk),volume->disk=NULL;
}

// a name as long as one can be, LEAF_NAMES of which fill a directory's first block
static const char*long_name(char*name,unsigned index){
	memset(name,'n',NAME_LENGTH);
	name[NAME_LENGTH]=0;
	name[0]=(char)('a'+index/26);
	name[1]=(char)('a'+index%26);
	return name;
}

static int touch(file*dir,const char*name){
	file*fo=NULL;
	int r=file_create(dir,&fo,name,FILE_RW,0600);
	if(fo)file_unref(fo);
	return r;
}

static int make_dir(file*dir,const char*name){
	file*fo=NULL;
	int r=file_mkdir(dir,&fo,name,0700);
	if(fo)file_unref(fo);
	return r;
}

// every free block but left of them
static void fill_volume(ext4_disk*volume,uint64_t left){
	static const size_t steps[]={64U*1024U,4096U};
	uint8_t*data=zalloc(steps[0]);
	file*fo=NULL;
	off_t at=0;
	unsigned dirs=0;
	char name[16];
	if(!check(data&&!file_create(volume->root,&fo,"fill",FILE_RW,0600),"create a file to fill the volume"))goto out;
	for(unsigned i=0;i<ARRAY_SIZE(steps);i++)for(;;){
		size_t done=0;
		if(file_write_at(fo,at,data,steps[i],&done)||done!=steps[i])break;
		at+=(off_t)done;
	}
	while(volume->sb->free_blocks>left){
		snprintf(name,sizeof(name),"d%u",dirs++);
		if(make_dir(volume->root,name))break;
	}
	check(volume->sb->free_blocks==left,"fill the volume to the last block");
out:
	if(fo)file_unref(fo);
	free(data);
}

/* A directory needs a block of its own and one its parent grows by, with a single one left. */
static void test_no_space(const char*disk){
	ext4_disk volume={0};
	file*parent=NULL,*first=NULL;
	char name[NAME_LENGTH+1];
	uint32_t inodes;
	int r;
	if(!disk_open(&volume,disk,true))goto out;
	if(!check(!file_mkdir(volume.root,&parent,"full",0700),"create the directory to grow"))goto out;
	for(unsigned i=0;i<LEAF_NAMES;i++)
		if((r=touch(parent,long_name(name,i)))){check(false,"fill its first block");goto out;}
	fill_volume(&volume,1);
	inodes=volume.sb->free_inodes;
	r=make_dir(parent,long_name(name,LEAF_NAMES));
	check(r==ENOSPC,"a directory that needs two blocks finds only one");
	check(!volume.sb->txn_failed&&!volume.sb->read_only,"the volume stays writable");
	check(volume.sb->free_blocks==1&&volume.sb->free_inodes==inodes,"and nothing stays allocated");
	check(!file_open(volume.root,&first,"d0",FILE_DIR|FILE_READ)&&!file_remove(first),"a directory can be removed to make room");
	if(first)file_unref(first),first=NULL;
	check(!make_dir(parent,name),"and the same directory is created then");
out:
	if(first)file_unref(first);
	if(parent)file_unref(parent);
	disk_close(&volume);
}

/* The four extents an inode holds itself, used up by a directory that grows between files. */
static void test_no_extent(const char*disk){
	ext4_disk volume={0};
	file*parent=NULL;
	char name[NAME_LENGTH+1];
	unsigned count=0;
	uint64_t blocks=0;
	uint32_t inodes=0;
	int r=0;
	if(!disk_open(&volume,disk,true))goto out;
	if(!check(!file_mkdir(volume.root,&parent,"scattered",0700),"create the directory to scatter"))goto out;
	for(;!r&&count<LEAF_NAMES*8U;count++){
		blocks=volume.sb->free_blocks,inodes=volume.sb->free_inodes;
		if(!(r=touch(parent,long_name(name,count)))&&volume.sb->free_blocks!=blocks){
			// the directory took a block: the next one is not to follow it
			char other[16];
			file*fo=NULL;
			size_t done=0;
			snprintf(other,sizeof(other),"f%u",count);
			if(file_create(volume.root,&fo,other,FILE_RW,0600)||file_write_at(fo,0,"x",1,&done))r=EIO;
			if(fo)file_unref(fo);
		}
	}
	check(r==ENOTSUP,"a directory with no extent left refuses to grow");
	check(!volume.sb->txn_failed&&!volume.sb->read_only,"the volume is not stopped by it");
	check(volume.sb->free_blocks==blocks&&volume.sb->free_inodes==inodes,"and nothing stays allocated");
	check(!touch(volume.root,"after"),"files are created elsewhere");
out:
	if(parent)file_unref(parent);
	disk_close(&volume);
}

/* A block after the fourth extent is not written yet when it is added, and cannot join it. */
static void test_encrypted_growth(ext4_disk*volume,file*dir){
	uint8_t*data=malloc(4096);
	file*fo=NULL;
	bool good=data!=NULL;
	size_t done=0;
	int r;
	good=good&&!file_create(dir,&fo,"grown",FILE_RW,0600);
	for(unsigned i=0;i<4&&good;i++){
		char other[16];
		file*between=NULL;
		memset(data,'a'+i,4096);
		good=!file_write_at(fo,i*4096,data,4096,&done)&&done==4096;
		snprintf(other,sizeof(other),"between%u",i);
		// the last one is followed by nothing
		if(good&&i<3)good=!file_create(volume->root,&between,other,FILE_RW,0600)&&
			!file_write_at(between,0,"x",1,&done);
		if(between)file_unref(between);
	}
	if(!check(good,"write an encrypted file of four extents"))goto out;
	r=file_write_at(fo,4*4096,data,4096,&done);
	check(r==ENOTSUP,"it cannot grow");
	check(!volume->sb->txn_failed&&!volume->sb->read_only,"which does not stop the volume");
	memzero(data,4096);
	check(!file_truncate(fo,2*4096)&&!file_read_at(fo,4096,data,4096,&done)&&done==4096&&data[0]=='b'&&data[4095]=='b',
		"it is cut and still read");
	check(!file_remove(fo),"and deleted");
out:
	if(fo)file_unref(fo);
	free(data);
}

static void test_policy_checksum(const char*disk){
	static const uint8_t key[32]={1};
	fscrypt_policy_info policy={.version=2,.contents_mode=1,.filenames_mode=4,.key_reference_size=16};
	ext4_disk volume={0};
	file*dir=NULL;
	int r;
	if(!disk_open(&volume,disk,true))goto out;
	if(!check(!ext_fscrypt_add_key(volume.root,key,sizeof(key),NULL,policy.key_reference)&&
		!file_mkdir(volume.root,&dir,"secret",0700),"create a directory to encrypt"))goto out;
	check(!ext_fscrypt_set_policy(dir,&policy),"set its policy");
	test_encrypted_growth(&volume,dir);
	file_unref(dir),dir=NULL;
	check(!disk_unmount(&volume)&&!disk_mount(&volume,disk),"mount the volume again");
	r=volume.sb?file_open(volume.root,&dir,"secret",FILE_DIR|FILE_EXEC):EIO;
	check(!r||r==ENOKEY,"the directory's inode still has a valid checksum");
out:
	if(dir)file_unref(dir);
	disk_close(&volume);
}

static bool listed(file*dir,const char*want){
	char name[NAME_LENGTH+1];
	size_t position=0;
	while(!file_readdir(dir,&position,name,sizeof(name)))if(!strcmp(name,want))return true;
	return false;
}

static void test_no_journal_listing(const char*disk){
	ext4_disk volume={0};
	file*dir=NULL;
	if(!disk_open(&volume,disk,false))goto out;
	if(!check(!file_open(volume.root,&dir,"indexed",FILE_DIR|FILE_READ),"open its indexed directory"))goto out;
	check((ext_file_node(dir)->flags&EXT_INDEX_FL)!=0,"which has an index");
	check(!listed(dir,"added"),"list it before");
	check(!touch(dir,"added"),"add a name to it");
	check((ext_file_node(dir)->flags&EXT_INDEX_FL)!=0,"within its index");
	file_unref(dir),dir=NULL;
	check(!file_open(volume.root,&dir,"indexed",FILE_DIR|FILE_READ)&&listed(dir,"added"),"the new name is listed");
out:
	if(dir)file_unref(dir);
	disk_close(&volume);
}

/* More files deleted while open than one transaction of the journal can free. */
static void test_unmount_orphans(const char*disk){
	static file*open_files[ORPHANS];
	ext4_disk volume={0};
	bool good=true,finished=false;
	char name[16];
	if(!disk_open(&volume,disk,true))goto out;
	for(unsigned i=0;i<ORPHANS&&good;i++){
		size_t done=0;
		snprintf(name,sizeof(name),"open%u",i);
		good=!file_create(volume.root,&open_files[i],name,FILE_RW,0600)&&
			!file_write_at(open_files[i],0,"x",1,&done)&&!file_remove(open_files[i]);
	}
	if(!check(good,"delete files that stay open"))goto out;
	volume.sb->journal_maxlen=volume.sb->journal_first+ORPHAN_JOURNAL;
	check(!ext_super_shutdown(volume.fs,&finished)&&finished,"the unmount frees all of them");
	check(!volume.sb->txn_failed,"in transactions the journal holds");
out:
	for(unsigned i=0;i<ORPHANS;i++)if(open_files[i])file_unref(open_files[i]),open_files[i]=NULL;
	disk_close(&volume);
}

/* Freeing a deleted file stops for lack of memory once: the next unmount does all of it. */
static void test_release_retry(const char*disk,ext_release_point point){
	file*open_files[3]={0};
	ext4_disk volume={0};
	bool good=true,finished=false;
	char name[16];
	int r;
	if(!disk_open(&volume,disk,true))goto out;
	check(volume.sb->has_quota,"it counts quota");
	for(unsigned i=0;i<ARRAY_SIZE(open_files)&&good;i++){
		size_t done=0;
		snprintf(name,sizeof(name),"open%u",i);
		good=!file_create(volume.root,&open_files[i],name,FILE_RW,0600)&&
			!file_write_at(open_files[i],0,"x",1,&done)&&!file_remove(open_files[i]);
	}
	if(!check(good,"delete files that stay open"))goto out;
	ext_test_release_fault=point;
	r=ext_super_shutdown(volume.fs,&finished);
	check(r==ENOMEM&&!finished&&ext_test_release_fault==EXT_FAULT_NONE,"the first unmount runs out of memory");
	check(!volume.sb->txn_failed&&ext_get_le32(volume.sb->raw_super+232),"and leaves the files it did not free listed");
	r=ext_super_shutdown(volume.fs,&finished);
	check(!r&&finished,"the second unmount succeeds");
	check(!ext_get_le32(volume.sb->raw_super+232),"and leaves none listed");
	check(!volume.sb->error_seen,"with no error recorded");
out:
	ext_test_release_fault=EXT_FAULT_NONE;
	for(unsigned i=0;i<ARRAY_SIZE(open_files);i++)if(open_files[i])file_unref(open_files[i]);
	disk_close(&volume);
}

static int ext4_disk_selftest(void){
	passed=failed=0;
	test_no_space("no-space");
	test_no_extent("no-extent");
	test_policy_checksum("policy");
	test_no_journal_listing("no-journal");
	test_unmount_orphans("orphans");
	test_release_retry("retry-orphan",EXT_FAULT_ORPHAN);
	test_release_retry("retry-quota",EXT_FAULT_QUOTA);
	log_info("ext4 disk self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ext4_disk,"ext4-disk","ext4 volumes of mkfs.ext4 at their limits",ext4_disk_selftest,SELFTEST_EXPLICIT);
