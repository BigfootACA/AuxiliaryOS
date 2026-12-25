/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/ext4/ext4.h"
#include<kernel/mm/writeback.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/fs-release.h>
#include<sys/statfs.h>
#include<stdio.h>

#define BLOCK 4096U
#define BLOCKS 320U
#define INODES 32U
#define INODE_BYTES 256U

typedef struct test_disk{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	unsigned flushes;
	unsigned writes;
	bool fail_write;
}test_disk;

static int submit(gendisk*disk,bio*bio){
	test_disk*test=disk->private;
	size_t offset=bio->sector*512U;
	if(bio->op!=BIO_READ&&bio->op!=BIO_WRITE)return EINVAL;
	if(bio->op==BIO_WRITE)test->writes++;
	if(bio->op==BIO_WRITE&&test->fail_write)return EIO;
	for(size_t i=0;i<bio->vec_count;i++){
		const bio_vec*vec=bio->vecs+i;
		if(offset>BLOCKS*BLOCK||vec->len>BLOCKS*BLOCK-offset)return EIO;
		if(bio->op==BIO_READ)memcpy(vec->data,test->data+offset,vec->len);
		else memcpy(test->data+offset,vec->data,vec->len);
		offset+=vec->len;
	}
	bio_endio(bio,0);
	return 0;
}

static int flush(gendisk*disk){
	test_disk*test=disk->private;
	test->flushes++;
	return 0;
}
static const block_device_operations disk_ops={.submit=submit,.flush=flush};

static uint8_t*inode_bytes(test_disk*test,uint64_t ino){
	return test->data+4*BLOCK+(ino-1)*INODE_BYTES;
}

static void format(test_disk*test){
	uint8_t*sb=test->data+1024,*group=test->data+BLOCK;
	uint8_t*root=inode_bytes(test,EXT_ROOT_INO),*dir=test->data+6*BLOCK;
	ext_put_le32(sb,INODES);
	ext_put_le32(sb+4,BLOCKS);
	ext_put_le32(sb+12,BLOCKS-7);
	ext_put_le32(sb+16,INODES-10);
	ext_put_le32(sb+24,2);
	ext_put_le32(sb+32,BLOCKS);
	ext_put_le32(sb+40,INODES);
	ext_put_le16(sb+56,EXT_MAGIC);
	ext_put_le16(sb+58,EXT_VALID_FS);
	ext_put_le32(sb+76,1);
	ext_put_le32(sb+84,11);
	ext_put_le16(sb+88,INODE_BYTES);
	ext_put_le32(sb+96,EXT_INCOMPAT_FILETYPE|EXT_INCOMPAT_EXTENTS|EXT_INCOMPAT_ENCRYPT);
	ext_put_le32(group,2);
	ext_put_le32(group+4,3);
	ext_put_le32(group+8,4);
	ext_put_le16(group+12,BLOCKS-7);
	ext_put_le16(group+14,INODES-10);
	ext_put_le16(group+16,1);
	test->data[2*BLOCK]=0x7f;
	test->data[3*BLOCK]=0xff;
	test->data[3*BLOCK+1]=0x03;
	ext_put_le16(root,S_IFDIR|0755);
	ext_put_le32(root+4,BLOCK);
	ext_put_le16(root+26,2);
	ext_put_le32(root+28,BLOCK/512);
	ext_put_le32(root+40,6);
	ext_put_le32(dir,EXT_ROOT_INO);
	ext_put_le16(dir+4,12);
	dir[6]=1,dir[7]=EXT_FT_DIR,dir[8]='.';
	ext_put_le32(dir+12,EXT_ROOT_INO);
	ext_put_le16(dir+16,BLOCK-12);
	dir[18]=2,dir[19]=EXT_FT_DIR,dir[20]='.',dir[21]='.';
}

static void format_csum(test_disk*test){
	uint8_t*raw=test->data+1024,*group=test->data+BLOCK;
	uint8_t*root=inode_bytes(test,EXT_ROOT_INO);
	ext_super sb={0};
	ext_node node={0};
	ext_put_le32(raw+100,EXT_RO_METADATA_CSUM);
	raw[EXT_SUPER_CSUM_TYPE_OFF]=EXT_CSUM_TYPE_CRC32C;
	memcpy(sb.raw_super,raw,sizeof(sb.raw_super));
	sb.ro_compat=EXT_RO_METADATA_CSUM;
	sb.inode_size=INODE_BYTES;
	sb.desc_size=32;
	sb.csum_seed=ext_crc32c(~0U,sb.raw_super+104,16);
	ext_put_le16(group+30,ext_group_csum(&sb,0,group));
	node.sb=&sb,node.ino=EXT_ROOT_INO;
	node.csum_seed=ext_inode_csum_seed(&sb,EXT_ROOT_INO,ext_get_le32(root+100));
	ext_inode_csum_set(&node,root);
	ext_super_csum_set(&sb);
	memcpy(raw,sb.raw_super,sizeof(sb.raw_super));
}

static int mount_test_disk(test_disk*test,filesystem**fs,file**root){
	if(!(*fs=filesystem_new()))return ENOMEM;
	(*fs)->drv=&ext4_driver;
	(*fs)->source=&test->disk;
	if(!(*root=file_new()))return ENOMEM;
	(*root)->fs=filesystem_ref(*fs);
	(*root)->flags=FILE_RW;
	return ext_super_mount(*fs,*root);
}

static int unmount_test_disk(filesystem**fs,file**root){
	int r=0;
	if(*root)file_unref(*root),*root=NULL;
	if(*fs){
		if((*fs)->userdata)r=writeback_global_sync_scope(*fs);
		if(!selftest_filesystem_release(*fs))r=EBUSY;
		*fs=NULL;
	}
	return r;
}

static test_disk*new_test_disk(void){
	test_disk*test=zalloc(sizeof(*test));
	if(!test)return NULL;
	if(!(test->data=zalloc(BLOCKS*BLOCK))){
		free(test);
		return NULL;
	}
	blk_queue_init(&test->queue);
	test->disk=(gendisk){.capacity=BLOCKS*BLOCK/512U,.logical_block_size=512,
		.registered=true,.queue=&test->queue,.ops=&disk_ops,.private=test};
	spinlock_init(&test->disk.claim_lock);
	spinlock_init(&test->disk.lifetime_lock);
	format(test);
	return test;
}

static void free_test_disk(test_disk*test){
	if(!test)return;
	free(test->data);
	free(test);
}

static int inode_errno_selftest(void){
	test_disk*journal=new_test_disk(),*quota=new_test_disk(),*inodes=new_test_disk();
	filesystem*fs=NULL;
	file*root=NULL;
	ext_node*node=NULL;
	int r=0;
	if(!journal||!quota||!inodes){r=1;goto out;}
	ext_put_le16(inode_bytes(journal,20),S_IFIFO|0600);
	ext_put_le32(journal->data+1024+92,EXT_COMPAT_HAS_JOURNAL);
	ext_put_le32(journal->data+1024+224,20);
	r+=mount_test_disk(journal,&fs,&root)!=0;
	r+=!fs||!fs->userdata||!((ext_super*)fs->userdata)->read_only_reason||
		!strstr(((ext_super*)fs->userdata)->read_only_reason,
			"journal uses unsupported features");
	unmount_test_disk(&fs,&root);
	ext_put_le16(inode_bytes(quota,20),S_IFIFO|0600);
	ext_put_le32(quota->data+1024+100,EXT_RO_QUOTA);
	ext_put_le32(quota->data+1024+576,20);
	r+=mount_test_disk(quota,&fs,&root)!=ENOTSUP;
	unmount_test_disk(&fs,&root);
	/* The cache reads the inode table around the root inode at mount. */
	ext_put_le16(inode_bytes(inodes,21),S_IFIFO|0600);
	ext_put_le16(inode_bytes(inodes,22),S_IFREG|0600);
	ext_put_le32(inode_bytes(inodes,22)+32,EXT_HUGE_FILE_FL);
	r+=mount_test_disk(inodes,&fs,&root)!=0;
	if(!r&&fs&&fs->userdata){
		r+=ext_node_get(fs->userdata,21,0,NULL,&node)!=ENOTSUP||node;
		r+=ext_node_get(fs->userdata,22,0,NULL,&node)!=EIO||node;
	}
	unmount_test_disk(&fs,&root);
out:
	free_test_disk(journal);
	free_test_disk(quota);
	free_test_disk(inodes);
	return r;
}

static const char inline_label[]="system_u:object_r:file_t:s0";

/* Leave a security.auxlabel inode xattr dirty in the metadata cache. */
static int dirty_inline_xattr(file*fo){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uint8_t raw[INODE_BYTES];
	uint64_t offset;
	int r;
	if(sb->inode_size!=sizeof(raw))return EINVAL;
	if((r=ext_inode_location(sb,node->ino,&offset,NULL,NULL)))return r;
	if((r=ext_meta_read(sb,offset,raw,sizeof(raw))))return r;
	ext_put_le32(raw+160,EXT_XATTR_MAGIC);
	memzero(raw+164,92);
	raw[164]=8,raw[165]=6;
	ext_put_le16(raw+166,64);
	ext_put_le32(raw+172,sizeof(inline_label)-1);
	memcpy(raw+180,"auxlabel",8);
	memcpy(raw+228,inline_label,sizeof(inline_label)-1);
	return ext_meta_write(sb,offset,raw,sizeof(raw));
}

static int fscrypt_ext4_selftest(void){
	static const char payload[]="filesystem encryption";
	char buffer[256],nokey[256];
	uint8_t key[32]={1},wire[FSCRYPT_CONTEXT_V2_SIZE];
	fscrypt_policy_info policy={.version=2,.contents_mode=1,.filenames_mode=4,.key_reference_size=16};
	test_disk*test=zalloc(sizeof(*test));
	filesystem*fs=NULL;
	file*root=NULL,*dir=NULL,*plain=NULL,*symlink=NULL,*second=NULL,*child_dir=NULL,*cached=NULL;
	file*bulk=NULL,*bulk_check=NULL;
	size_t done;
	uint64_t first_ino,second_ino;
	uint8_t expected_tail[256];
	unsigned passed=0,failed=0;
	if(!test)return ENOMEM;
	if(!(test->data=zalloc(BLOCKS*BLOCK))){free(test);return ENOMEM;}
	blk_queue_init(&test->queue);
	test->disk=(gendisk){.capacity=BLOCKS*BLOCK/512U,.logical_block_size=512,
		.registered=true,.write_caching=true,.queue=&test->queue,.ops=&disk_ops,.private=test};
	spinlock_init(&test->disk.claim_lock);
	spinlock_init(&test->disk.lifetime_lock);
	format(test);
	#define check(c,w) ({bool ok=(c);if(ok)passed++;else{failed++;log_error("FAIL: %s",w);}ok;})
	if(!check(!mount_test_disk(test,&fs,&root),"mount writable ext4 with the encrypt feature"))goto out;
	if(!check(!ext_fscrypt_add_key(root,key,sizeof(key),NULL,policy.key_reference),
		"load a key into this mount"))goto out;
	if(!check(!file_mkdir(root,&dir,"encrypted",0700),"create an empty policy directory"))goto out;
	file_metadata dirty={
		.fields=FILE_METADATA_MODE|FILE_METADATA_ACCESS|FILE_METADATA_MODIFY,
		.mode=0750,
		.times={.access=1709208001,.access_nsec=123456789,
			.modify=1709294403,.modify_nsec=234567890},
	},after={0};
	if(!check(!file_set_metadata(dir,&dirty)&&!dirty_inline_xattr(dir),
		"dirty the directory inode and an inline xattr"))goto out;
	if(!check(!ext_fscrypt_set_policy(dir,&policy),"set a policy on an empty directory"))goto out;
	check(!file_get_metadata(dir,&after)&&after.mode==0750&&
		after.times.access==dirty.times.access&&after.times.access_nsec==dirty.times.access_nsec&&
		after.times.modify==dirty.times.modify&&after.times.modify_nsec==dirty.times.modify_nsec,
		"policy update preserves dirty inode mode and timestamps");
	char label[sizeof(inline_label)];
	size_t label_length=0;
	check(!ext_file_getxattr(dir,"security.auxlabel",label,sizeof(label),&label_length)&&
		label_length==sizeof(inline_label)-1&&!memcmp(label,inline_label,label_length),
		"policy update preserves a dirty inline xattr");
	if(!check(!file_create(dir,&plain,"original",FILE_RW,0600),"create an encrypted file"))goto out;
	first_ino=plain->ino;
	check(!file_write_at(plain,3,payload,sizeof(payload),&done)&&done==sizeof(payload)&&
		!file_write_at(plain,2*BLOCK,payload,sizeof(payload),&done)&&done==sizeof(payload),
		"write partial blocks around a sparse hole");
	check(!file_truncate(plain,7)&&!file_truncate(plain,128)&&!file_sync(plain)&&
		test->flushes>1,"truncate a partial encrypted block and flush media");
	memset(buffer,0xa5,sizeof(buffer));
	check(!file_read_at(plain,0,buffer,128,&done)&&done==128&&
		!memcmp(buffer,"\0\0\0file\0",8)&&!buffer[127],"read the retained plaintext and zeroed EOF tail");
	check(!file_rename(plain,dir,"renamed"),"rename an encrypted name");
	check(!file_link(plain,dir,"hardlink"),"add a hardlink with the same policy");
	check(!file_rename(plain,dir,"hardlink")&&!strcmp(plain->name,"renamed"),
		"rename onto a hardlink to the same inode keeps both names");
	check(!file_symlink(dir,&symlink,"sym","renamed")&&
		!file_readlink(symlink,buffer,sizeof(buffer),&done)&&done==7&&!memcmp(buffer,"renamed",7),
		"encrypt and decrypt the symlink target");
	if(!check(!file_create(dir,&bulk,"bulk",FILE_RW,0600),
		"create a large encrypted file"))goto out;
	uint8_t*large=malloc(256U*BLOCK);
	if(!check(large!=NULL,"allocate a one MiB encrypted payload"))goto out;
	for(size_t i=0;i<256U*BLOCK;i++)large[i]=(uint8_t)(i*13U+7U);
	unsigned flushes=test->flushes;
	int write_r=file_write_at(bulk,0,large,256U*BLOCK,&done);
	unsigned write_flushes=test->flushes-flushes;
	int sync_r2=file_sync(bulk);
	check(!write_r&&done==256U*BLOCK&&!sync_r2,
		"write and flush an encrypted file beyond the inline extent root");
	if(write_flushes>8)log_error("encrypted 1 MiB write used %u media flushes",write_flushes);
	check(write_flushes<=8,
		"batch encrypted extent data and publication barriers for a large write");
	memset(buffer,0,sizeof(buffer));
	check(!file_read_at(bulk,255U*BLOCK,buffer,sizeof(buffer),&done)&&done==sizeof(buffer)&&
		!memcmp(buffer,large+255U*BLOCK,sizeof(buffer)),
		"read back the last block of the large encrypted file");
	free(large);
	file_unref(bulk),bulk=NULL;
	if(!check(!file_create(dir,&second,"second",FILE_RW,0600),"create a second inode"))goto out;
	ext_super*sb=fs->userdata;
	second_ino=second->ino;
	file_unref(second),second=NULL;
	file_unref(plain),plain=NULL;
	file_unref(symlink),symlink=NULL;
	file_unref(dir),dir=NULL;
	int sync_r=writeback_global_sync_scope(fs);
	if(sync_r)log_error("FAIL: fscrypt metadata sync returned %d",sync_r);
	if(!check(!sync_r,"sync metadata before cache-aware fscrypt validation"))goto out;
	uint8_t inode[INODE_BYTES],first_inode[INODE_BYTES];
	uint64_t inode_offset,first_offset;
	int inode_r=ext_inode_location(sb,second_ino,&inode_offset,NULL,NULL);
	if(!inode_r)inode_r=ext_inode_location(sb,first_ino,&first_offset,NULL,NULL);
	if(!inode_r)inode_r=ext_meta_read(sb,inode_offset,inode,sb->inode_size);
	if(!inode_r)inode_r=ext_meta_read(sb,first_offset,first_inode,sb->inode_size);
	if(!check(!inode_r,"read cached ext4 inodes for fscrypt tamper checks"))goto out;
	uint8_t*xattr=inode+164;
	uint8_t*first=first_inode+164;
	uint8_t*context=xattr+ext_get_le16(xattr+2);
	memcpy(wire,context,sizeof(wire));
	memcpy(context+24,first+ext_get_le16(first+2)+24,16);
	inode_r=ext_meta_write(sb,inode_offset,inode,sb->inode_size);
	if(!check(!inode_r,"inject a nonce collision through metadata cache"))goto out;
	if(!check(!file_open(root,&dir,"encrypted",FILE_READ|FILE_DIR),"reopen the encrypted directory after nonce tamper"))goto out;
	check(file_open(dir,&second,"second",FILE_PATH)==EUCLEAN,"reject an already observed key and nonce");
	file_unref(dir),dir=NULL;
	memcpy(context,wire,sizeof(wire));
	ext_put_le32(xattr+8,39);
	inode_r=ext_meta_write(sb,inode_offset,inode,sb->inode_size);
	if(!check(!inode_r,"inject a truncated context through metadata cache"))goto out;
	if(!check(!file_open(root,&dir,"encrypted",FILE_READ|FILE_DIR),"reopen the encrypted directory after context tamper"))goto out;
	check(file_open(dir,&second,"second",FILE_PATH)==EUCLEAN,"reject a truncated context xattr");
	file_unref(dir),dir=NULL;
	ext_put_le32(xattr+8,sizeof(wire));
	inode_r=ext_meta_write(sb,inode_offset,inode,sb->inode_size);
	if(!check(!inode_r,"restore the valid context through metadata cache"))goto out;
	if(!check(!unmount_test_disk(&fs,&root)&&!mount_test_disk(test,&fs,&root)&&
		!file_open(root,&dir,"encrypted",FILE_READ|FILE_DIR),"remount and load the encrypted directory context"))goto out;
	check(!file_readdir(dir,&(size_t){0},nokey,sizeof(nokey))&&strlen(nokey)==32,
		"enumerate an encrypted directory without its key");
	check(file_open(dir,&plain,nokey,FILE_READ)==ENOKEY&&
		file_create(dir,&plain,"denied",FILE_RW,0600)==ENOKEY,"refuse plaintext I/O and create without the key");
	if(!check(!ext_fscrypt_add_key(root,key,sizeof(key),policy.key_reference,NULL)&&
		!file_open(dir,&plain,"hardlink",FILE_RW)&&plain->ino==first_ino,"unlock the persisted hardlink"))goto out;
	memset(buffer,0xa5,sizeof(buffer));
	check(!file_read_at(plain,0,buffer,128,&done)&&done==128&&
		!memcmp(buffer,"\0\0\0file\0",8)&&!buffer[127],"recover file contents after remount");
	for(size_t i=0;i<sizeof(expected_tail);i++)
		expected_tail[i]=(uint8_t)((255U*BLOCK+i)*13U+7U);
	if(!check(!file_open(dir,&bulk_check,"bulk",FILE_READ),
		"open the large encrypted file after remount"))goto out;
	check(!file_read_at(bulk_check,255U*BLOCK,buffer,sizeof(buffer),&done)&&
		done==sizeof(buffer)&&!memcmp(buffer,expected_tail,sizeof(expected_tail)),
		"read the last block of the large encrypted file after remount");
	file_unref(bulk_check),bulk_check=NULL;
	check(!file_remove(plain)&&!file_read_at(plain,3,buffer,4,&done)&&done==4&&
		!memcmp(buffer,"file",4),"unlink one name while its open inode still reads");
	check(file_open(dir,&second,"hardlink",FILE_READ)==ENOENT,
		"unlink invalidates the hardlink name");
	if(second)file_unref(second),second=NULL;
	check(!file_open(dir,&second,"renamed",FILE_READ),
		"cache the surviving encrypted hardlink name");
	if(second)file_unref(second),second=NULL;
	uint64_t generation_before=fs->cache_generation;
	int remove_key_result=ext_fscrypt_remove_key(root,policy.key_reference);
	check(!remove_key_result,"remove the encrypted filesystem key");
	check(fs->cache_generation!=generation_before,
		"key removal invalidates the cached namespace generation");
	int read_after_remove=file_read_at(plain,0,buffer,4,&done);
	check(read_after_remove==ENOKEY,"opened encrypted inode denies reads without its key");
	int open_after_remove=file_open(dir,&second,"renamed",FILE_READ);
	char open_error[80];
	snprintf(open_error,sizeof(open_error),
		"key removal denies cached open (returned %d)",open_after_remove);
	check(open_after_remove==ENOKEY,open_error);
	if(!check(!ext_fscrypt_add_key(root,key,sizeof(key),policy.key_reference,NULL)&&
		!file_mkdir(dir,&child_dir,"cached-dir",0700)&&
		!file_open(dir,&cached,"cached-dir",FILE_READ|FILE_DIR),
		"cache an encrypted child directory before removing its parent key"))goto out;
	file_unref(cached),cached=NULL;
	file_unref(child_dir),child_dir=NULL;
	sb=fs->userdata;
	mutex_lock(&sb->lock);
	int key_removed=fscrypt_keyring_remove(&sb->keys,policy.key_reference);
	mutex_unlock(&sb->lock);
	check(!key_removed,"remove the parent key without invalidating the cached name");
	int cached_open=file_open(dir,&cached,"cached-dir",FILE_READ|FILE_DIR);
	char cached_error[96];
	snprintf(cached_error,sizeof(cached_error),
		"cached lookup checks the encrypted parent key (returned %d)",cached_open);
	check(cached_open==ENOKEY,cached_error);
	file_unref(plain),plain=NULL;
	file_unref(dir),dir=NULL;
	if(root)file_unref(root),root=NULL;
	uint8_t*bitmap=zalloc(sb->block_size);
	if(!check(bitmap!=NULL,"allocate an ext4 corruption fixture bitmap"))goto out;
	memset(bitmap,0xff,sb->block_size);
	mutex_lock(&sb->lock);
	sync_r=ext_flush_media(sb);
	int damage_r=sync_r;
	if(!damage_r)damage_r=ext_bitmap_store(sb,sb->groups[0].block_bitmap,bitmap);
	if(!damage_r){
		sb->groups[0].free_blocks=1;
		uint64_t unexpected_block=0;
		int tx=ext_txn_begin(sb);
		if(!tx){
			damage_r=ext_block_alloc(sb,&unexpected_block);
			if(damage_r)ext_txn_abort(sb,damage_r);
			else damage_r=ext_txn_commit(sb);
		}
	}
	mutex_unlock(&sb->lock);
	if(!damage_r)buffer_written_flush(sb->disk);
	free(bitmap);
	if(!check(!sync_r,"sync ext4 metadata before damage injection"))goto out;
	if(!check(damage_r==EIO&&sb->read_only,
		"the ext4 allocator detects the damaged block bitmap and forces read-only"))goto out;
	if(!check(sb->txn_failed&&sb->corruption_seen,
		"a transactional bitmap corruption records a persistent damage reason"))goto out;
	int shutdown_r=unmount_test_disk(&fs,&root);
	uint16_t state=ext_get_le16(test->data+1024+58);
	if(shutdown_r||(state&EXT_ERROR_FS)==0||(state&EXT_VALID_FS))
		log_error("ext4 read-only shutdown result=%d state=%04x",shutdown_r,state);
	if(!check(!shutdown_r&&(state&EXT_ERROR_FS)&&!(state&EXT_VALID_FS),
		"preserve the ext4 error marker after read-only shutdown"))goto out;
	if(!check(!mount_test_disk(test,&fs,&root),
		"remount the volume after an allocator corruption error"))goto out;
	ext_super*remounted=fs->userdata;
	check(remounted->mounted_dirty&&remounted->read_only&&remounted->intrinsic_read_only,
		"a remount after corruption remains read-only and requires fsck");
	if(unmount_test_disk(&fs,&root))failed++;
out:
	if(cached)file_unref(cached);
	if(child_dir)file_unref(child_dir);
	if(second)file_unref(second);
	if(bulk)file_unref(bulk);
	if(plain)file_unref(plain);
	if(symlink)file_unref(symlink);
	if(bulk_check)file_unref(bulk_check);
	if(dir)file_unref(dir);
	if(unmount_test_disk(&fs,&root))failed++;
	/* A volume which did not release still uses the fixture, so it is kept. */
	if(!blk_claimed(&test->disk)){
		free(test->data);
		free(test);
	}
	failed+=inode_errno_selftest();
	log_info("=== ext4 fscrypt self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(ext4_fscrypt,"ext4-fscrypt",
	"Ext4 fscrypt encrypted namespace and durable data",fscrypt_ext4_selftest,SELFTEST_DEFAULT);

static bool ext_gate_check(bool ok,const char*what){
	if(!ok)log_error("ext4 write gate: FAIL: %s",what);
	return ok;
}

static test_disk*ext_gate_disk(void){
	test_disk*test=zalloc(sizeof(*test));
	if(!test)return NULL;
	if(!(test->data=zalloc(BLOCKS*BLOCK))){free(test);return NULL;}
	blk_queue_init(&test->queue);
	test->disk=(gendisk){.capacity=BLOCKS*BLOCK/512U,.logical_block_size=512,
		.registered=true,.queue=&test->queue,.ops=&disk_ops,.private=test};
	spinlock_init(&test->disk.claim_lock);
	spinlock_init(&test->disk.lifetime_lock);
	format(test);
	return test;
}

static void ext_gate_disk_free(test_disk*test){
	if(!test)return;
	/* A volume left mounted still uses the fixture, so it is kept, not freed. */
	if(blk_claimed(&test->disk)){
		(void)ext_gate_check(false,"keep the disk of a volume that did not unmount");
		return;
	}
	free(test->data);
	free(test);
}

static int ext_gate_mount(
	test_disk*test,const char*name,const char*options,
	file**folder_out,filesystem**fs_out
){
	file*folder=NULL;
	int r=file_mkdir(filesystem_get_root(),&folder,name,0755);
	if(r)return r;
	r=filesystem_mount_ex(folder,"ext4",name,&test->disk,0,options,fs_out);
	if(r){
		(void)file_remove(folder);
		file_unref(folder);
		return r;
	}
	*folder_out=folder;
	return 0;
}

static int ext_gate_default_readonly(void){
	test_disk*test=ext_gate_disk();
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	unsigned writes_before;
	bool ok=true;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-default",NULL,&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check((fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"clean ext4 mounts read-only without rw consent");
	ok&=ext_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_RDONLY),
		"default read-only ext4 statfs reports ST_RDONLY");
	r=file_create(folder,&fo,"blocked",FILE_RW,0600);
	ok&=ext_gate_check(r==EROFS&&!fo,
		"default read-only ext4 refuses metadata creation");
	if(fo)file_unref(fo),fo=NULL;
	ok&=ext_gate_check(test->writes==writes_before,
		"default read-only ext4 mount and create do not write media");
	ok&=ext_gate_check(!filesystem_umount(folder),
		"unmount default read-only ext4");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	ext_gate_disk_free(test);
	return r;
}

static int ext_gate_readonly_fallback(void){
	test_disk*test=ext_gate_disk();
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	unsigned writes_before;
	bool ok=true;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	ext_put_le16(test->data+1024+58,0);
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-dirty",NULL,&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&
		(fs->fixed_flags&MS_RDONLY)&&!fs->write_admitted,
		"dirty ext4 falls back to read-only");
	ok&=ext_gate_check(test->writes==writes_before,
		"dirty read-only ext4 mount does not write media");
	ok&=ext_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_RDONLY),
		"dirty ext4 statfs reports read-only");
	ok&=ext_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"dirty ext4 fallback cannot be remounted writable");
	ok&=ext_gate_check(file_create(folder,&fo,"blocked",FILE_RW,0600)==EROFS,
		"dirty ext4 refuses creation");
	ok&=ext_gate_check(filesystem_umount(folder)==0,"unmount dirty ext4");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL,fs=NULL;
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	writes_before=test->writes;
	ext_put_le32(test->data+1024+92,EXT_COMPAT_HAS_JOURNAL);
	r=ext_gate_mount(test,"ext-gate-default-journal",NULL,&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"journaled ext4 stays read-only without rw consent");
	ok&=ext_gate_check(test->writes==writes_before,
		"default read-only journaled ext4 mount does not write media");
	ok&=ext_gate_check(!filesystem_umount(folder),
		"unmount default read-only journaled ext4");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL,fs=NULL;
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	format_csum(test);
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-csum",NULL,&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"metadata_csum ext4 is read-only without rw consent");
	ok&=ext_gate_check(test->writes==writes_before,
		"default metadata_csum ext4 mount does not write media");
	ok&=ext_gate_check(filesystem_umount(folder)==0,"unmount metadata_csum ext4");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL,fs=NULL;
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	ext_put_le32(test->data+1024+96,EXT_INCOMPAT_RECOVER);
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-journal",NULL,&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"ext4 needing journal replay is read-only without rw consent");
	ok&=ext_gate_check(test->writes==writes_before,
		"default read-only ext4 recovery mount does not write media");
	ok&=ext_gate_check(filesystem_umount(folder)==0,
		"unmount ext4 with pending journal recovery");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL,fs=NULL;
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	ext_put_le32(test->data+1024+100,EXT_RO_PROJECT);
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-project",NULL,&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"project-quota ext4 is read-only without rw consent");
	ok&=ext_gate_check(test->writes==writes_before,
		"default read-only project-quota ext4 mount does not write media");
	ok&=ext_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"project-quota ext4 fallback cannot be remounted writable");
	ok&=ext_gate_check(file_create(folder,&fo,"blocked",FILE_RW,0600)==EROFS,
		"project-quota ext4 refuses creation");
	int shared_token;
	int claim_result=blk_claim_range_shared(&test->disk,&shared_token,0,
		test->disk.capacity);
	ok&=ext_gate_check(!claim_result,
		"ext4 fallback downgrades the exclusive claim to shared");
	if(!claim_result)blk_release_range(&test->disk,&shared_token,0,
		test->disk.capacity);
	ok&=ext_gate_check(filesystem_umount(folder)==0,"unmount project-quota ext4");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	ext_gate_disk_free(test);
	return r;
}

static int ext_gate_forced_write(void){
	test_disk*test=ext_gate_disk();
	file*folder=NULL;
	filesystem*fs=NULL;
	unsigned writes_before;
	bool ok=true;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	ext_put_le16(test->data+1024+58,0);
	r=ext_gate_mount(test,"ext-gate-rw-dirty","rw",&folder,&fs);
	ok&=ext_gate_check(r!=0&&!fs,
		"dirty ext4 rejects an explicit writable mount");
	ok&=ext_gate_check(!blk_claimed(&test->disk),
		"failed ext4 writable mount releases its claim");
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	format_csum(test);
	r=ext_gate_mount(test,"ext-gate-rw-csum","rw",&folder,&fs);
	ok&=ext_gate_check(!r&&fs&&!(fs->mount_flags&MS_RDONLY)&&fs->write_admitted,
		"valid metadata_csum ext4 mounts writable with explicit rw consent");
	if(folder){
		if(fs)ok&=ext_gate_check(filesystem_umount(folder)==0,
			"unmount writable metadata_csum ext4");
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	ok&=ext_gate_check(!blk_claimed(&test->disk),
		"writable metadata_csum ext4 releases its claim on unmount");
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	ext_put_le32(test->data+1024+96,EXT_INCOMPAT_RECOVER);
	r=ext_gate_mount(test,"ext-gate-rw-journal","rw",&folder,&fs);
	ok&=ext_gate_check(r!=0&&!fs,
		"explicit rw cannot bypass pending ext4 journal recovery");
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	ext_put_le32(test->data+1024+92,EXT_COMPAT_HAS_JOURNAL);
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-rw-has-journal","rw",&folder,&fs);
	ok&=ext_gate_check(r==EROFS&&!fs,
		"JBD2 is required before explicit rw on a journaled ext volume");
	ok&=ext_gate_check(test->writes==writes_before&&!blk_claimed(&test->disk),
		"missing JBD2 rejects the journaled rw mount before writes or claims");
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	memzero(test->data,BLOCKS*BLOCK);
	format(test);
	ext_put_le32(test->data+1024+100,EXT_RO_PROJECT);
	writes_before=test->writes;
	r=ext_gate_mount(test,"ext-gate-rw-project","rw",&folder,&fs);
	ok&=ext_gate_check(r!=0&&!fs,
		"project-quota ext4 rejects a writable mount through the gate");
	ok&=ext_gate_check(test->writes==writes_before,
		"ext write gate rejects project quota before the first media write");
	ok&=ext_gate_check(!blk_claimed(&test->disk),
		"failed project-quota mount releases its claim");
	r=ok?0:EIO;
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	ext_gate_disk_free(test);
	return r;
}

static int ext_gate_poison(void){
	test_disk*test=ext_gate_disk();
	file*folder=NULL,*fo=NULL,*second=NULL;
	filesystem*fs=NULL;
	bool ok=true;
	size_t done=0;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	r=ext_gate_mount(test,"ext-gate-poison","rw",&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(!(fs->mount_flags&MS_RDONLY)&&fs->write_admitted,
		"clean ext4 mounts writable through the gate");
	ok&=ext_gate_check(!file_create(folder,&fo,"alive",FILE_RW,0600),
		"clean ext4 creates a file before the injected failure");
	test->fail_write=true;
	ok&=ext_gate_check(file_write_at(fo,0,"x",1,&done)==EIO,
		"injected ext4 write failure returns EIO");
	ok&=ext_gate_check(fs->poisoned&&fs->write_stopped&&
		(filesystem_mount_flags(folder)&MS_RDONLY),
		"unrecoverable ext4 write error poisons the mount");
	ok&=ext_gate_check(file_create(folder,&second,"later",FILE_RW,0600)==EROFS,
		"poisoned ext4 refuses later writes");
	if(fo)file_unref(fo),fo=NULL;
	if(second)file_unref(second),second=NULL;
	ok&=ext_gate_check(filesystem_umount(folder)==0,"unmount poisoned ext4");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(second)file_unref(second);
	if(folder)file_unref(folder);
	ext_gate_disk_free(test);
	return r;
}

static int ext_gate_remount_readonly(void){
	test_disk*test=ext_gate_disk();
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	int shared_token;
	bool ok=true;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	r=ext_gate_mount(test,"ext-gate-remount","rw",&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(!file_create(folder,&fo,"roundtrip",FILE_RW,0600),
		"writable ext4 session creates a file before read-only remount");
	if(fo)file_unref(fo),fo=NULL;
	ok&=ext_gate_check(!filesystem_remount(folder,MS_REMOUNT|MS_RDONLY)&&
		(fs->mount_flags&MS_RDONLY)&&fs->write_stopped,
		"RW-to-RO remount syncs and closes the ext4 write session");
	ok&=ext_gate_check(ext_get_le16(test->data+1024+58)&EXT_VALID_FS,
		"ext4 read-only remount restores EXT_VALID_FS");
	int claim_result=blk_claim_range_shared(&test->disk,&shared_token,0,
		test->disk.capacity);
	ok&=ext_gate_check(!claim_result,
		"ext4 remount downgrades the exclusive claim to shared");
	if(!claim_result)blk_release_range(&test->disk,&shared_token,0,
		test->disk.capacity);
	ok&=ext_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"ext4 does not upgrade a read-only remount to RW");
	ok&=ext_gate_check(filesystem_umount(folder)==0,
		"unmount ext4 after read-only remount");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	ext_gate_disk_free(test);
	return r;
}

static int ext_gate_volatile_media(void){
	test_disk*test=ext_gate_disk();
	file*folder=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	bool ok=true,published=false;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	test->disk.registered=false;
	test->disk.private_copy=true;
	strlcpy(test->disk.name,"ext-gate-private",sizeof(test->disk.name));
	if((r=blk_disk_test_publish(&test->disk)))goto out;
	published=true;
	blk_disk_probe_stop(&test->disk);
	r=ext_gate_mount(test,"ext-gate-private-volatile","rw",&folder,&fs);
	if(r)goto out;
	ok&=ext_gate_check(fs->volatile_media&&fs->write_admitted&&
		filesystem_mount_has_option(fs,"volatile"),
		"private volatile ext4 accepts the kernel volatile mount option");
	ok&=ext_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_VOLATILE),
		"private volatile ext4 is reported through statfs");
	ok&=ext_gate_check(!filesystem_umount(folder),
		"unmount private volatile ext4");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=ok?0:EIO;
out:
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	if(published){
		blk_disk_probe_stop(&test->disk);
		int unpublish=blk_disk_test_unpublish(&test->disk);
		if(unpublish)r=unpublish;
	}
	ext_gate_disk_free(test);
	return r;
}

static unsigned ext_gate_shutdowns;
static int(*ext_gate_real_shutdown)(filesystem*fs,bool*finished);

static int ext_gate_count_shutdown(filesystem*fs,bool*finished){
	ext_gate_shutdowns++;
	return ext_gate_real_shutdown(fs,finished);
}

/* The bind alias outlives the original mount, so it shuts the volume down. */
static int ext_gate_bind_last(void){
	static fs_driver counting;
	test_disk*test=ext_gate_disk();
	file*folder=NULL,*bound=NULL,*source=NULL,*fo=NULL;
	filesystem*fs=NULL;
	bool ok=true;
	size_t done=0;
	int r=ENOMEM;
	if(!test)return ENOMEM;
	r=ext_gate_mount(test,"ext-gate-bind","rw",&folder,&fs);
	if(r)goto out;
	counting=*fs->drv;
	ext_gate_real_shutdown=counting.fs_shutdown;
	counting.fs_shutdown=ext_gate_count_shutdown;
	fs->drv=&counting;
	ext_gate_shutdowns=0;
	if((r=file_mkdir(filesystem_get_root(),&bound,"ext-gate-bound",0755))||
		(r=file_open(NULL,&source,"/ext-gate-bind",FILE_DIR|FILE_READ))||
		(r=filesystem_bind(source,bound,false)))goto out;
	file_unref(source),source=NULL;
	ok&=ext_gate_check(!filesystem_umount(folder)&&!ext_gate_shutdowns,
		"unmount the original while its bind alias stays");
	ok&=ext_gate_check(!file_open(NULL,&fo,"/ext-gate-bound/held",FILE_RW|FILE_CREATE)&&
		!file_write_at(fo,0,"x",1,&done)&&done==1,"the remaining bind alias stays writable");
	ok&=ext_gate_check(filesystem_umount(bound)==EBUSY,
		"an open file keeps the last bind alias busy");
	if(fo)file_unref(fo),fo=NULL;
	ok&=ext_gate_check(!file_open(NULL,&fo,"/ext-gate-bound",FILE_DIR|FILE_READ)&&
		filesystem_umount(bound)==EBUSY&&!ext_gate_shutdowns,
		"an open alias root keeps the last bind alias busy");
	if(fo)file_unref(fo),fo=NULL;
	ok&=ext_gate_check(!filesystem_umount(bound)&&ext_gate_shutdowns==1,
		"the last bind alias shuts the filesystem down once");
	uint16_t state=ext_get_le16(test->data+1024+58);
	ok&=ext_gate_check((state&EXT_VALID_FS)&&!(state&EXT_ERROR_FS),
		"the last bind alias unmount leaves a clean volume");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	if((r=ext_gate_mount(test,"ext-gate-bind-again","rw",&folder,&fs)))goto out;
	ok&=ext_gate_check(!(fs->mount_flags&MS_RDONLY)&&!filesystem_umount(folder),
		"the volume remounts writable after the alias unmount");
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(source)file_unref(source);
	if(bound){
		(void)file_remove(bound);
		file_unref(bound);
	}
	if(folder){
		(void)file_remove(folder);
		file_unref(folder);
	}
	ext_gate_disk_free(test);
	return r;
}

static int ext_gate_selftest(void){
	int r=0,e;
	if((e=ext_gate_bind_last())&&!r)r=e;
	if((e=ext_gate_default_readonly())&&!r)r=e;
	if((e=ext_gate_readonly_fallback())&&!r)r=e;
	if((e=ext_gate_forced_write())&&!r)r=e;
	if((e=ext_gate_poison())&&!r)r=e;
	if((e=ext_gate_remount_readonly())&&!r)r=e;
	if((e=ext_gate_volatile_media())&&!r)r=e;
	log_info("ext4 write gate self test: %s",r?"failed":"passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(ext4_gate,"ext4-gate",
	"ext4 read-only fallback, forced-write rejection and write poisoning",
	ext_gate_selftest,SELFTEST_DEFAULT);
