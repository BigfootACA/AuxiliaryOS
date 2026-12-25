/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest/fat-selftest-private.h"
#undef TAG
#include"../../fs/ext4/ext4.h"
#include<kernel/fs/ext4-profile.h>
#undef TAG
#define TAG "file-metadata-selftest"
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<kernel/tests/fixture-alloc.h>
#include<kernel/tests/fs-release.h>
#include<kernel/mm/writeback.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>
#include<kernel/fs/disk-acl.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: %s",description);
	return false;
}

static void disk_acl_suite(void){
	uint8_t valid[]={1,0,0,0,1,0,6,0,2,0,4,0,0xea,3,0,0,
		4,0,0,0,16,0,4,0,32,0,0,0};
	perm_acl*acl=NULL;
	perm_cred named={.uid=1002,.gid=1002};
	perm_cred stranger={.uid=1003,.gid=1003};
	int result=fs_disk_acl_parse(valid,sizeof(valid),&acl);
	check(!result&&acl&&acl->count==5&&perm_acl_mode(acl)==0640,
		"disk ACL converts named entries and mode");
	check(acl&&perm_check(&named,1000,1001,0640,acl,PERM_READ)==0&&
		perm_check(&stranger,1000,1001,0640,acl,PERM_READ)==EACCES,
		"disk ACL grants only the named user");
	perm_acl_put(acl);
	acl=NULL;
	check(fs_disk_acl_parse(valid,sizeof(valid)-1,&acl)==EINVAL&&!acl,
		"disk ACL rejects truncated entries");
	valid[4]=0xff;
	check(fs_disk_acl_parse(valid,sizeof(valid),&acl)==EINVAL&&!acl,
		"disk ACL rejects unknown tags");
	valid[0]=2;
	check(fs_disk_acl_parse(valid,sizeof(valid),&acl)==EINVAL&&!acl,
		"disk ACL rejects the wrong disk version");
}

static void profile_suite(void){
	check((EXT4_PROFILE_INSTALL_COMPAT&EXT4_PROFILE_COMPAT_RESIZE_INODE)!=0,
		"autoinstall profile reserves GDT blocks");
	check((EXT4_PROFILE_ANDROID_COMPAT&EXT4_PROFILE_COMPAT_RESIZE_INODE)==0,
		"Android profiles keep their stock feature masks");
	check(ext4_profile_reserved_gdt_blocks(1024,64,8192,1,65536)==256,
		"64 MiB mke2fs geometry reserves 256 GDT blocks");
	check(ext4_profile_reserved_gdt_blocks(4096,64,32768,0,262144)==127,
		"1 GiB mke2fs geometry reserves 127 GDT blocks");
	check(ext4_profile_reserved_gdt_blocks(4096,64,32768,0,4194304)==1024,
		"large mke2fs geometry caps the GDT reservation at one pointer block");
	check(ext4_profile_reserved_gdt_blocks(4096,64,32768,0,0x100000000ULL)==0,
		"filesystems beyond the 32-bit block limit reserve no online-growth GDT");
	check(ext4_profile_reserved_gdt_blocks(0,64,32768,0,262144)==0,
		"invalid GDT geometry has no reservation");
}

typedef struct metadata_count_disk{
	fat_test_disk backing;
	const block_device_operations*backend;
	unsigned reads;
	bool fail_read;
}metadata_count_disk;

static int metadata_count_submit(gendisk*disk,bio*request){
	metadata_count_disk*fixture=container_of((fat_test_disk*)disk->private,metadata_count_disk,backing);
	if(request->op==BIO_READ){
		fixture->reads++;
		if(fixture->fail_read)return EIO;
	}
	return fixture->backend->submit(disk,request);
}

static int metadata_count_flush(gendisk*disk){
	metadata_count_disk*fixture=container_of((fat_test_disk*)disk->private,metadata_count_disk,backing);
	return fixture->backend->flush?fixture->backend->flush(disk):ENOTSUP;
}

static const block_device_operations metadata_count_ops={
	.submit=metadata_count_submit,.flush=metadata_count_flush,
};

static int enlarge_fat12_fixture(fat_test_disk*disk){
	uint8_t*boot=malloc(BLOCK_SECTOR_SIZE),*reserved=malloc(BLOCK_SECTOR_SIZE);
	int r=ENOMEM;
	if(!boot||!reserved)goto out;
	r=blk_read(&disk->disk,0,boot,BLOCK_SECTOR_SIZE);
	if(r)goto out;
	if((r=blk_read(&disk->disk,1,reserved,BLOCK_SECTOR_SIZE)))goto out;
	/* 4069 data clusters retain FAT12 while entry2730 straddles4KiB. */
	disk->disk.capacity=4096;
	fat_put_le16(boot+19,4096);
	fat_put_le16(boot+22,12);
	if((r=blk_write(&disk->disk,0,boot,BLOCK_SECTOR_SIZE)))goto out;
	if((r=blk_write(&disk->disk,13,reserved,BLOCK_SECTOR_SIZE)))goto out;
	memzero(reserved,BLOCK_SECTOR_SIZE);
	r=blk_write(&disk->disk,4,reserved,BLOCK_SECTOR_SIZE);
out:
	free(reserved);
	free(boot);
	return r;
}

static __attribute__((noinline)) int allocation_read_suite(fat_kind kind,unsigned fail_after){
	metadata_count_disk*fixture=fixture_alloc(sizeof(*fixture),&fail_after);
	fat_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	file*fo=NULL;
	file_metadata*metadata=fixture_alloc(sizeof(*metadata),&fail_after);
	int allocation_error=ENOMEM;
	if(!fixture||!mount||!metadata)goto out;
	allocation_error=0;
	if(!check(!fat_test_disk_init(&fixture->backing,kind),"initialize allocation read-count fixture"))goto out;
	if(kind==FAT_KIND_12&&!check(!enlarge_fat12_fixture(&fixture->backing),"prepare FAT12 entry crossing the read-window boundary"))goto out;
	if(!check(!fat_test_mount_open(&fixture->backing,mount),"mount allocation read-count fixture"))goto out;
	if(!check(!fat_test_create(mount->root,"chain.bin",&fo),"create allocation-chain metadata fixture"))goto out;
	size_t acl_len=0;
	check(file_get_acl(fo,ACL_TYPE_ACCESS,NULL,0,&acl_len)==EOPNOTSUPP,
		"FAT reports access ACLs as unsupported");
	check(file_get_acl(mount->root,ACL_TYPE_DEFAULT,NULL,0,&acl_len)==EOPNOTSUPP,
		"FAT reports default ACLs as unsupported");
	fat_node*node=fat_file_node(fo);
	fat_super*sb=node->sb;
	uint32_t first=kind==FAT_KIND_12?2730:kind==FAT_KIND_16?2047:3;
	uint32_t count=kind==FAT_KIND_32?1024:128;
	uint32_t eoc=kind==FAT_KIND_12?0x0fff:kind==FAT_KIND_16?0xffff:0x0fffffff;
	int r=0;
	mutex_lock(&sb->lock);
	for(uint32_t i=0;i<count&&!r;i++)r=fat_entry_set(sb,first+i,i==count-1?eoc:first+i+1);
	node->start=first,node->size=count*sb->bytes_per_sector;
	if(!r)r=fat_dir_update(node);
	mutex_unlock(&sb->lock);
	if(!check(!r,"prepare chain spanning FAT sectors and read windows"))goto out;
	fixture->backend=fixture->backing.disk.ops;
	fixture->backing.disk.ops=&metadata_count_ops;
	check(!fat_file_get_metadata(fo,metadata)&&metadata->allocated_size==(uint64_t)count*sb->bytes_per_sector,
		"batched metadata preserves exact physical allocation and packed FAT entries");
	check(fixture->reads<=3,"long allocation query uses at most three block reads including the directory entry");
	mutex_lock(&sb->lock);
	r=fat_entry_set(sb,first+count/2-1,eoc);
	node->size=count/2*sb->bytes_per_sector;
	if(!r)r=fat_dir_update(node);
	mutex_unlock(&sb->lock);
	fixture->reads=0;
	check(!r&&!fat_file_get_metadata(fo,metadata)&&metadata->allocated_size==(uint64_t)(count/2)*sb->bytes_per_sector,
		"a later metadata query observes chain changes instead of stale cached entries");
	check(fixture->reads<=3,"updated chain keeps bounded block read count");
	fixture->reads=0;
	fixture->fail_read=true;
	check(!fat_file_get_metadata(fo,metadata)&&metadata->allocated_size==(uint64_t)(count/2)*sb->bytes_per_sector&&
		!fixture->reads,"warm allocation metadata needs no backend read");
	fixture->fail_read=false;
	/* A backing write forces the next table lookup to refill this sector. */
	uint8_t sector[BLOCK_SECTOR_SIZE];
	size_t entry=kind==FAT_KIND_12?first+first/2:first*(kind==FAT_KIND_16?2:4);
	sector_t at=sb->first_fat_sector+entry/BLOCK_SECTOR_SIZE;
	mutex_lock(&sb->lock);
	r=fat_flush_media(sb);
	if(!r)r=blk_read(sb->disk,at,sector,sizeof(sector));
	if(!r)r=blk_write_owner(sb->disk,at,sector,sizeof(sector),sb);
	mutex_unlock(&sb->lock);
	/* The async raw-write invalidation can defer while its folio is locked. */
	buffer_written_flush(sb->disk);
	fixture->reads=0;
	fixture->fail_read=true;
	int metadata_r=fat_file_get_metadata(fo,metadata);
	if(r||metadata_r!=EIO||metadata->allocated_size||fixture->reads!=1)
		log_error("FAT metadata read failure: write=%d read=%d allocated=%u backend_reads=%u",
			r,metadata_r,metadata->allocated_size!=0,fixture->reads);
	check(!r&&metadata_r==EIO&&metadata->allocated_size==0&&fixture->reads==1,
		"table read failures propagate without fabricated allocation");
	fixture->fail_read=false;
	mutex_lock(&sb->lock);
	r=fat_entry_set(sb,first+count/2-1,first);
	mutex_unlock(&sb->lock);
	check(!r&&fat_file_get_metadata(fo,metadata)==ELOOP,"batched traversal still rejects cyclic allocation chains");
out:
	if(fixture&&fixture->backend)fixture->backing.disk.ops=fixture->backend;
	if(fo)file_unref(fo);
	if(mount&&mount->fs)fat_test_mount_close(mount);
	if(fixture)fat_test_disk_destroy(&fixture->backing);
	free(metadata);
	free(mount);
	free(fixture);
	return allocation_error;
}

static int mount_open(fs_driver*driver,gendisk*disk,fat_test_mount*mount,
const char*options){
	int r;
	memzero(mount,sizeof(*mount));
	if(!(mount->fs=filesystem_new()))RET(ENOMEM);
	mount->fs->drv=driver;
	mount->fs->source=disk;
	mount->fs->anonymous=true;
	if(options)strlcpy(mount->fs->mount_options,options,
		sizeof(mount->fs->mount_options));
	if(!(mount->root=file_new())){
		if(!selftest_filesystem_release(mount->fs))check(false,"release a volume without a root");
		mount->fs=NULL;
		RET(ENOMEM);
	}
	mount->root->fs=filesystem_ref(mount->fs);
	mount->root->type=FILE_FOLDER;
	mount->root->flags=FILE_RW;
	r=driver->fs_mount(mount->fs,mount->root);
	if(r){
		file_unref(mount->root);
		if(!selftest_filesystem_release(mount->fs))check(false,"release a volume which did not mount");
		memzero(mount,sizeof(*mount));
	}
	return r;
}

static void mount_close_with(fat_test_mount*mount,bool(*release)(filesystem*fs)){
	if(!mount)return;
	if(mount->root)file_unref(mount->root);
	if(mount->fs)
		(void)writeback_global_sync_scope(mount->fs);
	if(mount->fs&&!release(mount->fs))check(false,"release a test volume");
	memzero(mount,sizeof(*mount));
}

static void mount_close(fat_test_mount*mount){
	mount_close_with(mount,selftest_filesystem_release);
}

/* A volume which did not release still uses its disk, so both are kept. */
static void metadata_disk_free(fat_test_disk*disk){
	if(!disk)return;
	if(blk_claimed(&disk->disk)){
		check(false,"keep the disk of a volume which did not release");
		return;
	}
	fat_test_disk_destroy(disk);
	free(disk);
}

static file_metadata metadata_request(bool readonly){
	file_metadata metadata={
		.fields=FILE_METADATA_ALL&~FILE_METADATA_ALLOCATION,
		.mode=readonly?0444:0666,
		.times={
			.access=1709208001,
			.access_nsec=123456789,
			.modify=1709294403,
			.modify_nsec=234567890,
		},
		.birth=1709208001,
		.birth_nsec=345678901,
		.attributes=FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM|FILE_ATTRIBUTE_ARCHIVE,
	};
	if(readonly)metadata.attributes|=FILE_ATTRIBUTE_READ_ONLY;
	return metadata;
}

static bool expect_unchanged(file*fo,const file_metadata*metadata,int expected,const char*description){
	file_metadata before,after;
	int preflight,set_result;
	if(file_get_metadata(fo,&before)!=0)return check(false,"snapshot before rejected metadata update");
	preflight=file_check_metadata(fo,metadata);
	set_result=file_set_metadata(fo,metadata);
	return check(
		preflight==expected&&set_result==expected&&file_get_metadata(fo,&after)==0&&!memcmp(&before,&after,sizeof(before)),
		description
	);
}

static void invalid_requests(file*fo){
	file_metadata invalid=metadata_request(false);
	invalid.times.modify_nsec=1000000000;
	expect_unchanged(fo,&invalid,EINVAL,"invalid nanoseconds never partially update mode or other timestamps");
	invalid=metadata_request(false);
	invalid.fields|=(file_metadata_field)(1U<<31);
	expect_unchanged(fo,&invalid,EINVAL,"unknown metadata fields never mutate the inode");
	invalid=metadata_request(false);
	invalid.attributes|=(file_attribute)(1U<<31);
	expect_unchanged(fo,&invalid,EINVAL,"unknown attributes never mutate the inode");
	invalid=metadata_request(false);
	invalid.mode=S_IFREG|0644;
	expect_unchanged(fo,&invalid,EINVAL,"mode updates cannot change the inode type");
	invalid=metadata_request(false);
	invalid.attributes|=FILE_ATTRIBUTE_READ_ONLY;
	expect_unchanged(fo,&invalid,EINVAL,"conflicting permission and read-only attribute requests fail atomically");
	invalid=metadata_request(false);
	invalid.fields=FILE_METADATA_ALLOCATION;
	invalid.allocated_size=PAGE_SIZE;
	expect_unchanged(fo,&invalid,ENOTSUP,"allocated storage size is read-only metadata");
}

static void acl_cap_suite(void){
	struct{
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[5];
	}acl={.header={.a_version=POSIX_ACL_XATTR_VERSION},.entries={
		{ACL_USER_OBJ,6,ACL_UNDEFINED_ID},{ACL_USER,4,2000},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},{ACL_MASK,4,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	}};
	fat_test_mount mount={0};
	file*fo=NULL;
	task*t=task_current();
	uid_t uid=t->euid;
	uint64_t caps=t->cap_effective;
	size_t len=0;
	fs_driver*driver=fs_driver_lookup("tmpfs");
	if(!check(driver&&!mount_open(driver,NULL,&mount,NULL),"open ACL capability fixture"))goto out;
	if(!check(!file_create(mount.root,&fo,"acl-caps",FILE_RW,0600)&&
		!file_chown(fo,1000,1000),"create ACL fixture with different owner"))goto out;
	t->euid=0;t->cap_effective=0;
	int denied=file_set_acl(fo,ACL_TYPE_ACCESS,&acl,sizeof(acl));
	t->euid=1234;t->cap_effective=1ULL<<NS_CAP_FOWNER;
	int allowed=file_set_acl(fo,ACL_TYPE_ACCESS,&acl,sizeof(acl));
	int read_result=file_get_acl(fo,ACL_TYPE_ACCESS,NULL,0,&len);
	t->euid=0;t->cap_effective=0;
	int read_denied=file_permission(fo,PERM_READ);
	int remove_denied=file_set_acl(fo,ACL_TYPE_ACCESS,NULL,0);
	t->euid=1234;t->cap_effective=1ULL<<NS_CAP_DAC_OVERRIDE;
	int read_allowed=file_permission(fo,PERM_READ);
	t->euid=1234;t->cap_effective=1ULL<<NS_CAP_FOWNER;
	int remove_allowed=file_set_acl(fo,ACL_TYPE_ACCESS,NULL,0);
	t->euid=uid;t->cap_effective=caps;
	check(denied==EPERM&&remove_denied==EPERM,"uid zero without CAP_FOWNER cannot set or remove another owner's ACL");
	check(read_denied==EACCES&&!read_allowed,"ACL reads require DAC permission or CAP_DAC_OVERRIDE");
	check(!allowed&&!read_result&&len==sizeof(acl)&&!remove_allowed,
		"non-owner CAP_FOWNER can set and remove an ACL");
out:
	t->euid=uid;t->cap_effective=caps;
	if(fo)file_unref(fo);
	mount_close(&mount);
}

static void tmpfs_suite(void){
	fat_test_mount mount={0};
	file*fo=NULL,*other=NULL;
	file_metadata expected=metadata_request(true),actual,invalid;
	char label[FILE_NAME_MAX];
	fs_driver*driver=fs_driver_lookup("tmpfs");
	if(!check(driver&&mount_open(driver,NULL,&mount,NULL)==0,"open isolated tmpfs metadata fixture"))goto out;
	if(!check(file_create(mount.root,&fo,"metadata",FILE_RW,0666)==0,"create tmpfs metadata file"))goto out;
	check(file_pwrite(fo,3*PAGE_SIZE+13,"x",1)==0,"create sparse tmpfs metadata fixture");
	check(
		file_get_metadata(fo,&actual)==0&&actual.allocated_size==PAGE_SIZE&&actual.fields&FILE_METADATA_ALLOCATION,
		"tmpfs physical size counts allocated pages rather than sparse logical size"
	);
	check(file_check_metadata(fo,&expected)==0,"tmpfs preflight accepts all supported metadata fields");
	check(file_set_metadata(fo,&expected)==0,"tmpfs persists mode, attributes and independent timestamps");
	file_unref(fo);
	fo=NULL;
	if(!check(file_lookup(mount.root,&fo,"metadata",FILE_READ)==0,"reopen tmpfs metadata file"))goto out;
	check(
		file_get_metadata(fo,&actual)==0&&actual.fields==FILE_METADATA_ALL&&
		actual.settable==(FILE_METADATA_ALL&~FILE_METADATA_ALLOCATION)&&
		actual.mode==expected.mode&&actual.attributes==expected.attributes&&actual.times.access==expected.times.access&&
		actual.times.access_nsec==expected.times.access_nsec&&actual.times.modify==expected.times.modify&&
		actual.times.modify_nsec==expected.times.modify_nsec&&actual.birth==expected.birth&&actual.birth_nsec==expected.birth_nsec,
		"tmpfs metadata survives dropping every open file handle"
	);
	task*t=task_current();
	uint32_t uid=t->euid;
	uint64_t caps=t->cap_effective;
	t->euid=1,t->cap_effective=0;
	int access=file_open(mount.root,&other,"metadata",FILE_WRITE);
	t->euid=uid,t->cap_effective=caps;
	check(access==EACCES&&!other,"reopened read-only tmpfs mode refuses write access");
	if(other)file_unref(other),other=NULL;
	invalid_requests(fo);
	invalid=metadata_request(false);
	mount.fs->mount_flags|=MS_RDONLY;
	expect_unchanged(fo,&invalid,EROFS,"read-only tmpfs mount rejects inode metadata writes");
	check(filesystem_set_label(mount.fs,"blocked")==EROFS,"read-only tmpfs mount rejects label updates");
	mount.fs->mount_flags&=~MS_RDONLY;
	expected=metadata_request(false);
	check(file_set_metadata(fo,&expected)==0,"read-only inode attributes can be cleared through persistent metadata");
	check(file_open(mount.root,&other,"metadata",FILE_WRITE)==0,"clearing read-only metadata restores write access after reopening");
	if(other)file_unref(other),other=NULL;
	check(filesystem_set_label(mount.fs,"tmpfs metadata label")==0,"set tmpfs volume label");
	check(filesystem_get_label(mount.fs,label,sizeof(label))==0&&!strcmp(label,"tmpfs metadata label"),"tmpfs label is shared filesystem state");
	check(filesystem_get_label(mount.fs,label,2)==ENOSPC,"short label buffer returns an error");
out:
	if(other)file_unref(other);
	if(fo)file_unref(fo);
	mount_close(&mount);
}

static int fat_boot_labels(fat_test_disk*disk,fat_kind kind){
	uint8_t*boot=malloc(BLOCK_SECTOR_SIZE);
	int r=ENOMEM;
	if(!boot)goto out;
	r=blk_read(&disk->disk,0,boot,BLOCK_SECTOR_SIZE);
	if(r)goto out;
	if(kind==FAT_KIND_32){
		boot[66]=0x29;
		memcpy(boot+71,"NO NAME    ",11);
		fat_put_le16(boot+50,6);
		if((r=blk_write(&disk->disk,6,boot,BLOCK_SECTOR_SIZE)))goto out;
	}else{
		boot[38]=0x29;
		memcpy(boot+43,"NO NAME    ",11);
	}
	r=blk_write(&disk->disk,0,boot,BLOCK_SECTOR_SIZE);
out:
	free(boot);
	return r;
}

static __attribute__((noinline)) int fat_suite(fat_kind kind,unsigned fail_after){
	fat_test_disk*disk=fixture_alloc(sizeof(*disk),&fail_after);
	fat_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	file*fo=NULL;
	file_metadata*expected=fixture_alloc(sizeof(*expected),&fail_after);
	file_metadata*actual=fixture_alloc(sizeof(*actual),&fail_after);
	file_metadata*invalid=fixture_alloc(sizeof(*invalid),&fail_after);
	char*label=fixture_alloc(32,&fail_after);
	char*name=fixture_alloc(FILE_NAME_MAX,&fail_after);
	char*boot=fixture_alloc(BLOCK_SECTOR_SIZE,&fail_after);
	unsigned offset=kind==FAT_KIND_32?71:43;
	int allocation_error=ENOMEM;
	if(!disk||!mount||!expected||!actual||!invalid||!label||!name||!boot)goto out;
	allocation_error=0;
	*expected=metadata_request(true);
	expected->fields&=(file_metadata_field)~FILE_METADATA_MODE;
	memzero(label,32);
	memzero(name,FILE_NAME_MAX);
	memzero(boot,BLOCK_SECTOR_SIZE);
	if(!check(fat_test_disk_init(disk,kind)==0&&fat_boot_labels(disk,kind)==0,"initialize FAT metadata image and BPB labels"))goto out;
	if(!check(mount_open(&fat_driver,&disk->disk,mount,NULL)==0,"mount isolated FAT metadata image"))goto out;
	if(!check(file_create(mount->root,&fo,"META.TXT",FILE_RW,0666)==0,"create FAT metadata file"))goto out;
	check(file_pwrite(fo,2*BLOCK_SECTOR_SIZE+13,"x",1)==0,"allocate FAT data chain across three clusters");
	check(
		file_get_metadata(fo,actual)==0&&actual->allocated_size==3*BLOCK_SECTOR_SIZE&&actual->fields&FILE_METADATA_ALLOCATION,
		"FAT physical size counts every cluster in the allocated chain"
	);
	check(file_set_metadata(fo,expected)==0,"set FAT attributes and representable timestamps");
	invalid_requests(fo);
	*invalid=metadata_request(false);
	invalid->fields&=(file_metadata_field)~FILE_METADATA_MODE;
	invalid->birth=315532799;
	expect_unchanged(fo,invalid,EOVERFLOW,"pre-1980 FAT creation time rejects the complete update");
	*invalid=metadata_request(false);
	invalid->fields&=(file_metadata_field)~FILE_METADATA_MODE;
	invalid->times.modify=4354819200LL;
	expect_unchanged(fo,invalid,EOVERFLOW,"post-2107 FAT modification time rejects the complete update");
	*invalid=metadata_request(false);
	invalid->mode=0644;
	expect_unchanged(fo,invalid,EPERM,"FAT refuses to persist POSIX permission bits");
	check(filesystem_set_label(mount->fs,"META VOLUME")==0,"persist FAT volume label");
	check(filesystem_set_label(mount->fs,"label too long")==ENAMETOOLONG,"oversize FAT labels are rejected");
	check(filesystem_set_label(mount->fs,"bad/label")==EINVAL,"illegal FAT volume label characters are rejected");
	check(filesystem_set_label(mount->fs,"\xc3\xa9")==ENOTSUP,"unsupported FAT label encoding is explicitly rejected");
	check(filesystem_get_label(mount->fs,label,32)==0&&!strcmp(label,"META VOLUME"),"rejected FAT labels leave the prior label intact");
	size_t pos=0;
	check(
		file_readdir(mount->root,&pos,name,FILE_NAME_MAX)==0&&!strcmp(name,"META.TXT")&&
		file_readdir(mount->root,&pos,name,FILE_NAME_MAX)==ENOENT,
		"FAT volume-label entry never appears in directory enumeration"
	);
	check(blk_read(&disk->disk,0,boot,BLOCK_SECTOR_SIZE)==0&&!memcmp(boot+offset,"META VOLUME",11),"FAT primary BPB label matches root label entry");
	if(kind==FAT_KIND_32)
		check(blk_read(&disk->disk,6,boot,BLOCK_SECTOR_SIZE)==0&&!memcmp(boot+offset,"META VOLUME",11),"FAT32 backup BPB label matches root label entry");
	file_unref(fo);
	fo=NULL;
	mount_close(mount);
	if(!check(mount_open(&fat_driver,&disk->disk,mount,NULL)==0,"remount persisted FAT metadata image"))goto out;
	if(!check(file_lookup(mount->root,&fo,"META.TXT",FILE_READ)==0,"reopen FAT metadata file after remount"))goto out;
	check(
		file_get_metadata(fo,actual)==0&&actual->fields==FILE_METADATA_ALL&&actual->mode==0444&&actual->attributes==expected->attributes&&
		actual->allocated_size==3*BLOCK_SECTOR_SIZE&&
		actual->times.access==1709164800&&actual->times.access_nsec==0&&actual->times.modify==1709294402&&actual->times.modify_nsec==0&&
		actual->birth==expected->birth&&actual->birth_nsec==340000000,
		"FAT remount preserves attributes and DOS date/timestamp granularity"
	);
	check(filesystem_get_label(mount->fs,label,32)==0&&!strcmp(label,"META VOLUME"),"FAT label survives remount");
	mount->fs->mount_flags|=MS_RDONLY;
	*invalid=metadata_request(false);
	expect_unchanged(fo,invalid,EROFS,"read-only FAT mount refuses metadata changes");
	check(filesystem_set_label(mount->fs,"blocked")==EROFS,"read-only FAT mount refuses label changes");
	mount->fs->mount_flags&=~MS_RDONLY;
	check(
		filesystem_set_label(mount->fs,"")==0&&filesystem_get_label(mount->fs,label,32)==0&&!label[0],
		"clear FAT label without exposing label as a file"
	);
out:
	if(fo)file_unref(fo);
	if(mount)mount_close(mount);
	metadata_disk_free(disk);
	free(boot);
	free(name);
	free(label);
	free(invalid);
	free(actual);
	free(expected);
	free(mount);
	return allocation_error;
}

static int ext_image(fat_test_disk*disk,unsigned inode_size){
	uint8_t*raw=malloc(1024);
	unsigned inode_blocks=32*inode_size/1024,root_block=5+inode_blocks,i;
	int r=ENOMEM;
	if(!raw)return r;
	memzero(raw,1024);
	if((r=fat_test_disk_init(disk,FAT_KIND_12)))goto out;
	fat_test_disk_destroy(disk);
	disk->disk.capacity=128;
	strlcpy(disk->disk.name,"ext-metadata-test",sizeof(disk->disk.name));
	memzero(raw,1024);
	ext_put_le32(raw,32);
	ext_put_le32(raw+4,64);
	ext_put_le32(raw+12,63-root_block);
	ext_put_le32(raw+16,22);
	ext_put_le32(raw+20,1);
	ext_put_le32(raw+32,63);
	ext_put_le32(raw+40,32);
	ext_put_le16(raw+56,EXT_MAGIC);
	ext_put_le16(raw+58,EXT_VALID_FS);
	ext_put_le32(raw+76,1);
	ext_put_le32(raw+84,11);
	ext_put_le16(raw+88,(uint16_t)inode_size);
	ext_put_le32(raw+96,EXT_INCOMPAT_FILETYPE);
	if((r=blk_write(&disk->disk,2,raw,1024)))goto out;
	memzero(raw,1024);
	ext_put_le32(raw,3);
	ext_put_le32(raw+4,4);
	ext_put_le32(raw+8,5);
	ext_put_le16(raw+12,(uint16_t)(63-root_block));
	ext_put_le16(raw+14,22);
	ext_put_le16(raw+16,1);
	if((r=blk_write(&disk->disk,4,raw,1024)))goto out;
	memzero(raw,1024);
	for(i=0;i<root_block;i++)raw[i>>3]|=(uint8_t)(1U<<(i&7));
	for(i=63;i<1024U*8;i++)raw[i>>3]|=(uint8_t)(1U<<(i&7));
	if((r=blk_write(&disk->disk,6,raw,1024)))goto out;
	memset(raw,0xff,1024);
	for(i=10;i<32;i++)raw[i>>3]&=(uint8_t)~(1U<<(i&7));
	if((r=blk_write(&disk->disk,8,raw,1024)))goto out;
	memzero(raw,1024);
	ext_put_le16(raw+inode_size,S_IFDIR|0755);
	ext_put_le32(raw+inode_size+4,1024);
	ext_put_le16(raw+inode_size+26,2);
	ext_put_le32(raw+inode_size+28,2);
	ext_put_le32(raw+inode_size+40,root_block);
	if(inode_size>128)ext_put_le16(raw+inode_size+128,32);
	if((r=blk_write(&disk->disk,10,raw,1024)))goto out;
	memzero(raw,1024);
	ext_put_le32(raw,EXT_ROOT_INO);
	ext_put_le16(raw+4,12);
	raw[6]=1;
	raw[7]=EXT_FT_DIR;
	raw[8]='.';
	ext_put_le32(raw+12,EXT_ROOT_INO);
	ext_put_le16(raw+16,1024-12);
	raw[18]=2;
	raw[19]=EXT_FT_DIR;
	raw[20]=raw[21]='.';
	r=blk_write(&disk->disk,root_block*2,raw,1024);
out:
	free(raw);
	return r;
}

#define EXT_JOURNAL_BLOCK 40U
#define EXT_JOURNAL_BLOCKS 16U
#define EXT_ROOT_BLOCK 13U

static void ext_put_be32_at(uint8_t*raw,uint32_t value){
	ext_put_le32(raw,__builtin_bswap32(value));
}

static uint32_t ext_get_be32_at(const uint8_t*raw){
	return __builtin_bswap32(ext_get_le32(raw));
}

// add a journal to a 256 byte inode ext_image(): blocks 40-55, indirect block 56
static int ext_image_journal(fat_test_disk*disk){
	uint8_t*raw=malloc(1024);
	uint8_t*inode;
	int r=ENOMEM;
	if(!raw)return r;
	if((r=blk_read(&disk->disk,2,raw,1024)))goto out;
	ext_put_le32(raw+12,ext_get_le32(raw+12)-(EXT_JOURNAL_BLOCKS+1));
	ext_put_le32(raw+92,EXT_COMPAT_HAS_JOURNAL);
	ext_put_le32(raw+224,8);
	if((r=blk_write(&disk->disk,2,raw,1024)))goto out;
	if((r=blk_read(&disk->disk,4,raw,1024)))goto out;
	ext_put_le16(raw+12,(uint16_t)(ext_get_le16(raw+12)-(EXT_JOURNAL_BLOCKS+1)));
	if((r=blk_write(&disk->disk,4,raw,1024)))goto out;
	if((r=blk_read(&disk->disk,6,raw,1024)))goto out;
	for(unsigned i=EXT_JOURNAL_BLOCK;i<=EXT_JOURNAL_BLOCK+EXT_JOURNAL_BLOCKS;i++)
		raw[(i-1)>>3]|=(uint8_t)(1U<<((i-1)&7));
	if((r=blk_write(&disk->disk,6,raw,1024)))goto out;
	if((r=blk_read(&disk->disk,12,raw,1024)))goto out;
	inode=raw+3*256;
	ext_put_le16(inode,S_IFREG|0600);
	ext_put_le32(inode+4,EXT_JOURNAL_BLOCKS*1024);
	ext_put_le16(inode+26,1);
	ext_put_le32(inode+28,(EXT_JOURNAL_BLOCKS+1)*2);
	for(unsigned i=0;i<12;i++)ext_put_le32(inode+40+i*4,EXT_JOURNAL_BLOCK+i);
	ext_put_le32(inode+88,EXT_JOURNAL_BLOCK+EXT_JOURNAL_BLOCKS);
	ext_put_le16(inode+128,32);
	if((r=blk_write(&disk->disk,12,raw,1024)))goto out;
	memzero(raw,1024);
	for(unsigned i=12;i<EXT_JOURNAL_BLOCKS;i++)
		ext_put_le32(raw+(i-12)*4,EXT_JOURNAL_BLOCK+i);
	if((r=blk_write(&disk->disk,(EXT_JOURNAL_BLOCK+EXT_JOURNAL_BLOCKS)*2,raw,1024)))goto out;
	memzero(raw,1024);
	ext_put_be32_at(raw,0xc03b3998U);
	ext_put_be32_at(raw+4,4);
	ext_put_be32_at(raw+12,1024);
	ext_put_be32_at(raw+16,EXT_JOURNAL_BLOCKS);
	ext_put_be32_at(raw+20,1);
	ext_put_be32_at(raw+24,1);
	r=blk_write(&disk->disk,EXT_JOURNAL_BLOCK*2,raw,1024);
out:
	free(raw);
	return r;
}

typedef struct ext_create_watch{
	fat_test_disk backing;
	const block_device_operations*backend;
	bool published,journaled,wrong;
	uint16_t uid,gid;
}ext_create_watch;

// what a crash now would leave in a block: a committed journal copy wins over home
static bool ext_watch_recover(ext_create_watch*watch,uint32_t home,uint8_t*data,
	uint8_t*raw,bool*journaled){
	uint32_t pos,sequence,copy=0;
	*journaled=false;
	if(fat_test_image_read(&watch->backing,(uint64_t)home*1024,data,1024))return false;
	if(fat_test_image_read(&watch->backing,EXT_JOURNAL_BLOCK*1024,raw,1024))return false;
	sequence=ext_get_be32_at(raw+24);
	pos=ext_get_be32_at(raw+28);
	while(pos&&pos<EXT_JOURNAL_BLOCKS){
		if(fat_test_image_read(&watch->backing,(uint64_t)(EXT_JOURNAL_BLOCK+pos)*1024,
			raw,1024))return false;
		if(ext_get_be32_at(raw)!=0xc03b3998U||ext_get_be32_at(raw+8)!=sequence)break;
		if(ext_get_be32_at(raw+4)==2){
			*journaled=copy!=0;
			return !copy||!fat_test_image_read(&watch->backing,
				(uint64_t)(EXT_JOURNAL_BLOCK+copy)*1024,data,1024);
		}
		if(ext_get_be32_at(raw+4)!=1)break;
		pos++;
		for(size_t tag=12;tag+8<=1024;tag+=8){
			if(ext_get_be32_at(raw+tag)==home)copy=pos;
			pos++;
			if(raw[tag+7]&8)break;
		}
	}
	return true;
}

static void ext_watch_check(ext_create_watch*watch){
	static const char name[]="atomic-owner";
	uint8_t*data=malloc(3*1024),*table,*raw;
	bool dir_journaled,inode_journaled;
	if(!data){watch->wrong=true;return;}
	table=data+1024,raw=data+2048;
	if(!ext_watch_recover(watch,EXT_ROOT_BLOCK,data,raw,&dir_journaled)){
		watch->wrong=true;
		goto out;
	}
	for(size_t at=0;at+8+sizeof(name)-1<=1024;){
		uint32_t ino=ext_get_le32(data+at);
		uint16_t length=ext_get_le16(data+at+4);
		if(ino&&ino<=32&&data[at+6]==sizeof(name)-1&&
			!memcmp(data+at+8,name,sizeof(name)-1)){
			uint8_t*inode=table+(ino-1)%4*256;
			watch->published=true;
			if(!ext_watch_recover(watch,5+(ino-1)/4,table,raw,&inode_journaled)||
				ext_get_le16(inode+2)!=watch->uid||ext_get_le16(inode+24)!=watch->gid)
				watch->wrong=true;
			else if(dir_journaled&&inode_journaled)watch->journaled=true;
			break;
		}
		if(length<8)break;
		at+=length;
	}
out:
	free(data);
}

static int ext_create_watch_submit(gendisk*disk,bio*request){
	ext_create_watch*watch=container_of((fat_test_disk*)disk->private,ext_create_watch,backing);
	bool write=request->op==BIO_WRITE;
	int r=watch->backend->submit(disk,request);
	// after every write, a name that would survive a crash must have its owner
	if(write)ext_watch_check(watch);
	return r;
}

// the journal refuses to commit without the backend's flush
static int ext_create_watch_flush(gendisk*disk){
	ext_create_watch*watch=container_of((fat_test_disk*)disk->private,ext_create_watch,backing);
	return watch->backend->flush(disk);
}

static const block_device_operations ext_create_watch_ops={
	.submit=ext_create_watch_submit,
	.flush=ext_create_watch_flush,
};

static void ext_create_owner_suite(void)
{
	ext_create_watch *watch = zalloc(sizeof(*watch));
	fat_test_mount mount = {0};
	file *fo = NULL;
	task *current = task_current();
	uid_t saved_uid;
	gid_t saved_gid;
	int r;

	if (!check(watch != NULL, "allocate ext creator fixture"))
		return;
	if (!check(current != NULL, "obtain creator credentials")) {
		free(watch);
		return;
	}
	if (!check(!ext_image(&watch->backing, 256) &&
			!ext_image_journal(&watch->backing),
			"prepare ext creator fixture"))
		goto out;
	if (!check(!mount_open(&ext4_driver, &watch->backing.disk, &mount, "rw"),
			"mount ext creator fixture"))
		goto out;
	if (!check(!file_chmod(mount.root, 0777),
			"allow unprivileged ext creation"))
		goto out;
	watch->backend = watch->backing.disk.ops;
	saved_uid = current->euid;
	saved_gid = current->egid;
	// a setgid parent takes the group away from the caller
	for (unsigned i = 0; i < 6; i++) {
		static const char *const message[] = {
			"ext publishes new inode with final owner and group",
			"ext publishes a symlink with final owner and group",
			"ext publishes a directory with final owner and group",
			"ext publishes a setgid child inode with its group",
			"ext publishes a setgid child symlink with its group",
			"ext publishes a setgid child directory with its group",
		};
		if (i == 3 && !check(!file_chown(mount.root, 0, 2000) &&
				!file_chmod(mount.root, 02777),
				"make the ext creator parent setgid"))
			goto out;
		watch->published = watch->journaled = watch->wrong = false;
		watch->uid = 1000;
		watch->gid = i < 3 ? 1001 : 2000;
		watch->backing.disk.ops = &ext_create_watch_ops;
		current->euid = 1000;
		current->egid = 1001;
		if (i % 3 == 1)
			r = file_symlink(mount.root, &fo, "atomic-owner", "target");
		else
			r = file_create(mount.root, &fo, "atomic-owner",
				i % 3 ? FILE_DIR | FILE_READ : FILE_RW,
				i % 3 ? 0755 : 0644);
		current->euid = saved_uid;
		current->egid = saved_gid;
		watch->backing.disk.ops = watch->backend;
		check(!r && watch->published && watch->journaled && !watch->wrong,
			message[i]);
		if (fo) {
			check(!file_remove(fo), "remove ext creator fixture");
			file_unref(fo);
			fo = NULL;
		}
	}
	ext_put_le32(ext_file_super(mount.root)->raw_super + 72, 1);
	current->euid = 70000;
	r = file_create(mount.root, &fo, "atomic-owner", FILE_RW, 0644);
	current->euid = saved_uid;
	ext_put_le32(ext_file_super(mount.root)->raw_super + 72, 0);
	check(r == EOVERFLOW && !fo &&
		file_lookup(mount.root, &fo, "atomic-owner", FILE_READ) == ENOENT,
		"unrepresentable ext owner fails without publishing a name");
out:
	if (fo)
		file_unref(fo);
	mount_close(&mount);
	if(blk_claimed(&watch->backing.disk)){
		check(false,"keep the disk of a volume which did not release");
		return;
	}
	fat_test_disk_destroy(&watch->backing);
	free(watch);
}


static __attribute__((noinline)) void ext_xattr_suite(file*fo){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	uint8_t raw[256],saved[256];
	uint64_t offset;
	char value[8];
	size_t length=0;
	if(!check(!sync_mapping_buffers(&sb->buffers)&&
		!buffer_invalidate_buffers(&sb->buffers)&&
		!ext_inode_location(sb,node->ino,&offset,NULL,NULL)&&
		!ext_raw_read(sb,offset,saved,sizeof(saved)),"read ext xattr test inode"))return;
	memcpy(raw,saved,sizeof(raw));
	ext_put_le32(raw+160,EXT_XATTR_MAGIC);
	memzero(raw+164,92);
	raw[164]=8,raw[165]=6;
	ext_put_le16(raw+166,88);
	ext_put_le32(raw+172,4);
	memcpy(raw+180,"auxlabel",8);
	memcpy(raw+252,"test",4);
	if(!check(!ext_raw_write(sb,offset,raw,sizeof(raw))&&
		!buffer_invalidate_buffers(&sb->buffers),"write ext xattr test inode"))return;
	check(!ext_file_getxattr(fo,"security.auxlabel",value,sizeof(value),&length)&&
		length==4&&!memcmp(value,"test",4),"read an inode security xattr");
	raw[188]=3,raw[189]=6;
	ext_put_le32(raw+196,1);
	memcpy(raw+204,"bad",3);
	check(!ext_raw_write(sb,offset,raw,sizeof(raw))&&
		!buffer_invalidate_buffers(&sb->buffers)&&
		ext_file_getxattr(fo,"security.auxlabel",value,sizeof(value),&length)==EIO,
		"reject an overlapping value in a later ext xattr");
	memcpy(raw, saved, sizeof(raw));
	ext_put_le32(raw + 160, EXT_XATTR_MAGIC);
	memzero(raw + 164, 92);
	raw[165] = 2;
	ext_put_le16(raw + 166, 76);
	ext_put_le32(raw + 172, 16);
	ext_put_le32(raw + 240, 1);
	ext_put_le16(raw + 244, ACL_USER_OBJ);
	ext_put_le16(raw + 246, (node->mode >> 6) & 7);
	ext_put_le16(raw + 248, ACL_GROUP_OBJ);
	ext_put_le16(raw + 250, (node->mode >> 3) & 7);
	ext_put_le16(raw + 252, ACL_OTHER);
	ext_put_le16(raw + 254, node->mode & 7);
	if (check(!ext_raw_write(sb, offset, raw, sizeof(raw))&&
		  !buffer_invalidate_buffers(&sb->buffers),
		  "write ext access ACL fixture")) {
		file_metadata metadata = {.fields = FILE_METADATA_MODE, .mode = 0600};
		uint8_t after[sizeof(raw)];
		uint16_t original_mode = node->mode;
		int preflight = ext_file_check_metadata(fo, &metadata);
		int result = ext_file_set_metadata(fo, &metadata);
		check(preflight==EOPNOTSUPP&&result==EOPNOTSUPP&&node->mode==original_mode&&
		      fo->mode==(original_mode&07777)&&!ext_raw_read(sb,offset,after,sizeof(after))&&
		      !memcmp(raw,after,2)&&!memcmp(raw+160,after+160,sizeof(raw)-160),
		      "ext chmod rejects access ACL changes without modifying mode or ACL");
		node->mode = original_mode;
		fo->mode = original_mode & 07777;
	}
	check(!ext_raw_write(sb,offset,saved,sizeof(saved))&&
		!buffer_invalidate_buffers(&sb->buffers),"restore ext xattr test inode");
}

static __attribute__((noinline)) int ext_suite(unsigned inode_size,unsigned fail_after){
	fat_test_disk*disk=fixture_alloc(sizeof(*disk),&fail_after);
	fat_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);

	file*fo=NULL;
	file_metadata*expected=fixture_alloc(sizeof(*expected),&fail_after);
	file_metadata*actual=fixture_alloc(sizeof(*actual),&fail_after);
	file_metadata*invalid=fixture_alloc(sizeof(*invalid),&fail_after);
	char*label=fixture_alloc(32,&fail_after);
	bool extended=inode_size>128;
	int allocation_error=ENOMEM;
	if(!disk||!mount||!expected||!actual||!invalid||!label)goto out;
	allocation_error=0;
	*expected=metadata_request(true);
	expected->attributes=FILE_ATTRIBUTE_READ_ONLY;
	memzero(label,32);
	if(!extended)expected->fields&=~FILE_METADATA_BIRTH;
	if(!check(ext_image(disk,inode_size)==0,"initialize ext metadata fixture with real inode layout"))goto out;
	if(!check(mount_open(&ext4_driver,&disk->disk,mount,"rw")==0,"mount isolated ext metadata image"))goto out;
	if(!check(file_create(mount->root,&fo,"metadata",FILE_RW,0666)==0,"create ext metadata inode"))goto out;
	if(extended)ext_xattr_suite(fo);
	check(file_pwrite(fo,7*1024+13,"x",1)==0,"create sparse ext metadata fixture");
	check(
		file_get_metadata(fo,actual)==0&&actual->allocated_size==1024&&actual->fields&FILE_METADATA_ALLOCATION,
		"ext physical size reads allocated i_blocks rather than sparse logical size"
	);
	check(file_set_metadata(fo,expected)==0,"persist ext mode and independent timestamps");
	*invalid=metadata_request(false);
	invalid->fields=FILE_METADATA_MODE|FILE_METADATA_ATTRIBUTES;
	invalid->attributes=FILE_ATTRIBUTE_HIDDEN;
	expect_unchanged(fo,invalid,ENOTSUP,"unsupported ext DOS attributes fail without changing permissions");
	*invalid=metadata_request(false);
	invalid->fields=FILE_METADATA_MODE|FILE_METADATA_MODIFY;
	invalid->times.modify=extended?15032385536LL:(int64_t)INT32_MAX+1;
	expect_unchanged(fo,invalid,EOVERFLOW,"ext timestamp overflow rejects the complete update");
	if(!extended){
		*invalid=metadata_request(false);
		invalid->fields=FILE_METADATA_MODE|FILE_METADATA_BIRTH;
		expect_unchanged(fo,invalid,ENOTSUP,"128-byte ext inode cannot pretend to persist a birth timestamp");
	}else{
		expected->times.modify=4354819199LL;
		check(file_set_metadata(fo,expected)==0,"extended ext timestamp stores post-2038 epoch bits");
	}
	check(filesystem_set_label(mount->fs,"ext metadata")==0,"persist ext volume label");
	check(filesystem_set_label(mount->fs,"0123456789abcdefg")==ENAMETOOLONG,"oversize ext labels are rejected");
	file_unref(fo);
	fo=NULL;
	mount_close(mount);
	if(!check(mount_open(&ext4_driver,&disk->disk,mount,"rw")==0,"remount ext metadata image"))goto out;
	if(!check(file_lookup(mount->root,&fo,"metadata",FILE_READ)==0,"reopen ext metadata inode after remount"))goto out;
	check(
		file_get_metadata(fo,actual)==0&&actual->mode==0444&&actual->attributes==FILE_ATTRIBUTE_READ_ONLY&&
		actual->allocated_size==1024&&
		actual->times.access==expected->times.access&&actual->times.modify==expected->times.modify&&
		actual->times.access_nsec==(extended?expected->times.access_nsec:0)&&
		actual->times.modify_nsec==(extended?expected->times.modify_nsec:0)&&
		!!(actual->fields&FILE_METADATA_BIRTH)==extended&&
		(!extended||(actual->birth==expected->birth&&actual->birth_nsec==expected->birth_nsec)),
		"ext remount preserves mode, supported epoch/nanosecond fields and genuine birth time"
	);
	check(filesystem_get_label(mount->fs,label,32)==0&&!strcmp(label,"ext metadata"),"ext volume label survives remount");
	mount->fs->mount_flags|=MS_RDONLY;
	*invalid=*expected;
	expect_unchanged(fo,invalid,EROFS,"read-only ext mount refuses metadata updates");
	check(filesystem_set_label(mount->fs,"blocked")==EROFS,"read-only ext mount refuses label updates");
	mount->fs->mount_flags&=~MS_RDONLY;
out:
	if(fo)file_unref(fo);
	if(mount)mount_close(mount);
	metadata_disk_free(disk);
	free(label);
	free(invalid);
	free(actual);
	free(expected);
	free(mount);
	return allocation_error;
}

static void ext_abort_suite(void){
	fat_test_disk*disk=malloc(sizeof(*disk));
	fat_test_mount*mount=malloc(sizeof(*mount));
	file*fo=NULL;
	ext_super*sb;
	file_metadata metadata=metadata_request(false);
	size_t size;
	bool aborted=false;
	if(!disk||!mount)goto out;
	if(!check(ext_image(disk,256)==0,"initialize ext transaction-abort fixture"))goto out;
	if(!check(mount_open(&ext4_driver,&disk->disk,mount,"rw")==0,
		"mount ext transaction-abort fixture"))goto out;
	if(!check(file_create(mount->root,&fo,"aborted",FILE_RW,0666)==0,
		"create ext transaction-abort file"))goto out;
	sb=mount->fs->userdata;
	if(!check(sb&&ext_txn_begin(sb)==0,"begin ext transaction-abort fixture"))goto out;
	ext_txn_abort(sb,EIO);
	aborted=true;
	check(file_pwrite(fo,0,"x",1)==EIO,
		"an aborted ext transaction poisons later writes");
	check(file_get_size(fo,&size)==EIO,
		"an aborted ext transaction poisons stale size reads");
	check(file_get_metadata(fo,&metadata)==EIO,
		"an aborted ext transaction poisons stale metadata reads");
out:
	if(fo)file_unref(fo);
	/* The aborted journal refuses the final writeback. */
	if(mount&&aborted)mount_close_with(mount,selftest_filesystem_release_broken);
	else if(mount)mount_close(mount);
	metadata_disk_free(disk);
	free(mount);
}

static void ext_expected_error_suite(void){
	fat_test_disk*disk=malloc(sizeof(*disk));
	fat_test_mount*mount=malloc(sizeof(*mount));
	file*fo=NULL;
	ext_super*sb;
	uint64_t free_blocks;
	if(!disk||!mount)goto out;
	if(!check(ext_image(disk,256)==0,"initialize ext expected-error fixture"))goto out;
	if(!check(mount_open(&ext4_driver,&disk->disk,mount,"rw")==0,
		"mount ext expected-error fixture"))goto out;
	check(file_create(mount->root,&fo,"exists",FILE_RW,0666)==0,
		"create the ext EEXIST fixture");
	if(fo)file_unref(fo),fo=NULL;
	check(file_create(mount->root,&fo,"exists",FILE_RW,0666)==EEXIST,
		"EEXIST aborts only the failed transaction");
	if(fo)file_unref(fo),fo=NULL;
	check(file_create(mount->root,&fo,"after-exists",FILE_RW,0666)==0,
		"the mount remains writable after EEXIST");
	sb=mount->fs->userdata;
	if(!check(sb!=NULL,"find the ext expected-error superblock"))goto out;
	check(ext_txn_begin(sb)==0,"begin an expected-error transaction");
	ext_txn_abort(sb,ENOSPC);
	check(!sb->txn_failed&&!sb->read_only,
		"ENOSPC does not poison the mounted filesystem");
	if(fo)file_unref(fo),fo=NULL;
	if(!check(file_create(mount->root,&fo,"after-enospc",FILE_RW,0666)==0,
		"create after the expected-error abort"))goto out;
	free_blocks=sb->free_blocks;
	sb->free_blocks=0;
	check(file_pwrite(fo,0,"x",1)==ENOSPC,
		"file writes preflight ENOSPC without entering a transaction");
	sb->free_blocks=free_blocks;
	check(file_pwrite(fo,0,"x",1)==0,
		"the mount remains writable after ENOSPC");
out:
	if(fo)file_unref(fo);
	if(mount)mount_close(mount);
	metadata_disk_free(disk);
	free(mount);
}

static void ext_deep_suite(void){
	fat_test_disk*disk=malloc(sizeof(*disk));
	fat_test_mount*mount=malloc(sizeof(*mount));
	file*fo=NULL,*dirfo=NULL,*victim=NULL,*srcfile=NULL,*targetdir=NULL,*probe=NULL;
	ext_super*sb;
	ext_node*node,*dnode=NULL,*vnode=NULL;
	ext_dirloc victim_loc,loc;
	uint8_t*leaf=NULL,*data=NULL,*dir_data=NULL,*dir_orig=NULL,*dir_leaf=NULL;
	uint8_t root[60],dir_root[60];
	uint64_t data_block=0,index_block=0,dir_data_block=0,dir_index_block=0;
	uint32_t max;
	int r;
	if(!disk||!mount)goto out;
	if(!check(ext_image(disk,256)==0,"initialize deep extent fixture"))goto out;
	if(!check(mount_open(&ext4_driver,&disk->disk,mount,"rw")==0,
		"mount deep extent fixture"))goto out;
	if(!check(file_create(mount->root,&fo,"deep",FILE_RW,0666)==0,
		"create deep extent fixture"))goto out;
	sb=mount->fs->userdata;
	node=ext_file_node(fo);
	if(!check(sb!=NULL&&node!=NULL,"find deep extent inode"))goto out;
	if(!check(ext_block_alloc(sb,&data_block)==0&&
		ext_block_alloc(sb,&index_block)==0,
		"allocate deep extent data and index blocks"))goto out;
	if(unlikely(!(data=zalloc(sb->block_size))||
		!(leaf=zalloc(sb->block_size)))){
		check(false,"allocate deep extent buffers");
		goto out;
	}
	memcpy(data,"OLD",3);
	if(!check(ext_block_write(sb,data_block,data)==0,
		"write the deep extent old data"))goto out;
	max=(sb->block_size-12)/12;
	ext_put_le16(leaf,EXT_EXT_MAGIC);
	ext_put_le16(leaf+2,1);
	ext_put_le16(leaf+4,(uint16_t)max);
	ext_put_le16(leaf+6,0);
	ext_put_le32(leaf+12,0);
	ext_put_le16(leaf+16,1);
	ext_put_le16(leaf+18,(uint16_t)(data_block>>32));
	ext_put_le32(leaf+20,(uint32_t)data_block);
	if(!check(ext_block_write(sb,index_block,leaf)==0,
		"write the deep extent leaf block"))goto out;
	memzero(root,sizeof(root));
	ext_put_le16(root,EXT_EXT_MAGIC);
	ext_put_le16(root+2,1);
	ext_put_le16(root+4,4);
	ext_put_le16(root+6,1);
	ext_put_le32(root+12,0);
	ext_put_le32(root+16,(uint32_t)index_block);
	ext_put_le16(root+20,(uint16_t)(index_block>>32));
	ext_extent_root_store(node,root);
	node->flags|=EXT_EXTENTS_FL;
	r=file_pwrite(fo,0,"NEW",3);
	check(r==ENOTSUP,
		"deep extent trees reject write-through before mapping");
	memzero(data,sb->block_size);
	if(check(ext_block_read(sb,data_block,data)==0,
		"read the deep extent data after rejection"))
		check(memcmp(data,"OLD",3)==0,
			"rejected deep extent write leaves the mapped block unchanged");
	node->size=sb->block_size+3;
	memcpy(data+sb->block_size-4,"TAIL",4);
	if(!check(ext_block_write(sb,data_block,data)==0,
		"prepare the deep extent truncate sentinel"))goto out;
	r=file_truncate(fo,sb->block_size-1);
	check(r==ENOTSUP,
		"deep extent truncate rejects before changing data");
	check(node->size==(uint64_t)sb->block_size+3,
		"rejected deep extent truncate preserves inode size");
	memzero(data,sb->block_size);
	if(check(ext_block_read(sb,data_block,data)==0,
		"read the deep extent data after truncate rejection"))
		check(!memcmp(data,"OLD",3)&&
			!memcmp(data+sb->block_size-4,"TAIL",4),
			"rejected deep extent truncate leaves data unchanged");
	if(!check(file_mkdir(mount->root,&dirfo,"deepdir",0755)==0,
		"create a deep extent directory fixture"))goto out;
	if(!check(file_create(dirfo,&victim,"victim",FILE_RW,0644)==0,
		"create a deep extent directory victim"))goto out;
	dnode=ext_file_node(dirfo),vnode=ext_file_node(victim);
	if(!check(dnode&&vnode&&ext_dir_find(dnode,"victim",&victim_loc)==0,
		"find the deep extent directory victim"))goto out;
	{
		bool unwritten;
		r=ext_map_block(dnode,0,false,&dir_data_block,&unwritten);
		if(!check(r==0&&dir_data_block&&!unwritten,
			"map the deep extent directory data"))goto out;
	}
	if(!(dir_data=zalloc(sb->block_size))||
		!(dir_orig=zalloc(sb->block_size))||
		!(dir_leaf=zalloc(sb->block_size))){
		check(false,"allocate deep extent directory buffers");
		goto out;
	}
	if(!check(ext_block_read(sb,dir_data_block,dir_orig)==0,
		"read the deep extent directory data"))goto out;
	if(!check(ext_block_alloc(sb,&dir_index_block)==0,
		"allocate the deep extent directory index block"))goto out;
	ext_put_le16(dir_leaf,EXT_EXT_MAGIC);
	ext_put_le16(dir_leaf+2,1);
	ext_put_le16(dir_leaf+4,(uint16_t)max);
	ext_put_le16(dir_leaf+6,0);
	ext_put_le32(dir_leaf+12,0);
	ext_put_le16(dir_leaf+16,1);
	ext_put_le16(dir_leaf+18,(uint16_t)(dir_data_block>>32));
	ext_put_le32(dir_leaf+20,(uint32_t)dir_data_block);
	if(!check(ext_block_write(sb,dir_index_block,dir_leaf)==0,
		"write the deep extent directory leaf"))goto out;
	memzero(dir_root,sizeof(dir_root));
	ext_put_le16(dir_root,EXT_EXT_MAGIC);
	ext_put_le16(dir_root+2,1);
	ext_put_le16(dir_root+4,4);
	ext_put_le16(dir_root+6,1);
	ext_put_le32(dir_root+12,0);
	ext_put_le32(dir_root+16,(uint32_t)dir_index_block);
	ext_put_le16(dir_root+20,(uint16_t)(dir_index_block>>32));
	ext_extent_root_store(dnode,dir_root);
	dnode->flags|=EXT_EXTENTS_FL;
	r=ext_dir_add(dnode,"added",vnode->ino,EXT_FT_REG_FILE,NULL);
	check(r==ENOTSUP,"deep extent directories reject add");
	if(check(ext_block_read(sb,dir_data_block,dir_data)==0,
		"read the deep extent directory after add rejection"))
		check(!memcmp(dir_data,dir_orig,sb->block_size),
			"rejected deep extent directory add leaves data unchanged");
	r=ext_dir_delete(dnode,&victim_loc);
	check(r==ENOTSUP,"deep extent directories reject delete");
	if(check(ext_block_read(sb,dir_data_block,dir_data)==0,
		"read the deep extent directory after delete rejection"))
		check(!memcmp(dir_data,dir_orig,sb->block_size),
			"rejected deep extent directory delete leaves data unchanged");
	r=ext_dir_replace(dnode,&victim_loc,vnode->ino,EXT_FT_REG_FILE);
	check(r==ENOTSUP,"deep extent directories reject replace");
	if(check(ext_block_read(sb,dir_data_block,dir_data)==0,
		"read the deep extent directory after replace rejection"))
		check(!memcmp(dir_data,dir_orig,sb->block_size),
			"rejected deep extent directory replace leaves data unchanged");
	if(!check(file_create(mount->root,&srcfile,"src",FILE_RW,0644)==0,
		"create a rename source"))goto out;
	r=file_rename(srcfile,mount->root,"deep");
	check(r==ENOTSUP,
		"rename onto a deep extent victim rejects");
	check(ext_dir_find(ext_file_node(mount->root),"src",&loc)==0,
		"rejected deep extent replacement keeps the source entry");
	if(check(ext_block_read(sb,data_block,data)==0,
		"read the deep extent victim after replacement rejection"))
		check(!memcmp(data,"OLD",3)&&
			!memcmp(data+sb->block_size-4,"TAIL",4),
			"rejected deep extent replacement leaves victim data unchanged");
	if(!check(file_mkdir(mount->root,&targetdir,"target",0755)==0,
		"create a rename target directory"))goto out;
	r=file_rename(dirfo,targetdir,"moved");
	check(r==ENOTSUP,
		"deep extent directory cross-directory rename rejects");
	check(ext_dir_find(ext_file_node(mount->root),"deepdir",&loc)==0,
		"rejected deep extent rename keeps the source entry");
	check(ext_dir_find(ext_file_node(targetdir),"moved",&loc)!=0,
		"rejected deep extent rename does not publish the target entry");
	check(dnode->size==(uint64_t)sb->block_size,
		"rejected deep extent rename preserves directory size");
	if(check(ext_block_read(sb,dir_data_block,dir_data)==0,
		"read the deep extent directory after rename rejection"))
		check(!memcmp(dir_data,dir_orig,sb->block_size),
			"rejected deep extent rename leaves directory data unchanged");
	r=file_remove(fo);
	check(r==ENOTSUP,"deep extent inode removal rejects before unlinking");
	check(ext_dir_find(ext_file_node(mount->root),"deep",&loc)==0,
		"rejected deep extent removal keeps the directory entry");
	check(node->size==(uint64_t)sb->block_size+3,
		"rejected deep extent removal preserves inode size");
	if(check(ext_block_read(sb,data_block,data)==0,
		"read the deep extent data after removal rejection"))
		check(!memcmp(data,"OLD",3)&&
			!memcmp(data+sb->block_size-4,"TAIL",4),
			"rejected deep extent removal leaves data unchanged");
	if(!check(file_create(mount->root,&probe,"probe",FILE_RW,0644)==0,
		"the mount stays writable after deep extent rejections"))goto out;
	check(file_remove(probe)==0,
		"a normal file can still be removed after deep extent rejections");
out:
	if(probe)file_unref(probe);
	if(srcfile)file_unref(srcfile);
	if(targetdir)file_unref(targetdir);
	if(victim)file_unref(victim);
	if(dirfo)file_unref(dirfo);
	if(fo)file_unref(fo);
	free(data);
	free(leaf);
	free(dir_data);
	free(dir_orig);
	free(dir_leaf);
	if(mount)mount_close(mount);
	metadata_disk_free(disk);
	free(mount);
}

static int metadata_selftest(void){
	passed=failed=0;
	for(unsigned fail_after=1;fail_after<=8;fail_after++){
		check(fat_suite(FAT_KIND_12,fail_after)==ENOMEM,"FAT metadata partial allocation reports ENOMEM");
		if(fail_after<=6)check(ext_suite(128,fail_after)==ENOMEM,"ext metadata partial allocation reports ENOMEM");
		if(fail_after<=3)check(allocation_read_suite(FAT_KIND_12,fail_after)==ENOMEM,
			"read-count metadata partial allocation reports ENOMEM");
	}
	disk_acl_suite();
	acl_cap_suite();
	profile_suite();
	tmpfs_suite();
	check(!fat_suite(FAT_KIND_12,0),"allocate FAT12 metadata fixture");
	check(!fat_suite(FAT_KIND_16,0),"allocate FAT16 metadata fixture");
	check(!fat_suite(FAT_KIND_32,0),"allocate FAT32 metadata fixture");
	check(!allocation_read_suite(FAT_KIND_12,0),"allocate FAT12 read-count fixture");
	check(!allocation_read_suite(FAT_KIND_16,0),"allocate FAT16 read-count fixture");
	check(!allocation_read_suite(FAT_KIND_32,0),"allocate FAT32 read-count fixture");
	check(!ext_suite(128,0),"allocate ext metadata fixture");
	check(!ext_suite(256,0),"allocate extended ext metadata fixture");
	ext_create_owner_suite();
	ext_deep_suite();
	ext_expected_error_suite();
	ext_abort_suite();
	log_info("file metadata self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(file_metadata,"file-metadata","persistent VFS metadata",metadata_selftest,SELFTEST_DEFAULT);

static completion pending_released;

static void pending_release_done(void*source){
	(void)source;
	complete(&pending_released);
}

/* A volume whose release is pending keeps its disk; losing the medium finishes the release. */
static int pending_release_test(void){
	fat_test_disk*disk=zalloc(sizeof(*disk));
	fat_test_mount mount={0};
	file*fo=NULL;
	ext_super*sb;
	int r=ENOMEM,removed;
	bool kept;
	if(!disk)return r;
	if((r=ext_image(disk,256)))goto out;
	/* The image is usable unpublished; publish it as a real disk would be. */
	disk->disk.registered=false;
	if((r=add_disk(&disk->disk)))goto out;
	if((r=mount_open(&ext4_driver,&disk->disk,&mount,"rw"))||
		(r=file_create(mount.root,&fo,"aborted",FILE_RW,0666)))goto remove;
	sb=mount.fs->userdata;
	if((r=ext_txn_begin(sb)))goto remove;
	ext_txn_abort(sb,EIO);
	file_unref(fo),fo=NULL;
	completion_init(&pending_released,"pending-volume-release");
	mount.fs->source_release=pending_release_done;
	/* The aborted journal refuses the final writeback, so the release stays pending. */
	file_unref(mount.root);
	filesystem_unref(mount.fs);
	memzero(&mount,sizeof(mount));
	kept=del_disk(&disk->disk)==EBUSY&&blk_claimed(&disk->disk);
	spinlock_lock(&disk->disk.lifetime_lock);
	disk->disk.no_media=true,disk->disk.capacity=0;
	spinlock_unlock(&disk->disk.lifetime_lock);
	removed=del_disk(&disk->disk);
	if(wait_for_completion_timeout(&pending_released,10000)){
		log_error("FAIL: a lost medium does not finish the pending release");
		return EIO;
	}
	if(removed)removed=del_disk(&disk->disk);
	r=kept&&!removed&&!blk_claimed(&disk->disk)?0:EIO;
	if(r)log_error("FAIL: pending release kept=%d removed=%d",kept,removed);
	if(!removed)goto out;
	return r;
remove:
	if(fo)file_unref(fo);
	if(mount.fs)mount_close(&mount);
	if(blk_claimed(&disk->disk)||del_disk(&disk->disk))return r;
out:
	fat_test_disk_destroy(disk);
	free(disk);
	return r;
}
REGISTER_DRIVER_SELFTEST(ext_pending_release,"ext-pending-release","pending volume release keeps its disk",
	pending_release_test,SELFTEST_DEFAULT);
