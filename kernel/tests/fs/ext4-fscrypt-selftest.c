/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/ext4/ext4.h"
#include<kernel/mm/writeback.h>
#include<kernel/tests/selftest.h>

#define BLOCK 4096U
#define BLOCKS 64U
#define INODES 32U
#define INODE_BYTES 256U

typedef struct test_disk{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	unsigned flushes;
}test_disk;

static int submit(gendisk*disk,bio*bio){
	test_disk*test=disk->private;
	size_t offset=bio->sector*512U;
	if(bio->op!=BIO_READ&&bio->op!=BIO_WRITE)return EINVAL;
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
		if((*fs)->userdata){
			int close_r=ext_super_umount(*fs);
			if(!r)r=close_r;
		}
		filesystem_unref(*fs),*fs=NULL;
	}
	return r;
}

static int fscrypt_ext4_selftest(void){
	static const char payload[]="filesystem encryption";
	char buffer[256],nokey[256];
	uint8_t key[32]={1},wire[FSCRYPT_CONTEXT_V2_SIZE];
	fscrypt_policy_info policy={.version=2,.contents_mode=1,.filenames_mode=4,.key_reference_size=16};
	test_disk*test=zalloc(sizeof(*test));
	filesystem*fs=NULL;
	file*root=NULL,*dir=NULL,*plain=NULL,*symlink=NULL,*second=NULL;
	size_t done;
	uint64_t first_ino;
	unsigned passed=0,failed=0;
	if(!test)return ENOMEM;
	if(!(test->data=zalloc(BLOCKS*BLOCK))){free(test);return ENOMEM;}
	blk_queue_init(&test->queue);
	test->disk=(gendisk){.capacity=BLOCKS*BLOCK/512U,.logical_block_size=512,
		.registered=true,.queue=&test->queue,.ops=&disk_ops,.private=test};
	spinlock_init(&test->disk.claim_lock);
	spinlock_init(&test->disk.lifetime_lock);
	format(test);
	#define check(c,w) ({bool ok=(c);if(ok)passed++;else{failed++;log_error("FAIL: %s",w);}ok;})
	if(!check(!mount_test_disk(test,&fs,&root),"mount writable ext4 with the encrypt feature"))goto out;
	if(!check(!ext_fscrypt_add_key(root,key,sizeof(key),NULL,policy.key_reference),
		"load a key into this mount"))goto out;
	if(!check(!file_mkdir(root,&dir,"encrypted",0700)&&
		!ext_fscrypt_set_policy(dir,&policy),"set a policy on an empty directory"))goto out;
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
	if(!check(!file_create(dir,&second,"second",FILE_RW,0600),"create a second inode"))goto out;
	uint8_t*xattr=inode_bytes(test,second->ino)+164;
	uint8_t*first=inode_bytes(test,first_ino)+164;
	uint8_t*context=xattr+ext_get_le16(xattr+2);
	memcpy(wire,context,sizeof(wire));
	file_unref(second),second=NULL;
	file_unref(plain),plain=NULL;
	memcpy(context+24,first+ext_get_le16(first+2)+24,16);
	check(file_open(dir,&second,"second",FILE_PATH)==EUCLEAN,"reject an already observed key and nonce");
	memcpy(context,wire,sizeof(wire));
	ext_put_le32(xattr+8,39);
	check(file_open(dir,&second,"second",FILE_PATH)==EUCLEAN,"reject a truncated context xattr");
	ext_put_le32(xattr+8,sizeof(wire));
	if(symlink)file_unref(symlink),symlink=NULL;
	file_unref(dir),dir=NULL;
	if(!check(!unmount_test_disk(&fs,&root)&&!mount_test_disk(test,&fs,&root)&&
		!file_open(root,&dir,"encrypted",FILE_READ|FILE_DIR),"remount and load the encrypted directory context"))goto out;
	check(!file_readdir(dir,0,nokey,sizeof(nokey))&&strlen(nokey)==32,
		"enumerate an encrypted directory without its key");
	check(file_open(dir,&plain,nokey,FILE_READ)==ENOKEY&&
		file_create(dir,&plain,"denied",FILE_RW,0600)==ENOKEY,"refuse plaintext I/O and create without the key");
	if(!check(!ext_fscrypt_add_key(root,key,sizeof(key),policy.key_reference,NULL)&&
		!file_open(dir,&plain,"hardlink",FILE_RW)&&plain->ino==first_ino,"unlock the persisted hardlink"))goto out;
	memset(buffer,0xa5,sizeof(buffer));
	check(!file_read_at(plain,0,buffer,128,&done)&&done==128&&
		!memcmp(buffer,"\0\0\0file\0",8)&&!buffer[127],"recover file contents after remount");
	check(!file_remove(plain)&&!file_read_at(plain,3,buffer,4,&done)&&done==4&&
		!memcmp(buffer,"file",4),"unlink one name while its open inode still reads");
	check(!ext_fscrypt_remove_key(root,policy.key_reference)&&
		file_read_at(plain,0,buffer,4,&done)==ENOKEY,"remove the key from already open handles");
out:
	if(second)file_unref(second);
	if(plain)file_unref(plain);
	if(symlink)file_unref(symlink);
	if(dir)file_unref(dir);
	if(unmount_test_disk(&fs,&root))failed++;
	free(test->data);
	free(test);
	log_info("=== ext4 fscrypt self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(ext4_fscrypt,"ext4-fscrypt",
	"Ext4 fscrypt encrypted namespace and durable data",fscrypt_ext4_selftest,SELFTEST_DEFAULT);
