/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/ext4/ext4.h"
#include<kernel/fs/dcache.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/fs-release.h>
#include<kernel/mm/fault.h>
#include<stdio.h>

enum{BLOCK=1024,BLOCKS=64,DATA=8};

struct fixture{
	gendisk disk;
	request_queue queue;
	uint8_t*bytes;
	size_t size;
	bool shrinking,early_pointer,early_free,saw_pointer,saw_free;
};

static int transfer(gendisk*d,bio*b){
	struct fixture*t=d->private;
	size_t off=b->sector*BLOCK_SECTOR_SIZE;
	for(size_t i=0;i<b->vec_count;i++){
		bio_vec*v=b->vecs+i;
		if(off>t->size||v->len>t->size-off)return EIO;
		if(b->op==BIO_READ)memcpy(v->data,t->bytes+off,v->len);
		else if(b->op==BIO_WRITE)memcpy(t->bytes+off,v->data,v->len);
		else return EINVAL;
		off+=v->len;
	}
	if(b->op==BIO_WRITE){
		uint8_t*inode=t->bytes+5*BLOCK+10*128;
		bool pointer=ext_get_le16(inode+42)&&ext_get_le32(inode+60)==DATA;
		if(pointer){
			t->saw_pointer=true;
			if(t->bytes[DATA*BLOCK]!=0x5a)t->early_pointer=true;
		}
		if(t->shrinking&&!(t->bytes[3*BLOCK]&0x80)){
			t->saw_free=true;
			if(pointer||ext_get_le32(inode+4))t->early_free=true;
		}
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations ops={.submit=transfer};

static void format(struct fixture*t){
	uint8_t*s=t->bytes+BLOCK,*g=s+BLOCK,*root=t->bytes+5*BLOCK+128,*dir=t->bytes+7*BLOCK;
	ext_put_le32(s,16);
	ext_put_le32(s+4,BLOCKS);
	ext_put_le32(s+12,BLOCKS-DATA);
	ext_put_le32(s+16,6);
	ext_put_le32(s+20,1);
	ext_put_le32(s+32,BLOCKS);
	ext_put_le32(s+40,16);
	ext_put_le16(s+56,EXT_MAGIC);
	ext_put_le16(s+58,EXT_VALID_FS);
	ext_put_le32(s+96,EXT_INCOMPAT_EXTENTS|EXT_INCOMPAT_FILETYPE);
	ext_put_le32(g,3);
	ext_put_le32(g+4,4);
	ext_put_le32(g+8,5);
	ext_put_le16(g+12,BLOCKS-DATA);
	ext_put_le16(g+14,6);
	ext_put_le16(g+16,1);
	t->bytes[3*BLOCK]=0x7f;
	ext_put_le16(t->bytes+4*BLOCK,0x3ff);
	ext_put_le16(root,S_IFDIR|0755);
	ext_put_le32(root+4,BLOCK);
	ext_put_le16(root+26,2);
	ext_put_le32(root+28,2);
	ext_put_le32(root+40,7);
	ext_put_le32(dir,2);
	ext_put_le16(dir+4,12);
	dir[6]=1,dir[7]=2,dir[8]='.';
	dir+=12;
	ext_put_le32(dir,2);
	ext_put_le16(dir+4,BLOCK-12);
	dir[6]=2,dir[7]=2,dir[8]=dir[9]='.';
}

static int list_twice(ext_super*sb,ext_node*n){
	uint64_t reads=0;
	for(unsigned pass=0;pass<2;pass++){
		for(unsigned i=0;i<5000;i++){
			ext_dirloc loc;
			if(ext_dir_nth(sb->root,i,&loc)||loc.ino!=11+i||
			   ext_inode_read(sb,loc.ino,n)||n->size!=i)return EIO;
		}
		if(pass&&sb->disk->read_ops!=reads){
			log_error("FAIL: second ext listing of 5000 inodes issued %"FMT_U64" device reads",sb->disk->read_ops-reads);
			return EIO;
		}
		reads=sb->disk->read_ops;
	}
	return 0;
}

static void format_directory(struct fixture*t){
	unsigned inodes=5016,table_blocks=inodes*128/BLOCK,dir=5+table_blocks,blocks=dir+79;
	uint8_t*s=t->bytes+BLOCK,*g=s+BLOCK,*table=t->bytes+5*BLOCK,*root=table+128;
	ext_put_le32(s,inodes);
	ext_put_le32(s+4,blocks);
	ext_put_le32(s+12,0);
	ext_put_le32(s+32,blocks);
	ext_put_le32(s+40,inodes);
	ext_put_le16(g+12,0);
	ext_put_le32(root+4,79*BLOCK);
	ext_put_le32(root+28,158);
	ext_put_le32(root+32,EXT_EXTENTS_FL);
	ext_put_le16(root+40,EXT_EXT_MAGIC);
	ext_put_le16(root+42,1);
	ext_put_le16(root+44,4);
	ext_put_le16(root+56,79);
	ext_put_le32(root+60,dir);
	for(unsigned i=0;i<5000;i++){
		uint8_t*de=t->bytes+dir*BLOCK+16*i,*inode=table+(i+10)*128;
		ext_put_le32(de,11+i);
		ext_put_le16(de+4,i==4999?BLOCK-16*(i%64):16);
		de[6]=5,de[7]=EXT_FT_REG_FILE;
		snprintf((char*)de+8,8,"F%04u",i);
		ext_put_le16(inode,S_IFREG|0444);
		ext_put_le32(inode+4,i);
	}
}

static int run_fixture(bool listing){
	struct fixture*t=zalloc(sizeof(*t));
	filesystem*fs=filesystem_new();
	file*root=file_new(),*fo=NULL;
	ext_node*n=zalloc(sizeof(*n));
	ext_dirloc loc;
	int r=ENOMEM;
	size_t done=0;
	if(!t||!fs||!root||!n)goto out;
	t->size=(listing?768:BLOCKS)*BLOCK;
	if(!(t->bytes=vzalloc(t->size)))goto out;
	format(t);
	if(listing)format_directory(t);
	blk_queue_init(&t->queue);
	t->disk=(gendisk){.registered=true,.ops=&ops,.private=t,.queue=&t->queue,
		.logical_block_size=BLOCK_SECTOR_SIZE,.capacity=t->size/BLOCK_SECTOR_SIZE};
	init_rwsem(&t->disk.media_lock);
	fs->source=&t->disk,fs->drv=&ext4_driver;
	if(!listing)strlcpy(fs->mount_options,"mbuf_dirty_limit=1",sizeof(fs->mount_options));
	if(listing)fs->mount_flags=MS_RDONLY;
	root->fs=filesystem_ref(fs),root->type=FILE_FOLDER,root->flags=FILE_RW;
	if((r=ext_super_mount(fs,root)))goto out;
	if(listing){
		r=list_twice(fs->userdata,n);
		goto out;
	}
	if((r=file_create(root,&fo,"cache",FILE_RW,0600)))goto out;
	if((r=file_write(fo,"Z",1,&done))||(r=file_sync(fo)))goto out;
	if(done!=1){r=EIO;goto out;}
	ext_super*sb=fs->userdata;
	if(!t->saw_pointer||t->early_pointer){
		log_error("FAIL: data completion precedes extent publication");
		r=EIO;
	}
	int error=ext_dir_find(sb->root,"cache",&loc);
	if(!error)error=ext_inode_read(sb,loc.ino,n);
	uint64_t reads=t->disk.read_ops;
	if(error||ext_dir_find(sb->root,"cache",&loc)||ext_inode_read(sb,loc.ino,n)||
		n->size!=1||t->disk.read_ops!=reads){
		log_error("FAIL: warm ext directory and inode metadata require zero reads");
		r=EIO;
	}
	t->shrinking=true;
	if(ext_file_truncate(fo,0)||file_sync(fo)||!t->saw_free||t->early_free){
		log_error("FAIL: inode shrink precedes bitmap release");
		r=EIO;
	}
out:
	if(fo)file_unref(fo);
	if(root)file_unref(root);
	if(fs&&fs->userdata){
		dcache_invalidate(fs);
		if(ext_super_umount(fs)&&!r)r=EIO;
	}
	if(fs&&!selftest_filesystem_release(fs)){
		/* The volume still uses the fixture, so it is kept, not freed. */
		r=EIO,t=NULL;
	}
	if(t&&t->bytes)vfree(t->bytes);
	free(n),free(t);
	log_info("ext metadata buffer self test: %s",r?"FAIL":"PASS");
	return r;
}
static int ext_buffer_test(void){return run_fixture(false);}
static int ext_listing_test(void){return run_fixture(true);}
enum corrupt_dir{ZERO_REC,LONG_REC,LONG_NAME};

static int run_corrupt_dir(enum corrupt_dir kind){
	struct fixture*t=zalloc(sizeof(*t));
	filesystem*fs=filesystem_new();
	file*root=file_new();
	ext_dirloc loc;
	int r=ENOMEM;
	if(!t||!fs||!root)goto out;
	t->size=BLOCKS*BLOCK;
	if(!(t->bytes=vzalloc(t->size)))goto out;
	format(t);
	uint8_t*dir=t->bytes+7*BLOCK;
	memzero(dir,BLOCK);
	if(kind!=ZERO_REC){
		/* An unused record up to a last one that overruns the block or its own name. */
		ext_put_le16(dir+4,BLOCK-8);
		dir+=BLOCK-8;
		ext_put_le16(dir+4,kind==LONG_REC?12:8);
		if(kind==LONG_NAME)dir[6]=1;
	}
	blk_queue_init(&t->queue);
	t->disk=(gendisk){.registered=true,.ops=&ops,.private=t,.queue=&t->queue,
		.logical_block_size=BLOCK_SECTOR_SIZE,.capacity=t->size/BLOCK_SECTOR_SIZE};
	init_rwsem(&t->disk.media_lock);
	fs->source=&t->disk,fs->drv=&ext4_driver,fs->mount_flags=MS_RDONLY;
	root->fs=filesystem_ref(fs),root->type=FILE_FOLDER,root->flags=FILE_RW;
	r=ext_super_mount(fs,root);
	if(r){
		log_error("ext corrupt-dir fixture mount failed: %s",strerror(r));
	}else{
		r=ext_dir_nth(((ext_super*)fs->userdata)->root,0,&loc);
		int lookup=ext_dir_find(((ext_super*)fs->userdata)->root,"missing",&loc);
		if(r!=EIO||lookup!=EIO||t->disk.write_ops){
			log_error("FAIL: corrupt ext directory %d: read %d, lookup %d",(int)kind,r,lookup);
			r=EIO;
		}else r=0;
	}
out:
	if(root)file_unref(root);
	if(fs&&fs->userdata){
		dcache_invalidate(fs);
		if(ext_super_umount(fs)&&!r)r=EIO;
	}
	if(fs&&!selftest_filesystem_release(fs))r=EIO;
	if(t&&t->bytes)vfree(t->bytes);
	free(t);
	return r;
}
static int ext_corrupt_dir_test(void){
	return run_corrupt_dir(ZERO_REC)?:run_corrupt_dir(LONG_REC)?:run_corrupt_dir(LONG_NAME);
}
REGISTER_DRIVER_SELFTEST(ext_buffer,"ext-buffer","ext metadata ordering and cache hits",ext_buffer_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(ext_listing,"ext-listing","warm ext metadata listing",ext_listing_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(ext_corrupt_dir,"ext-corrupt-dir","read-only ext directory corruption",ext_corrupt_dir_test,SELFTEST_DEFAULT);
