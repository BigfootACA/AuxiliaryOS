/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/ext4/ext4.h"
#include"../../drivers/storage/block/loop-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/task/fd.h>
#include<kernel/task/task.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/fs-release.h>
#include<kernel/fs/dcache.h>

#define BLOCK 4096U
#define BLOCKS 128U
#define INODES 32U
#define INODE_BYTES 256U
#define JOURNAL_INO 8U
#define JOURNAL_BLOCKS 12U
#define FIRST_DATA 19U
#define TEST_EVENTS 512U
#define JBD2_MAGIC 0xc03b3998U
#define JBD2_COMMIT 2U

typedef struct test_event{
	bool flush;
	uint64_t block;
	uint64_t offset;
	size_t length;
	uint8_t head[8];
	uint8_t data[BLOCK];
}test_event;

typedef struct test_trace{
	test_event*events;
	unsigned count;
}test_trace;

typedef struct test_disk{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	uint8_t*pristine;
	test_event events[TEST_EVENTS];
	unsigned event_count;
	int fail_event;
	int fail_read_block;
	unsigned injected_events;
	unsigned injected;
}test_disk;

static int mount_test_disk(test_disk*test,filesystem**fs,file**root);
static int unmount_test_disk(filesystem**fs,file**root);
static void reset_events(test_disk*test);
extern unsigned selftest_removed_dir(file*root);

static uint32_t be32(const uint8_t*raw){
	return ((uint32_t)raw[0]<<24)|((uint32_t)raw[1]<<16)|
		((uint32_t)raw[2]<<8)|raw[3];
}

static void put_be32(uint8_t*raw,uint32_t value){
	raw[0]=(uint8_t)(value>>24),raw[1]=(uint8_t)(value>>16);
	raw[2]=(uint8_t)(value>>8),raw[3]=(uint8_t)value;
}

static int test_submit(gendisk*disk,bio*b){
	test_disk*test=disk->private;
	uint64_t offset=b->sector*BLOCK_SECTOR_SIZE;
	uint64_t size=(uint64_t)BLOCKS*BLOCK;
	size_t length=0,done=0;
	unsigned index;
	if(unlikely(!test||!b||(b->op!=BIO_READ&&b->op!=BIO_WRITE)))RET(EINVAL);
	for(size_t i=0;i<b->vec_count;i++){
		if(unlikely(b->vecs[i].len>BLOCK-length))RET(EIO);
		length+=b->vecs[i].len;
	}
	if(unlikely(offset>size||length>size-offset))RET(EIO);
	if(b->op==BIO_READ&&test->fail_read_block>=0&&
		offset/(uint64_t)BLOCK==(uint64_t)test->fail_read_block){
		test->injected++;
		test->injected_events=test->event_count;
		RET(EIO);
	}
	if(b->op==BIO_WRITE){
		index=test->event_count++;
		if(unlikely(index>=TEST_EVENTS))RET(ENOSPC);
		test->events[index]=(test_event){
			.flush=false,.block=offset/BLOCK,.offset=offset,.length=length,
		};
		for(size_t i=0;i<b->vec_count;i++){
			const bio_vec*vec=b->vecs+i;
			memcpy(test->events[index].data+done,vec->data,vec->len);
			if(done<sizeof(test->events[index].head)){
				size_t copy=MIN(vec->len,
					sizeof(test->events[index].head)-done);
				memcpy(test->events[index].head+done,vec->data,copy);
			}
			done+=vec->len;
		}
		/* -2 keeps failing every write and flush, as dead media does. */
		if((int)index==test->fail_event||test->fail_event==-2){
			test->injected++;
			RET(EIO);
		}
	}
	for(size_t i=0;i<b->vec_count;i++){
		const bio_vec*vec=b->vecs+i;
		if(b->op==BIO_READ)memcpy(vec->data,test->data+offset,vec->len);
		else memcpy(test->data+offset,vec->data,vec->len);
		offset+=vec->len;
	}
	bio_endio(b,0);
	return 0;
}

static int test_flush(gendisk*disk){
	test_disk*test=disk->private;
	unsigned index;
	if(unlikely(!test))RET(EINVAL);
	index=test->event_count++;
	if(unlikely(index>=TEST_EVENTS))RET(ENOSPC);
	test->events[index]=(test_event){.flush=true};
	if((int)index==test->fail_event||test->fail_event==-2){
		test->injected++;
		RET(EIO);
	}
	return 0;
}

static const block_device_operations test_ops={.submit=test_submit,.flush=test_flush};
static const block_device_operations test_noflush_ops={.submit=test_submit};
static bool test_flush_unsupported(gendisk*disk){
	(void)disk;
	return false;
}
static const block_device_operations test_explicit_noflush_ops={
	.submit=test_submit,.flush_supported=test_flush_unsupported,
};

static uint8_t*inode_bytes(test_disk*test,uint32_t ino){
	return test->data+4*BLOCK+(size_t)(ino-1)*INODE_BYTES;
}

static void test_format(test_disk*test){
	uint8_t*sb=test->data+1024,*group=test->data+BLOCK;
	uint8_t*root=inode_bytes(test,EXT_ROOT_INO);
	uint8_t*journal=inode_bytes(test,JOURNAL_INO);
	uint8_t*dir=test->data+6*BLOCK;
	uint8_t*jblock=test->data+7*BLOCK;
	memzero(test->data,BLOCKS*BLOCK);
	test->data[2*BLOCK]=0xff;
	test->data[2*BLOCK+1]=0xff;
	test->data[2*BLOCK+2]=0x07;
	test->data[3*BLOCK]=0xff;
	test->data[3*BLOCK+1]=0x03;
	ext_put_le32(sb,INODES);
	ext_put_le32(sb+4,BLOCKS);
	ext_put_le32(sb+12,BLOCKS-FIRST_DATA);
	ext_put_le32(sb+16,INODES-10);
	ext_put_le32(sb+24,2);
	ext_put_le32(sb+28,2);
	ext_put_le32(sb+32,BLOCKS);
	ext_put_le32(sb+36,BLOCKS);
	ext_put_le32(sb+40,INODES);
	ext_put_le16(sb+56,EXT_MAGIC);
	ext_put_le16(sb+58,EXT_VALID_FS);
	ext_put_le32(sb+76,1);
	ext_put_le32(sb+84,11);
	ext_put_le16(sb+88,INODE_BYTES);
	ext_put_le32(sb+92,EXT_COMPAT_HAS_JOURNAL);
	ext_put_le32(sb+96,EXT_INCOMPAT_FILETYPE|EXT_INCOMPAT_EXTENTS);
	ext_put_le32(sb+224,JOURNAL_INO);
	ext_put_le32(group,2);
	ext_put_le32(group+4,3);
	ext_put_le32(group+8,4);
	ext_put_le16(group+12,BLOCKS-FIRST_DATA);
	ext_put_le16(group+14,INODES-10);
	ext_put_le16(group+16,1);
	ext_put_le16(root,S_IFDIR|0755);
	ext_put_le32(root+4,BLOCK);
	ext_put_le16(root+26,2);
	ext_put_le32(root+28,BLOCK/512U);
	ext_put_le32(root+40,6);
	ext_put_le16(root+128,32);
	ext_put_le16(journal,S_IFREG|0600);
	ext_put_le32(journal+4,JOURNAL_BLOCKS*BLOCK);
	ext_put_le16(journal+26,1);
	ext_put_le32(journal+28,JOURNAL_BLOCKS*BLOCK/512U);
	for(unsigned i=0;i<JOURNAL_BLOCKS;i++)
		ext_put_le32(journal+40+i*4U,7+i);
	ext_put_le16(journal+128,32);
	ext_put_le32(dir,EXT_ROOT_INO);
	ext_put_le16(dir+4,12);
	dir[6]=1,dir[7]=EXT_FT_DIR,dir[8]='.';
	ext_put_le32(dir+12,EXT_ROOT_INO);
	ext_put_le16(dir+16,BLOCK-12);
	dir[18]=2,dir[19]=EXT_FT_DIR,dir[20]='.',dir[21]='.';
	put_be32(jblock,JBD2_MAGIC);
	put_be32(jblock+4,4);
	put_be32(jblock+12,BLOCK);
	put_be32(jblock+16,JOURNAL_BLOCKS);
	put_be32(jblock+20,1);
	put_be32(jblock+24,1);
	put_be32(jblock+28,0);
}

static void test_init_super(ext_super*sb,uint8_t*data){
	uint8_t*sbraw=data+1024;
	memzero(sb,sizeof(*sb));
	memcpy(sb->raw_super,sbraw,1024);
	sb->block_size=BLOCK;
	sb->inode_size=INODE_BYTES;
	sb->desc_size=32;
	sb->blocks_count=BLOCKS;
	sb->blocks_per_group=BLOCKS;
	sb->inodes_per_group=INODES;
	sb->group_count=1;
	sb->inode_count=INODES;
	sb->first_data_block=0;
	sb->compat=ext_get_le32(sbraw+92);
	sb->incompat=ext_get_le32(sbraw+96);
	sb->ro_compat=ext_get_le32(sbraw+100);
	sb->has_filetype=!!(sb->incompat&EXT_INCOMPAT_FILETYPE);
	sb->has_extents=!!(sb->incompat&EXT_INCOMPAT_EXTENTS);
	sb->csum_seed=ext_crc32c(~0U,sbraw+104,16);
}

static void test_update_csum(test_disk*test){
	uint8_t*data=test->data,*group=data+BLOCK,*dir=data+6*BLOCK;
	ext_super sb;
	ext_node node;
	uint32_t block_csum,inode_csum;
	test_init_super(&sb,data);
	if(!(sb.ro_compat&EXT_RO_METADATA_CSUM))return;
	ext_put_le16(dir+16,BLOCK-24);
	memzero(dir+BLOCK-12,12);
	memzero(&node,sizeof(node));
	node.sb=&sb,node.ino=EXT_ROOT_INO;
	node.csum_seed=ext_inode_csum_seed(&sb,EXT_ROOT_INO,
		ext_get_le32(inode_bytes(test,EXT_ROOT_INO)+100));
	ext_dir_csum_set(&node,dir);
	block_csum=ext_crc32c(sb.csum_seed,data+2*BLOCK,sb.blocks_per_group/8U);
	inode_csum=ext_crc32c(sb.csum_seed,data+3*BLOCK,sb.inodes_per_group/8U);
	ext_put_le16(group+24,(uint16_t)block_csum);
	ext_put_le16(group+26,(uint16_t)inode_csum);
	ext_put_le16(group+30,ext_group_csum(&sb,0,group));
	for(uint32_t ino=1;ino<=INODES;ino++){
		uint8_t*raw=inode_bytes(test,ino);
		if(!ext_get_le16(raw))continue;
		memzero(&node,sizeof(node));
		node.sb=&sb,node.ino=ino;
		node.csum_seed=ext_inode_csum_seed(&sb,ino,ext_get_le32(raw+100));
		ext_inode_csum_set(&node,raw);
	}
	ext_super_csum_set(&sb);
	memcpy(data+1024,sb.raw_super,1024);
}

static void test_extent_csum_set(ext_node*node,uint8_t*raw){
	ext_super*sb=node->sb;
	uint32_t entries=ext_get_le16(raw+2),max=ext_get_le16(raw+4),offset;
	if(ext_get_le16(raw)!=EXT_EXT_MAGIC||!max||entries>max)return;
	offset=12U+12U*max;
	if(offset+4U>sb->block_size)return;
	ext_put_le32(raw+offset,ext_crc32c(node->csum_seed,raw,offset));
}

static void test_enable_csum(test_disk*test,bool fragmented){
	uint8_t*data=test->data,*sbraw=data+1024,*group=data+BLOCK;
	uint8_t*bitmap=data+2*BLOCK,*journal=inode_bytes(test,JOURNAL_INO);
	uint8_t*leaf=data+19*BLOCK;
	ext_super sb;
	ext_node node;
	ext_put_le32(sbraw+100,ext_get_le32(sbraw+100)|EXT_RO_METADATA_CSUM);
	sbraw[EXT_SUPER_CSUM_TYPE_OFF]=EXT_CSUM_TYPE_CRC32C;
	if(fragmented){
		bitmap[19/8]|=(uint8_t)(1U<<(19&7));
		ext_put_le16(group+12,ext_get_le16(group+12)-1);
		ext_put_le32(sbraw+12,ext_get_le32(sbraw+12)-1);
		ext_put_le32(journal+32,EXT_EXTENTS_FL);
		memzero(journal+40,60);
		ext_put_le16(journal+40,EXT_EXT_MAGIC);
		ext_put_le16(journal+42,1);
		ext_put_le16(journal+44,4);
		ext_put_le16(journal+46,1);
		ext_put_le32(journal+52,0);
		ext_put_le32(journal+56,19);
		ext_put_le16(journal+60,0);
		ext_put_le16(journal+62,0);
		ext_put_le32(journal+28,ext_get_le32(journal+28)+BLOCK/512U);
		memzero(leaf,BLOCK);
		ext_put_le16(leaf,EXT_EXT_MAGIC);
		ext_put_le16(leaf+2,1);
		ext_put_le16(leaf+4,(BLOCK-12U-4U)/12U);
		ext_put_le16(leaf+6,0);
		ext_put_le32(leaf+12,0);
		ext_put_le16(leaf+16,JOURNAL_BLOCKS);
		ext_put_le16(leaf+18,0);
		ext_put_le32(leaf+20,7);
	}
	test_init_super(&sb,data);
	if(fragmented){
		memzero(&node,sizeof(node));
		node.sb=&sb,node.ino=JOURNAL_INO;
		node.csum_seed=ext_inode_csum_seed(&sb,JOURNAL_INO,
			ext_get_le32(journal+100));
		test_extent_csum_set(&node,leaf);
	}
	test_update_csum(test);
}

static void test_add_orphan(test_disk*test,uint32_t ino,uint64_t block){
	uint8_t*data=test->data,*sbraw=data+1024,*group=data+BLOCK;
	uint8_t*block_bitmap=data+2*BLOCK,*inode_bitmap=data+3*BLOCK;
	uint8_t*raw=inode_bytes(test,ino);
	memzero(raw,INODE_BYTES);
	ext_put_le16(raw,S_IFREG|0644);
	ext_put_le32(raw+4,BLOCK);
	ext_put_le32(raw+28,BLOCK/512U);
	ext_put_le16(raw+26,0);
	ext_put_le32(raw+40,(uint32_t)block);
	ext_put_le16(raw+128,32);
	inode_bitmap[(ino-1)/8]|=(uint8_t)(1U<<((ino-1)&7));
	block_bitmap[block/8]|=(uint8_t)(1U<<(block&7));
	ext_put_le32(sbraw+12,ext_get_le32(sbraw+12)-1);
	ext_put_le32(sbraw+16,ext_get_le32(sbraw+16)-1);
	ext_put_le16(group+12,ext_get_le16(group+12)-1);
	ext_put_le16(group+14,ext_get_le16(group+14)-1);
	ext_put_le32(sbraw+232,ino);
}

static bool test_bit_set(const uint8_t*bitmap,uint32_t bit){
	return !!(bitmap[bit/8]&(1U<<(bit&7)));
}

static int test_check_clean_counts(test_disk*test){
	const uint8_t*data=test->data,*sbraw=data+1024,*group=data+BLOCK;
	uint32_t used_blocks=0,used_inodes=0;
	uint16_t state;
	for(uint32_t i=0;i<BLOCKS;i++)if(test_bit_set(data+2*BLOCK,i))used_blocks++;
	for(uint32_t i=0;i<INODES;i++)if(test_bit_set(data+3*BLOCK,i))used_inodes++;
	if(ext_get_le32(sbraw+12)!=BLOCKS-used_blocks)return EIO;
	if(ext_get_le16(group+12)!=BLOCKS-used_blocks)return EIO;
	if(ext_get_le32(sbraw+16)!=INODES-used_inodes)return EIO;
	if(ext_get_le16(group+14)!=INODES-used_inodes)return EIO;
	state=ext_get_le16(sbraw+58);
	if(!(state&EXT_VALID_FS)||(state&EXT_ERROR_FS))return EIO;
	if(ext_get_le32(sbraw+96)&EXT_INCOMPAT_RECOVER)return EIO;
	return 0;
}

static int test_check_orphan_clean(test_disk*test,uint32_t ino,uint64_t block){
	const uint8_t*data=test->data,*sbraw=data+1024;
	if(ext_get_le32(sbraw+232))return EIO;
	if(ext_get_le16(inode_bytes(test,ino)))return EIO;
	if(test_bit_set(data+3*BLOCK,ino-1))return EIO;
	if(test_bit_set(data+2*BLOCK,(uint32_t)block))return EIO;
	return test_check_clean_counts(test);
}

static int test_recover_orphan_twice(test_disk*test,const uint8_t*snapshot,
uint32_t ino,uint64_t block){
	filesystem*fs=NULL;
	file*root=NULL;
	int r;
	memcpy(test->data,snapshot,(size_t)BLOCKS*BLOCK);
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	if(r){
		unmount_test_disk(&fs,&root);
		return r;
	}
	if(!fs->userdata||((ext_super*)fs->userdata)->read_only){
		unmount_test_disk(&fs,&root);
		return EIO;
	}
	r=unmount_test_disk(&fs,&root);
	if(r)return r;
	if((r=test_check_orphan_clean(test,ino,block))!=0)return r;
	fs=NULL,root=NULL;
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	if(r){
		unmount_test_disk(&fs,&root);
		return r;
	}
	if(!fs->userdata||((ext_super*)fs->userdata)->read_only){
		unmount_test_disk(&fs,&root);
		return EIO;
	}
	if((r=unmount_test_disk(&fs,&root))!=0)return r;
	return test_check_orphan_clean(test,ino,block);
}

static int test_write_fill(file*fo,off_t off,uint8_t fill,size_t length){
	uint8_t*buffer=malloc(length);
	size_t done=0;
	int r;
	if(!buffer)return ENOMEM;
	memset(buffer,fill,length);
	r=file_write_at(fo,off,buffer,length,&done);
	free(buffer);
	if(r)return r;
	return done==length?0:EIO;
}

static int mount_source_disk_flags(test_disk*test,gendisk*disk,uint64_t flags,
	filesystem**fs,file**root){
	(void)test;
	if(!(*fs=filesystem_new()))return ENOMEM;
	(*fs)->drv=&ext4_driver;
	(*fs)->source=disk;
	(*fs)->mount_flags=flags;
	if(!(*root=file_new()))return ENOMEM;
	(*root)->fs=filesystem_ref(*fs);
	(*root)->flags=FILE_RW;
	return ext_super_mount(*fs,*root);
}

static int mount_source_disk(test_disk*test,gendisk*disk,filesystem**fs,file**root){
	return mount_source_disk_flags(test,disk,0,fs,root);
}

static int mount_readonly_test_disk(test_disk*test,filesystem**fs,file**root){
	return mount_source_disk_flags(test,&test->disk,MS_RDONLY,fs,root);
}

static int mount_test_disk(test_disk*test,filesystem**fs,file**root){
	return mount_source_disk(test,&test->disk,fs,root);
}

static int unmount_test_disk(filesystem**fs,file**root){
	int r=0;
	if(*root)file_unref(*root),*root=NULL;
	if(*fs){
		dcache_invalidate(*fs);
		if((*fs)->userdata){
			r=ext_super_umount(*fs);
			if(r&&(*fs)->userdata)return r;
		}
		if(!selftest_filesystem_release(*fs))r=EBUSY;
		*fs=NULL;
	}
	return r;
}

static int test_dm_map(test_disk*lower,gendisk**out){
	gendisk*ref=blk_disk_get(&lower->disk);
	dm_target target={0};
	int r;
	if(!ref)return ENODEV;
	r=dm_target_linear(&target,0,lower->disk.capacity,ref,0);
	if(r){
		blk_disk_put(ref);
		return r;
	}
	r=dm_create("ext4-test",NULL,&target,1,false,out);
	if(r)dm_target_destroy(&target);
	return r;
}

static void reset_events(test_disk*test){
	test->event_count=0;
	test->fail_event=-1;
	test->fail_read_block=-1;
	test->injected_events=0;
	test->injected=0;
}

static test_trace*test_trace_save(const test_disk*test){
	test_trace*trace=malloc(sizeof(*trace));
	size_t size=test->event_count?(size_t)test->event_count*sizeof(*trace->events):1;
	if(!trace)return NULL;
	trace->events=malloc(size);
	if(!trace->events){
		free(trace);
		return NULL;
	}
	trace->count=test->event_count;
	if(trace->count)
		memcpy(trace->events,test->events,(size_t)trace->count*sizeof(*trace->events));
	return trace;
}

static void test_trace_release(test_trace*trace){
	if(!trace)return;
	free(trace->events);
	free(trace);
}

static unsigned test_last_flush(const test_event*events,unsigned limit){
	unsigned last=0;
	for(unsigned i=0;i<limit;i++)
		if(events[i].flush)last=i;
	return last;
}

static void test_apply_events(uint8_t*out,const uint8_t*base,
const test_event*events,unsigned limit,bool durable_only){
	unsigned end=durable_only?test_last_flush(events,limit):limit;
	memcpy(out,base,(size_t)BLOCKS*BLOCK);
	for(unsigned i=0;i<end;i++){
		const test_event*event=&events[i];
		if(event->flush)continue;
		if(unlikely(event->offset+event->length>(uint64_t)BLOCKS*BLOCK))
			continue;
		memcpy(out+event->offset,event->data,event->length);
	}
}

static int test_check_namespace(test_disk*test,const uint8_t*snapshot,
const char*name,bool expect_new){
	filesystem*fs=NULL;
	file*root=NULL,*fo=NULL;
	int r;
	memcpy(test->data,snapshot,(size_t)BLOCKS*BLOCK);
	for(unsigned round=0;round<2;round++){
		reset_events(test);
		fs=NULL,root=NULL;
		r=mount_test_disk(test,&fs,&root);
		if(r){
			unmount_test_disk(&fs,&root);
			return r;
		}
		if(!fs->userdata||((ext_super*)fs->userdata)->read_only){
			unmount_test_disk(&fs,&root);
			return EIO;
		}
		r=file_open(root,&fo,name,FILE_PATH);
		if(expect_new){
			if(r){
				unmount_test_disk(&fs,&root);
				return r;
			}
		}else if(r!=ENOENT){
			unmount_test_disk(&fs,&root);
			return EIO;
		}
		if(fo)file_unref(fo),fo=NULL;
		if((r=unmount_test_disk(&fs,&root))!=0)return r;
		if((r=test_check_clean_counts(test))!=0)return r;
	}
	return 0;
}

static int test_check_payload(test_disk*test,const uint8_t*snapshot,bool expect_new){
	uint8_t*buffer=malloc(BLOCK);
	filesystem*fs=NULL;
	file*root=NULL,*fo=NULL;
	int r;
	if(!buffer)return ENOMEM;
	memcpy(test->data,snapshot,(size_t)BLOCKS*BLOCK);
	for(unsigned round=0;round<2;round++){
		uint64_t size=0;
		size_t done=0;
		reset_events(test);
		fs=NULL,root=NULL;
		r=mount_test_disk(test,&fs,&root);
		if(r)goto out;
		if(!fs->userdata||((ext_super*)fs->userdata)->read_only){
			r=EIO;
			goto out;
		}
		r=file_open(root,&fo,"payload",FILE_RW);
		if(r)goto out;
		r=file_get_size64(fo,&size);
		if(r)goto out;
		if(expect_new){
			if(size!=2*(uint64_t)BLOCK){r=EIO;goto out;}
		}else if(size!=BLOCK){r=EIO;goto out;}
		memset(buffer,0,BLOCK);
		r=file_read_at(fo,0,buffer,BLOCK,&done);
		if(r||done!=BLOCK||buffer[0]!=0x5a||buffer[BLOCK-1]!=0x5a){
			r=EIO;
			goto out;
		}
		if(expect_new){
			memset(buffer,0,BLOCK);
			r=file_read_at(fo,BLOCK,buffer,BLOCK,&done);
			if(r||done!=BLOCK||buffer[0]!=0xa5||buffer[BLOCK-1]!=0xa5){
				r=EIO;
				goto out;
			}
		}
		file_unref(fo),fo=NULL;
		if((r=unmount_test_disk(&fs,&root))!=0)goto out;
		if((r=test_check_clean_counts(test))!=0)goto out;
	}
	r=0;
out:
	if(fo)file_unref(fo);
	if(fs)unmount_test_disk(&fs,&root);
	free(buffer);
	return r;
}

static int test_check_truncate(test_disk*test,const uint8_t*snapshot,bool shrunk){
	uint8_t*buffer=zalloc(2*BLOCK);
	filesystem*fs=NULL;
	file*root=NULL,*fo=NULL;
	int r;
	if(!buffer)return ENOMEM;
	memcpy(test->data,snapshot,(size_t)BLOCKS*BLOCK);
	for(unsigned round=0;round<2;round++){
		uint64_t size=0,physical=0;
		size_t done=0,expected=shrunk?BLOCK+1:2*BLOCK;
		bool unwritten=true;
		reset_events(test);
		fs=NULL,root=NULL;
		r=mount_test_disk(test,&fs,&root);
		if(r)goto out;
		if(!fs->userdata||((ext_super*)fs->userdata)->read_only){
			r=EIO;
			goto out;
		}
		r=file_open(root,&fo,"truncate",FILE_RW);
		if(r)goto out;
		r=file_get_size64(fo,&size);
		if(r||size!=expected){r=EIO;goto out;}
		memset(buffer,0,2*BLOCK);
		r=file_read_at(fo,0,buffer,expected,&done);
		if(r||done!=expected){r=EIO;goto out;}
		for(size_t i=0;i<expected;i++){
			uint8_t want=i<BLOCK?0x41:0x42;
			if(buffer[i]!=want){r=EIO;goto out;}
		}
		if(shrunk){
			ext_node*node=fo->userdata;
			r=ext_map_block(node,1,false,&physical,&unwritten);
			if(r||unwritten||physical>=BLOCKS){r=EIO;goto out;}
			for(size_t i=1;i<BLOCK;i++)
				if(test->data[physical*BLOCK+i]!=0){r=EIO;goto out;}
		}
		file_unref(fo),fo=NULL;
		if((r=unmount_test_disk(&fs,&root))!=0)goto out;
		if((r=test_check_clean_counts(test))!=0)goto out;
	}
	r=0;
out:
	if(fo)file_unref(fo);
	if(fs)unmount_test_disk(&fs,&root);
	free(buffer);
	return r;
}

static void test_superblock_csum_set(uint8_t*super){
	if((ext_get_le32(super+100)&EXT_RO_METADATA_CSUM)&&
		super[EXT_SUPER_CSUM_TYPE_OFF]==EXT_CSUM_TYPE_CRC32C)
		ext_put_le32(super+EXT_SUPER_CSUM_OFF,
			ext_crc32c(~0U,super,EXT_SUPER_CSUM_OFF));
}

static bool test_superblock_csum_valid(const uint8_t*super){
	if(!(ext_get_le32(super+100)&EXT_RO_METADATA_CSUM))return true;
	return super[EXT_SUPER_CSUM_TYPE_OFF]==EXT_CSUM_TYPE_CRC32C&&
		ext_get_le32(super+EXT_SUPER_CSUM_OFF)==
			ext_crc32c(~0U,super,EXT_SUPER_CSUM_OFF);
}

static int test_prepare_error_fixture(test_disk*test,bool home_error,
bool journal_error,bool pending){
	uint8_t*clean=malloc(BLOCK);
	uint8_t*raw;
	if(!clean)return ENOMEM;
	memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
	test_enable_csum(test,false);
	test_add_orphan(test,12,20);
	test_update_csum(test);
	if(home_error){
		ext_put_le16(test->data+1024+58,EXT_VALID_FS|EXT_ERROR_FS);
		test_superblock_csum_set(test->data+1024);
	}
	if(!pending){
		if(journal_error)put_be32(test->data+7*BLOCK+32,5);
		free(clean);
		return 0;
	}
	memcpy(clean,test->data,BLOCK);
	ext_put_le16(clean+1024+58,EXT_VALID_FS);
	test_superblock_csum_set(clean+1024);
	raw=test->data+8*BLOCK;
	memzero(raw,BLOCK);
	put_be32(raw,JBD2_MAGIC);
	put_be32(raw+4,1);
	put_be32(raw+8,1);
	put_be32(raw+12,0);
	raw[18]=0,raw[19]=2;
	put_be32(raw+20,21);
	raw[26]=0,raw[27]=10;
	memcpy(test->data+9*BLOCK,clean,BLOCK);
	memcpy(test->data+10*BLOCK,"REPLAY-ERR",10);
	raw=test->data+11*BLOCK;
	memzero(raw,BLOCK);
	put_be32(raw,JBD2_MAGIC);
	put_be32(raw+4,JBD2_COMMIT);
	put_be32(raw+8,1);
	raw=test->data+7*BLOCK;
	put_be32(raw+24,1);
	put_be32(raw+28,1);
	put_be32(raw+32,journal_error?5:0);
	ext_put_le32(test->data+1024+96,
		ext_get_le32(test->data+1024+96)|EXT_INCOMPAT_RECOVER);
	test_superblock_csum_set(test->data+1024);
	free(clean);
	return 0;
}

static int test_check_error_mount(test_disk*test,const uint8_t*snapshot,
bool expect_marker){
	filesystem*fs=NULL;
	file*root=NULL;
	int r;
	memcpy(test->data,snapshot,(size_t)BLOCKS*BLOCK);
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	if(r){
		unmount_test_disk(&fs,&root);
		return r;
	}
	if(!fs->userdata||!((ext_super*)fs->userdata)->read_only||
		!(fs->mount_flags&MS_RDONLY)){
		r=EIO;
		goto out;
	}
	if(!(ext_get_le16(test->data+1024+58)&EXT_ERROR_FS)){
		r=EIO;
		goto out;
	}
	if(!test_superblock_csum_valid(test->data+1024)){
		r=EIO;
		goto out;
	}
	if(ext_get_le32(test->data+1024+232)!=12){
		r=EIO;
		goto out;
	}
	if(!test_bit_set(test->data+3*BLOCK,11)||
		!ext_get_le16(inode_bytes(test,12))){
		r=EIO;
		goto out;
	}
	if(be32(test->data+7*BLOCK+28)!=0||be32(test->data+7*BLOCK+32)!=0){
		r=EIO;
		goto out;
	}
	if(expect_marker&&memcmp(test->data+21*BLOCK,"REPLAY-ERR",10)!=0){
		r=EIO;
		goto out;
	}
	r=unmount_test_disk(&fs,&root);
	return r;
out:
	if(fs)unmount_test_disk(&fs,&root);
	return r;
}

static bool test_error_interruption(test_disk*test,const uint8_t*base,
uint8_t*post,uint8_t*snap){
	filesystem*fs=NULL;
	file*root=NULL;
	test_trace*trace=NULL;
	unsigned events=0,boundary,durable;
	bool ok=false;
	int r;
	memcpy(test->data,base,(size_t)BLOCKS*BLOCK);
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	trace=test_trace_save(test);
	events=trace?trace->count:0;
	if(r){
		unmount_test_disk(&fs,&root);
		goto out;
	}
	unmount_test_disk(&fs,&root);
	if(!trace)goto out;
	ok=true;
	for(boundary=0;boundary<=events&&ok;boundary++){
		for(durable=0;durable<2;durable++){
			test_apply_events(snap,base,trace->events,
				boundary,durable!=0);
			if(test_check_error_mount(test,snap,false)!=0){
				log_error("error recovery boundary %u durable %u failed (events %u)",
					boundary,durable,events);
				ok=false;
				break;
			}
			memcpy(post,test->data,(size_t)BLOCKS*BLOCK);
			if(test_check_error_mount(test,post,false)!=0){
				log_error("second error recovery boundary %u durable %u failed (events %u)",
					boundary,durable,events);
				ok=false;
				break;
			}
		}
	}
out:
	test_trace_release(trace);
	return ok;
}

static int test_checksum_priority(void){
	ext_super sb;
	uint8_t desc[64]={0},group[4]={0},zero[2]={0};
	uint32_t expected;
	memzero(&sb,sizeof(sb));
	sb.ro_compat=EXT_RO_GDT_CSUM|EXT_RO_METADATA_CSUM;
	sb.has_64bit=true;
	sb.desc_size=64;
	sb.csum_seed=0x12345678U;
	desc[0]=0x11,desc[12]=0x22,desc[32]=0x33,desc[63]=0x44;
	expected=ext_crc32c(sb.csum_seed,group,sizeof(group));
	expected=ext_crc32c(expected,desc,30);
	expected=ext_crc32c(expected,zero,sizeof(zero));
	expected=ext_crc32c(expected,desc+32,32);
	return ext_group_csum(&sb,0,desc)==(uint16_t)expected;
}

static int ext4_journal_selftest(void){
	test_disk*test=zalloc(sizeof(*test));
	filesystem*fs=NULL;
	file*root=NULL,*created=NULL;
	unsigned passed=0,failed=0,commit_index=UINT_MAX,healthy_events;
	unsigned home_writes=0;
	bool saw_precommit_flush=false,saw_postcommit_flush=false;
	int r;
	if(!test)return ENOMEM;
	test->data=zalloc(BLOCKS*BLOCK);
	test->pristine=zalloc(BLOCKS*BLOCK);
	if(!test->data||!test->pristine){
		free(test->data),free(test->pristine),free(test);
		return ENOMEM;
	}
	blk_queue_init(&test->queue);
	test->disk=(gendisk){.capacity=BLOCKS*BLOCK/512U,.logical_block_size=BLOCK,
		.registered=true,.queue=&test->queue,.ops=&test_ops,.private=test};
	spinlock_init(&test->disk.claim_lock);
	spinlock_init(&test->disk.lifetime_lock);
	test_format(test);
	memcpy(test->pristine,test->data,BLOCKS*BLOCK);
	#define check(cond,what) do{ \
		if(cond)passed++; \
		else{failed++;log_error("FAIL: %s",what);} \
	}while(0)
	check(test_checksum_priority(),"metadata_csum takes priority over gdt_csum");
	memcpy(test->data,test->pristine,BLOCKS*BLOCK);
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	check(!r&&!selftest_removed_dir(root),"a removed ext4 directory takes no entries");
	check(!unmount_test_disk(&fs,&root),"unmount after the removed directories");
	memcpy(test->data,test->pristine,BLOCKS*BLOCK);
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	check(r==0,"mount the synthetic journal filesystem");
	if(r)goto out;
	reset_events(test);
	r=file_create(root,&created,"created",FILE_RW,0600);
	healthy_events=test->event_count;
	if(r)log_error("ext4 journal selftest create failed: %s",strerror(r));
	check(r==0,"commit a metadata transaction through JBD2");
	if(created)file_unref(created),created=NULL;
	if(r)goto out;
	for(unsigned i=0;i<healthy_events;i++){
		test_event*event=&test->events[i];
		if(event->flush)continue;
		if(be32(event->head)==JBD2_MAGIC&&be32(event->head+4)==JBD2_COMMIT){
			commit_index=i;
			break;
		}
	}
	check(commit_index!=UINT_MAX&&commit_index>0&&commit_index+1<healthy_events,
		"record the commit block between the journal and home writes");
	if(commit_index!=UINT_MAX&&commit_index>0&&commit_index+1<healthy_events){
		saw_precommit_flush=test->events[commit_index-1].flush;
		saw_postcommit_flush=test->events[commit_index+1].flush;
		for(unsigned i=0;i<commit_index;i++){
			test_event*event=&test->events[i];
			if(!event->flush&&event->block<7)home_writes++;
		}
	}
	check(saw_precommit_flush,"flush the journal before the commit block");
	check(saw_postcommit_flush,"flush the commit block before home writes");
	check(home_writes==0,"home metadata is not written before the commit fence");
	check(unmount_test_disk(&fs,&root)==0,"unmount the committed synthetic filesystem");
	memcpy(test->data,test->pristine,BLOCKS*BLOCK);
	fs=NULL,root=NULL,created=NULL;
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	check(r==0,"mount for the preflight capacity checks");
	if(!r){
		ext_super*sb=fs->userdata;
		r=file_create(root,&created,"capacity",FILE_RW,0600);
		if(r)log_error("ext4 preflight create failed: %s",strerror(r));
		check(r==0,"create a file for the preflight capacity checks");
		if(!r){
			size_t done=0;
			uint32_t saved_maxlen=sb->journal_maxlen;
			check(ext_txn_preflight(sb,9)==0,
				"transaction preflight accepts the journal capacity");
			check(ext_txn_preflight(sb,10)==ENOSPC,
				"transaction preflight rejects an oversized journal transaction");
			sb->journal_maxlen=sb->journal_first+EXT_TX_MAX_BLOCKS*2U;
			check(ext_txn_preflight(sb,EXT_TX_MAX_BLOCKS)==0&&
				ext_txn_preflight(sb,EXT_TX_MAX_BLOCKS+1)==ENOSPC,
				"directory-sized transactions accept the limit and reject one block over");
			sb->journal_maxlen=saved_maxlen;
			sb->journal_maxlen=sb->journal_first;
			r=file_write_at(created,BLOCK,"x",1,&done);
			check(r==ENOSPC&&done==0&&!sb->read_only&&!sb->txn_failed,
				"a full journal is refused before metadata mutation");
			sb->journal_maxlen=saved_maxlen;
		}
		if(created)file_unref(created),created=NULL;
		check(unmount_test_disk(&fs,&root)==0,
			"unmount the preflight capacity filesystem");
	}
	{
		const block_device_operations*saved_ops=test->disk.ops;
		bool saved_wc=test->disk.write_caching;
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		test->disk.ops=&test_noflush_ops;
		test->disk.write_caching=true;
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount a journal filesystem without flush support read-only");
		if(!r){
			check(fs->userdata&&((ext_super*)fs->userdata)->read_only&&
				(fs->mount_flags&MS_RDONLY),
				"a journal mount without flush falls back read-only");
			r=file_create(root,&created,"noflush",FILE_RW,0600);
			check(r==EROFS,"the no-flush read-only fallback refuses writes");
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the no-flush fallback filesystem");
		}
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		test->disk.write_caching=false;
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount a write-through but no-flush filesystem writable");
		if(!r){
			check(fs->userdata&&!((ext_super*)fs->userdata)->read_only,
				"a write-through no-flush stack stays writable");
			r=file_create(root,&created,"wt",FILE_RW,0600);
			check(r==0,"create a file on a write-through no-flush stack");
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the write-through no-flush filesystem");
		}
		check(blk_flush_supported(&test->disk),
			"write-through without a flush callback is supported");
		test->disk.ops=&test_explicit_noflush_ops;
		test->disk.write_caching=false;
		check(!blk_flush_supported(&test->disk),
			"explicit stack capability is honored before write-through defaults");
		test->disk.ops=&test_noflush_ops;
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		test->disk.write_caching=true;
		{
			gendisk*mapped=NULL;
			r=test_dm_map(test,&mapped);
			check(r==0,"map a no-flush device through dm-linear");
			if(!r){
				fs=NULL,root=NULL,created=NULL;
				r=mount_source_disk(test,mapped,&fs,&root);
				check(r==0&&fs->userdata&&
					((ext_super*)fs->userdata)->read_only&&
					(fs->mount_flags&MS_RDONLY),
					"a mapped no-flush lower falls back read-only");
				r=file_create(root,&created,"mapped",FILE_RW,0600);
				check(r==EROFS,"the mapped no-flush fallback refuses writes");
				if(created)file_unref(created),created=NULL;
				check(unmount_test_disk(&fs,&root)==0,
					"unmount the mapped no-flush fallback");
				check(dm_remove(mapped)==0,
					"remove the no-flush dm-linear mapping");
			}
		}
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		test->disk.ops=&test_ops;
		test->disk.write_caching=true;
		{
			gendisk*mapped=NULL;
			r=test_dm_map(test,&mapped);
			check(r==0,"map a flush-capable device through dm-linear");
			if(!r){
				fs=NULL,root=NULL,created=NULL;
				r=mount_source_disk(test,mapped,&fs,&root);
				check(r==0&&fs->userdata&&
					!((ext_super*)fs->userdata)->read_only,
					"a mapped flush-capable lower stays writable");
				r=file_create(root,&created,"mapped-ok",FILE_RW,0600);
				check(r==0,"create a file through the mapped flush path");
				if(created)file_unref(created),created=NULL;
				check(unmount_test_disk(&fs,&root)==0,
					"unmount the mapped flush-capable filesystem");
				check(dm_remove(mapped)==0,
					"remove the flush-capable dm-linear mapping");
			}
		}
		test->disk.ops=saved_ops;
		test->disk.write_caching=saved_wc;
	}
	{
		file*backing=NULL;
		gendisk*loop_disk=NULL,*mapped=NULL;
		char loop_name[FILE_NAME_MAX]={0};
		bool loop_ok=false;
		struct loop_device_config config;
		r=shmem_file_create("ext4-loop-backing",(size_t)BLOCKS*BLOCK,
			FILE_READ|FILE_WRITE,&backing);
		check(r==0,"create a deferred backing file for loop flush checks");
		if(!r){
			r=file_pwrite(backing,0,test->pristine,
				(size_t)BLOCKS*BLOCK);
			check(r==0,"fill the loop backing file with an ext filesystem");
		}
		if(!r){
			config=(struct loop_device_config){
				.backing=backing,
				.read_only=false,
				.logical_block_bytes=BLOCK,
			};
			r=loop_configure(&config,loop_name,sizeof(loop_name));
			check(r==0,"configure a writable loop over a buffered backing file");
			loop_ok=!r;
		}
		if(backing)file_unref(backing),backing=NULL;
		if(loop_ok){
			loop_disk=blk_disk_get_by_name(loop_name);
			check(loop_disk!=NULL,"look up the configured loop disk");
		}
		if(loop_disk){
			check(!blk_flush_supported(loop_disk),
				"loop reports flush unsupported");
			check(blk_flush(loop_disk)==EOPNOTSUPP,
				"loop flush reports EOPNOTSUPP");
			fs=NULL,root=NULL;
			r=mount_source_disk(test,loop_disk,&fs,&root);
			check(r==0&&fs->userdata&&
				((ext_super*)fs->userdata)->read_only&&
				(fs->mount_flags&MS_RDONLY),
				"a writable loop over a deferred backing falls back read-only");
			if(!r)check(unmount_test_disk(&fs,&root)==0,
				"unmount the loop read-only fallback");
			else unmount_test_disk(&fs,&root);
			{
				gendisk*ref=blk_disk_get(loop_disk);
				dm_target target={0};
				r=ref?dm_target_linear(&target,0,loop_disk->capacity,
					ref,0):ENODEV;
				if(r&&ref)blk_disk_put(ref);
				else if(!r){
					r=dm_create("ext4-loop-dm",NULL,&target,1,false,
						&mapped);
					if(r)dm_target_destroy(&target);
				}
				check(r==0,"map the deferred loop device through dm-linear");
			}
			if(mapped){
				check(!blk_flush_supported(mapped),
					"dm-linear inherits unsupported loop flush");
				fs=NULL,root=NULL;
				r=mount_source_disk(test,mapped,&fs,&root);
				check(r==0&&fs->userdata&&
					((ext_super*)fs->userdata)->read_only&&
					(fs->mount_flags&MS_RDONLY),
					"dm-linear over loop falls back read-only");
				if(!r)check(unmount_test_disk(&fs,&root)==0,
					"unmount the mapped loop read-only fallback");
				else unmount_test_disk(&fs,&root);
				check(dm_remove(mapped)==0,
					"remove the mapped loop dm device");
				mapped=NULL;
			}
		}
		if(loop_disk)blk_disk_put(loop_disk),loop_disk=NULL;
		if(loop_ok)check(loop_detach(loop_name)==0,
			"detach the loop flush test device");
	}
	{
		static const char payload[4]={'f','r','a','g'};
		char readback[4]={0};
		size_t done=0;
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		test_enable_csum(test,true);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0&&fs->userdata&&!((ext_super*)fs->userdata)->read_only,
			"mount a fragmented metadata_csum journal writable");
		if(!r){
			r=file_create(root,&created,"frag",FILE_RW,0600);
			check(r==0,"create a file through a fragmented journal");
			if(!r){
				r=file_write_at(created,0,payload,sizeof(payload),&done);
				check(r==0&&done==sizeof(payload),
					"write a payload through a fragmented journal");
			}
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the fragmented journal filesystem");
			fs=NULL,root=NULL,created=NULL;
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"remount the fragmented journal filesystem");
			if(!r){
				r=file_open(root,&created,"frag",FILE_RW);
				check(r==0,"open the fragmented journal payload");
				if(!r&&created){
					memset(readback,0,sizeof(readback));
					r=file_read_at(created,0,readback,sizeof(readback),&done);
					check(r==0&&done==sizeof(payload)&&
						!memcmp(readback,payload,sizeof(payload)),
						"the fragmented journal payload survives remount");
				}
				if(created)file_unref(created),created=NULL;
				check(unmount_test_disk(&fs,&root)==0,
					"unmount the remounted fragmented journal");
			}
		}
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		test_enable_csum(test,true);
		test->data[19*BLOCK+4092]^=0x5a;
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0&&fs->userdata&&((ext_super*)fs->userdata)->read_only&&
			(fs->mount_flags&MS_RDONLY),
			"a fragmented journal with a bad leaf checksum falls back read-only");
		check(test->event_count==0,
			"a bad journal extent leaf performs no writes");
		check(unmount_test_disk(&fs,&root)==0,
			"unmount the bad journal extent leaf filesystem");
	}
	{
		uint8_t*orphan_base=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*snap=zalloc((size_t)BLOCKS*BLOCK);
		test_trace*orphan_trace=NULL;
		const uint32_t ino=12;
		const uint64_t block=20;
		unsigned orphan_events=0,first_journal=UINT_MAX,first_bad=UINT_MAX;
		bool saw_dirty=false,flushed_after=false,loop_ok=true;
		if(orphan_base&&snap){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			test_add_orphan(test,ino,block);
			memcpy(orphan_base,test->data,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			orphan_trace=test_trace_save(test);
			orphan_events=orphan_trace?orphan_trace->count:0;
			check(r==0&&fs->userdata&&
				!((ext_super*)fs->userdata)->read_only,
				"mount a clean orphan filesystem");
			for(unsigned i=0;i<orphan_events;i++){
				test_event*event=&orphan_trace->events[i];
				if(!event->flush&&event->offset>=7*(uint64_t)BLOCK&&
					event->offset<19*(uint64_t)BLOCK){
					first_journal=i;
					break;
				}
				if(event->flush){
					if(saw_dirty)flushed_after=true;
					continue;
				}
				if(event->offset<=1024&&event->offset+event->length>=2048){
					uint64_t rel=1024-event->offset;
					if(rel+1024<=event->length){
						const uint8_t*sbe=event->data+rel;
						if((ext_get_le32(sbe+96)&EXT_INCOMPAT_RECOVER)&&
							!(ext_get_le16(sbe+58)&EXT_VALID_FS)){
							saw_dirty=true;
							flushed_after=false;
						}
					}
				}
			}
			check(saw_dirty&&flushed_after&&first_journal!=UINT_MAX,
				"orphan cleanup persists and flushes the dirty superblock first");
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the recorded orphan filesystem");
			for(unsigned boundary=0;boundary<=orphan_events&&loop_ok;boundary++){
				for(unsigned durable=0;durable<2;durable++){
					test_apply_events(snap,orphan_base,
						orphan_trace->events,boundary,durable!=0);
					if(test_recover_orphan_twice(test,snap,ino,block)!=0){
						loop_ok=false;
						first_bad=boundary;
						break;
					}
				}
			}
			check(loop_ok,
				"orphan cleanup recovers twice at every write and flush");
			if(!loop_ok)
				log_error("orphan cleanup fault boundary %u failed",first_bad);
		}else check(false,"allocate orphan fault snapshots");
		test_trace_release(orphan_trace);
		free(orphan_base);
		free(snap);
	}
	{
		uint8_t*csum_base=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*snap=zalloc((size_t)BLOCKS*BLOCK);
		test_trace*csum_trace=NULL;
		unsigned saved_lbs=test->disk.logical_block_size;
		unsigned first_sec=UINT_MAX,second_sec=UINT_MAX,healthy=0;
		if(csum_base&&snap){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			test_enable_csum(test,false);
			test_add_orphan(test,12,20);
			test_update_csum(test);
			memcpy(csum_base,test->data,(size_t)BLOCKS*BLOCK);
			test->disk.logical_block_size=512;
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			csum_trace=test_trace_save(test);
			healthy=csum_trace?csum_trace->count:0;
			check(r==0&&fs->userdata&&
				!((ext_super*)fs->userdata)->read_only,
				"mount a metadata_csum orphan filesystem with sector writes");
			if(!r)check(unmount_test_disk(&fs,&root)==0,
				"unmount the metadata_csum orphan filesystem");
			else unmount_test_disk(&fs,&root);
			for(unsigned i=0;i<healthy;i++){
				test_event*event=&csum_trace->events[i];
				if(event->flush||event->offset!=1024||event->length!=512)
					continue;
				if((ext_get_le32(event->data+96)&EXT_INCOMPAT_RECOVER)&&
					!(ext_get_le16(event->data+58)&EXT_VALID_FS)){
					first_sec=i;
					if(i+1<healthy&&!csum_trace->events[i+1].flush&&
						csum_trace->events[i+1].offset==1536&&
						csum_trace->events[i+1].length==512)
						second_sec=i+1;
					break;
				}
			}
			check(first_sec!=UINT_MAX&&second_sec!=UINT_MAX,
				"metadata_csum superblock writes split into dirty sectors");
			if(first_sec!=UINT_MAX){
				test_apply_events(snap,csum_base,csum_trace->events,
					first_sec+1,false);
				memcpy(test->data,snap,(size_t)BLOCKS*BLOCK);
				fs=NULL,root=NULL;
				reset_events(test);
				r=mount_test_disk(test,&fs,&root);
				check(r!=0,"a torn metadata_csum superblock is rejected");
				check(test->event_count==0,
					"a torn metadata_csum superblock performs no writes");
				unmount_test_disk(&fs,&root);
			}
			if(second_sec!=UINT_MAX){
				test_apply_events(snap,csum_base,csum_trace->events,
					second_sec+1,false);
				check(test_recover_orphan_twice(test,snap,12,20)==0,
					"a complete sector-split superblock recovers twice");
			}
			test->disk.logical_block_size=saved_lbs;
		}else check(false,"allocate metadata_csum fault snapshots");
		test_trace_release(csum_trace);
		free(csum_base);
		free(snap);
	}
	{
		uint32_t victim_ino=0;
		memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount for the final close failure test");
		if(!r){
			r=file_create(root,&created,"victim",FILE_RW,0600);
			check(r==0,"create a file for the final close failure test");
			if(!r){
				victim_ino=created->ino;
				check(victim_ino!=0,
					"record the victim inode before unlink");
				r=test_write_fill(created,0,0x55,BLOCK);
				check(r==0,"write data before the final close failure");
				r=file_remove(created);
				check(r==0,"unlink the open file before close");
				reset_events(test);
				check(!buffer_invalidate_buffers(&((ext_super*)fs->userdata)->buffers),
					"invalidate cached metadata before final close injection");
				test->fail_read_block=2;
				r=file_close(created),created=NULL;
				check(r==EIO,
					"explicit close reports the final release failure");
				{
					ext_super*sb=fs?fs->userdata:NULL;
					check(test->injected==1,
						"inject a failure in the final close release");
					check(sb&&sb->txn_depth==0&&sb->tx_count==0,
						"a failed final close leaves no live transaction");
					check(sb&&sb->txn_failed,
						"a failed final close poisons the transaction");
					check(sb&&sb->read_only,
						"a failed final close marks the filesystem read-only");
					if(sb){
						bool finished=false;
						sb->clean_retry=true;
						r=ext_super_shutdown(fs,&finished);
						check(r==EROFS&&finished&&sb->read_only,
							"a failed teardown does not retry a poisoned transaction as writable");
					}
				}
				test->fail_read_block=-1;
			}else if(created)file_unref(created),created=NULL;
			r=unmount_test_disk(&fs,&root);
			check(r==0&&!fs,
				"unmount the recorded close filesystem after the failed teardown");
		}
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0&&fs->userdata&&
			!((ext_super*)fs->userdata)->read_only,
			"remount recovers the orphan after close failure");
		if(!r){
			file*probe=NULL;
			r=file_open(root,&probe,"victim",FILE_PATH);
			check(r==ENOENT,
				"the close-failed victim stays unlinked after recovery");
			if(probe)file_unref(probe);
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the close-failure recovery filesystem");
			check(test_check_clean_counts(test)==0,
				"orphan cleanup after close failure leaves clean counts");
			check(ext_get_le32(test->data+1024+232)==0,
				"orphan cleanup after close failure clears the list");
		}
	}
	/* Corrupt bitmap, pure I/O error, earlier data read error, dead media. */
	for(unsigned mode=0;mode<4;mode++){
		uint8_t probe[BLOCK_SECTOR_SIZE];
		bool corrupt=mode!=1;
		memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
		test_enable_csum(test,false);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		if(!r)r=file_create(root,&created,"marker",FILE_RW,0600);
		ext_super*sb=fs?fs->userdata:NULL;
		check(!r&&sb,"mount for an error marker test");
		if(!r&&sb){
			check(!buffer_invalidate_buffers(&sb->buffers),
				"invalidate metadata before error injection");
			if(mode==2){
				test->fail_read_block=19;
				mutex_lock(&sb->lock);
				r=ext_raw_read(sb,19U*(uint64_t)BLOCK,probe,sizeof(probe));
				mutex_unlock(&sb->lock);
				check(r==EIO,"a data read fails before the corruption");
				test->fail_read_block=-1;
			}
			if(corrupt)test->data[2*BLOCK]^=1U;
			else test->fail_read_block=2;
			r=test_write_fill(created,0,0x5a,BLOCK);
			check(r!=0&&sb->corruption_seen==corrupt,
				"only damaged metadata records corruption");
			test->fail_read_block=-1;
		}
		if(created)file_unref(created),created=NULL;
		if(mode==3){
			test->fail_event=-2;
			r=unmount_test_disk(&fs,&root);
			check(r!=0&&fs&&blk_claimed(&test->disk),
				"a failed error marker write keeps the volume for one retry");
			r=unmount_test_disk(&fs,&root);
			check(r!=0&&!fs&&!blk_claimed(&test->disk),
				"a persistently failing error marker cannot pin the volume");
			test->fail_event=-1;
			continue;
		}
		(void)unmount_test_disk(&fs,&root);
		check(!fs&&!!(ext_get_le16(test->data+1024+58)&EXT_ERROR_FS)==corrupt&&
			test_superblock_csum_valid(test->data+1024),
			"the error marker follows metadata corruption only");
		if(mode==1){
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(!r&&fs->userdata&&!((ext_super*)fs->userdata)->read_only,
				"a transaction I/O error leaves the volume writable");
			check(!unmount_test_disk(&fs,&root),"unmount after the I/O error");
		}
	}
	{
		task*current=task_current();
		fd_table*saved=current?current->files:NULL;
		bool own_files=false;
		if(current&&!current->files){
			current->files=fdtable_new();
			own_files=current->files!=NULL;
		}
		if(current&&current->files){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount for the descriptor close failure test");
			if(!r){
				file*opened=NULL;
				int fd=-1;
				r=file_create(root,&created,"fd-victim",FILE_RW,0600);
				check(r==0,"create a file for the descriptor close failure");
				if(!r){
					r=test_write_fill(created,0,0x55,BLOCK);
					check(r==0,"write data before descriptor close failure");
					fd=fd_install(created,0,0);
					created=NULL;
					check(fd>=0,"install the file as a descriptor");
				}
				if(fd>=0){
					opened=fd_get(fd);
					r=opened?file_remove(opened):EBADF;
					check(r==0,"unlink the open descriptor file");
					if(opened)file_unref(opened);
					opened=NULL;
					reset_events(test);
					check(!buffer_invalidate_buffers(&((ext_super*)fs->userdata)->buffers),
						"invalidate cached metadata before descriptor close injection");
					test->fail_read_block=2;
					r=fd_close(fd);
					check(r==EIO,
						"descriptor close reports the final release failure");
					{
						ext_super*sb=fs?fs->userdata:NULL;
						check(sb&&sb->txn_depth==0&&sb->tx_count==0,
							"a failed descriptor close leaves no live transaction");
						check(sb&&sb->txn_failed&&sb->read_only,
							"a failed descriptor close poisons and marks read-only");
					}
					test->fail_read_block=-1;
				}
				if(created)file_unref(created),created=NULL;
				r=unmount_test_disk(&fs,&root);
				check(r==EROFS&&!fs,
					"unmount after descriptor close reports the close error");
			}
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0&&fs->userdata&&
				!((ext_super*)fs->userdata)->read_only,
				"remount recovers the descriptor close failure");
			if(!r){
				check(unmount_test_disk(&fs,&root)==0,
					"unmount descriptor close recovery filesystem");
				check(test_check_clean_counts(test)==0,
					"descriptor close recovery leaves clean counts");
			}
		}else check(false,"create a descriptor table for close failure test");
		if(own_files){
			fdtable_unref(current->files);
			current->files=saved;
		}
	}
	{
		uint8_t*base=zalloc((size_t)BLOCKS*BLOCK);
		if(base){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			test_add_orphan(test,12,20);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount the cleanup failure reference filesystem");
			if(!r)check(unmount_test_disk(&fs,&root)==0,
				"unmount the cleanup failure reference filesystem");
			else unmount_test_disk(&fs,&root);
			memcpy(test->data,base,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL;
			reset_events(test);
			test->fail_read_block=2;
			r=mount_test_disk(test,&fs,&root);
			check(r==0&&fs->userdata&&
				((ext_super*)fs->userdata)->read_only,
				"an orphan cleanup failure falls back read-only");
			check(test->injected==1,
				"inject a failure during orphan cleanup");
			check(fs&&fs->userdata&&
				((ext_super*)fs->userdata)->txn_depth==0&&
				((ext_super*)fs->userdata)->tx_count==0,
				"a failed orphan cleanup leaves no live transaction");
			check(test->event_count==test->injected_events,
				"a failed orphan cleanup does not attempt a commit");
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the failed orphan cleanup filesystem");
			test->fail_read_block=-1;
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0&&fs->userdata&&
				!((ext_super*)fs->userdata)->read_only,
				"remount completes the failed orphan cleanup");
			if(!r){
				check(unmount_test_disk(&fs,&root)==0,
					"unmount the recovered orphan cleanup filesystem");
				check(test_check_orphan_clean(test,12,20)==0,
					"a recovered orphan cleanup leaves clean state");
			}
		}else check(false,"allocate cleanup failure snapshot");
		free(base);
	}
	{
		unsigned commit_index=UINT_MAX;
		uint8_t*readback=malloc(BLOCK);
		size_t done=0;
		if(!readback){
			check(false,"allocate mapping failure buffer");
		}else{
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount for write mapping failure reference");
			if(!r){
				r=file_create(root,&created,"map",FILE_RW,0600);
				check(r==0,"create the write mapping failure reference");
				if(!r){
					r=test_write_fill(created,0,0x41,BLOCK);
					check(r==0,"write the initial reference block");
					reset_events(test);
					r=test_write_fill(created,BLOCK,0x42,BLOCK);
					check(r==0,"extend the reference mapping");
					for(unsigned i=0;i<test->event_count;i++)
						if(!test->events[i].flush&&
							be32(test->events[i].head)==JBD2_MAGIC&&
							be32(test->events[i].head+4)==JBD2_COMMIT){
							commit_index=i;
							break;
						}
					check(commit_index!=UINT_MAX,
						"record the write commit block");
				}
				if(created)file_unref(created),created=NULL;
				check(unmount_test_disk(&fs,&root)==0,
					"unmount the write mapping failure reference");
			}
			if(commit_index!=UINT_MAX){
				memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
				fs=NULL,root=NULL,created=NULL;
				reset_events(test);
				r=mount_test_disk(test,&fs,&root);
				check(r==0,"mount for the failed write commit");
				r=file_create(root,&created,"map",FILE_RW,0600);
				check(r==0,"create the failed write commit file");
				r=test_write_fill(created,0,0x41,BLOCK);
				check(r==0,"write the initial block before commit failure");
				{
					folio*f=NULL;
					r=filemap_fault(created->f_mapping,0,&f);
					if(!r){folio_unlock(f);folio_put(f);}
				}
				reset_events(test);
				test->fail_event=(int)commit_index;
				r=test_write_fill(created,BLOCK,0x42,BLOCK);
				check(r!=0,"a failed write commit reports an error");
				{
					ext_super*sb=fs->userdata;
					ext_node*node=created->userdata;
					folio*f=NULL;
					check(sb&&sb->txn_failed&&sb->txn_depth==0&&
						sb->tx_count==0,
						"a failed write commit poisons and clears the transaction");
					check(node&&node->size==BLOCK&&node->map_blocks==1,
						"a failed write commit keeps the committed inode size");
					check(created->f_mapping->size==BLOCK,
						"a failed write commit keeps the committed mapping size");
					r=filemap_fault(created->f_mapping,0,&f);
					check(r==EIO&&!f,
						"a new fault after a failed write commit returns EIO");
					if(f){folio_unlock(f);folio_put(f);}
					size_t reads=0;
					r=file_read_at(created,0,readback,1,&reads);
					check(r==EIO,
						"an ordinary read after a failed write returns EIO");
				}
				test->fail_event=-1;
				file_unref(created),created=NULL;
				r=unmount_test_disk(&fs,&root);
				check(r==EROFS&&!fs,
					"unmount after the failed write commit reports the commit error");
				unsigned unmount_events=test->event_count;
				task_msleep(dirty_expire_msecs()+500U);
				check(test->event_count==unmount_events,
					"failed journal teardown stops delayed metadata writeback");
				if(fs)goto out;
				fs=NULL,root=NULL;
				reset_events(test);
				r=mount_test_disk(test,&fs,&root);
				check(r==0,"remount after the failed write commit");
				if(!r){
					uint64_t size=0;
					r=file_open(root,&created,"map",FILE_RW);
					check(r==0,"open the file after failed write commit");
					if(!r&&created){
						r=file_get_size64(created,&size);
						check(r==0&&size==BLOCK,
							"a failed write commit does not persist the extension");
						memset(readback,0,BLOCK);
						r=file_read_at(created,0,readback,BLOCK,&done);
						check(r==0&&done==BLOCK&&readback[0]==0x41,
							"the committed write payload survives failure");
						file_unref(created),created=NULL;
					}
					check(unmount_test_disk(&fs,&root)==0,
						"unmount after failed write commit remount");
				}
			}
			commit_index=UINT_MAX;
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount for truncate mapping failure reference");
			if(!r){
				r=file_create(root,&created,"map",FILE_RW,0600);
				check(r==0,"create the truncate mapping failure reference");
				if(!r){
					r=test_write_fill(created,0,0x41,BLOCK);
					check(r==0,"write block zero before truncate reference");
					r=test_write_fill(created,BLOCK,0x42,BLOCK);
					check(r==0,"write block one before truncate reference");
					reset_events(test);
					r=file_truncate(created,BLOCK);
					check(r==0,"truncate the reference mapping");
					for(unsigned i=0;i<test->event_count;i++)
						if(!test->events[i].flush&&
							be32(test->events[i].head)==JBD2_MAGIC&&
							be32(test->events[i].head+4)==JBD2_COMMIT){
							commit_index=i;
							break;
						}
					check(commit_index!=UINT_MAX,
						"record the truncate commit block");
				}
				if(created)file_unref(created),created=NULL;
				check(unmount_test_disk(&fs,&root)==0,
					"unmount the truncate mapping failure reference");
			}
			if(commit_index!=UINT_MAX){
				memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
				fs=NULL,root=NULL,created=NULL;
				reset_events(test);
				r=mount_test_disk(test,&fs,&root);
				check(r==0,"mount for the failed truncate commit");
				r=file_create(root,&created,"map",FILE_RW,0600);
				check(r==0,"create the failed truncate commit file");
				r=test_write_fill(created,0,0x41,BLOCK);
				check(r==0,"write block zero before failed truncate");
				r=test_write_fill(created,BLOCK,0x42,BLOCK);
				check(r==0,"write block one before failed truncate");
				{
					folio*f=NULL;
					r=filemap_fault(created->f_mapping,1,&f);
					if(!r){folio_unlock(f);folio_put(f);}
				}
				reset_events(test);
				test->fail_event=(int)commit_index;
				r=file_truncate(created,BLOCK);
				check(r!=0,"a failed truncate commit reports an error");
				{
					ext_super*sb=fs->userdata;
					ext_node*node=created->userdata;
					folio*f=NULL;
					check(sb&&sb->txn_failed&&sb->txn_depth==0&&
						sb->tx_count==0,
						"a failed truncate commit poisons and clears the transaction");
					check(node&&node->size==2*BLOCK&&node->map_blocks==2,
						"a failed truncate commit keeps the committed inode size");
					check(created->f_mapping->size==2*BLOCK,
						"a failed truncate commit keeps the committed mapping size");
					r=filemap_fault(created->f_mapping,1,&f);
					check(r==EIO&&!f,
						"a new fault after a failed truncate returns EIO");
					if(f){folio_unlock(f);folio_put(f);}
					size_t reads=0;
					r=file_read_at(created,0,readback,1,&reads);
					check(r==EIO,
						"an ordinary read after a failed truncate returns EIO");
				}
				test->fail_event=-1;
				file_unref(created),created=NULL;
				r=unmount_test_disk(&fs,&root);
				check(r==EROFS&&!fs,
					"unmount after the failed truncate commit reports the commit error");
				if(fs)goto out;
				fs=NULL,root=NULL;
				reset_events(test);
				r=mount_test_disk(test,&fs,&root);
				check(r==0,"remount after the failed truncate commit");
				if(!r){
					uint64_t size=0;
					r=file_open(root,&created,"map",FILE_RW);
					check(r==0,"open the file after failed truncate commit");
					if(!r&&created){
						r=file_get_size64(created,&size);
						check(r==0&&size==2*BLOCK,
							"a failed truncate commit does not persist the shrink");
						memset(readback,0,BLOCK);
						r=file_read_at(created,0,readback,BLOCK,&done);
						check(r==0&&done==BLOCK&&readback[0]==0x41,
							"truncate failure keeps block zero intact");
						memset(readback,0,BLOCK);
						r=file_read_at(created,BLOCK,readback,BLOCK,&done);
						check(r==0&&done==BLOCK&&readback[0]==0x42,
							"truncate failure keeps block one intact");
						file_unref(created),created=NULL;
					}
					check(unmount_test_disk(&fs,&root)==0,
						"unmount after failed truncate commit remount");
				}
			}
			free(readback);
		}
	}
	{
		uint8_t*base=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*mounted=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*snap=zalloc((size_t)BLOCKS*BLOCK);
		test_trace*trace=NULL;
		unsigned events=0,commit=UINT_MAX,commit_flush=UINT_MAX;
		if(base&&mounted&&snap){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount before the unaligned truncate fault model");
			r=file_create(root,&created,"truncate",FILE_RW,0600);
			check(r==0,"create the unaligned truncate file");
			r=test_write_fill(created,0,0x41,BLOCK);
			check(r==0,"write block zero before unaligned truncate");
			r=test_write_fill(created,BLOCK,0x42,BLOCK);
			check(r==0,"write block one before unaligned truncate");
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==0,
				"unmount before the unaligned truncate fault model");
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			memcpy(test->data,base,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"remount before tracing the unaligned truncate");
			memcpy(mounted,test->data,(size_t)BLOCKS*BLOCK);
			r=file_open(root,&created,"truncate",FILE_RW);
			check(r==0,"open the unaligned truncate file");
			if(!r&&created){
				reset_events(test);
				r=file_truncate(created,BLOCK+1);
				trace=test_trace_save(test);
				events=trace?trace->count:0;
				check(r==0&&trace!=NULL,
					"record the unaligned truncate transaction trace");
				file_unref(created),created=NULL;
			}
			check(unmount_test_disk(&fs,&root)==0,
				"unmount after tracing the unaligned truncate");
			if(trace){
				for(unsigned i=0;i<events;i++)
					if(!trace->events[i].flush&&
						be32(trace->events[i].head)==JBD2_MAGIC&&
						be32(trace->events[i].head+4)==JBD2_COMMIT){
						commit=i;
						break;
					}
				if(commit!=UINT_MAX)
					for(unsigned i=commit+1;i<events;i++)
						if(trace->events[i].flush){
							commit_flush=i;
							break;
						}
				check(commit!=UINT_MAX&&commit_flush!=UINT_MAX,
					"record the unaligned truncate commit fence");
			}else check(false,"record the unaligned truncate trace");
			if(commit!=UINT_MAX){
				memcpy(test->data,base,(size_t)BLOCKS*BLOCK);
				fs=NULL,root=NULL,created=NULL;
				reset_events(test);
				r=mount_test_disk(test,&fs,&root);
				check(r==0,"mount for the failed unaligned truncate commit");
				r=file_open(root,&created,"truncate",FILE_RW);
				check(r==0,"open before the failed unaligned truncate");
				{
					folio*f=NULL;
					r=filemap_fault(created->f_mapping,1,&f);
					if(!r){folio_unlock(f);folio_put(f);}
				}
				reset_events(test);
				test->fail_event=(int)commit;
				r=file_truncate(created,BLOCK+1);
				check(r!=0,"a failed unaligned truncate commit reports an error");
				{
					ext_super*sb=fs?fs->userdata:NULL;
					ext_node*node=created?created->userdata:NULL;
					folio*f=NULL;
					check(sb&&sb->txn_failed&&sb->txn_depth==0&&
						sb->tx_count==0,
						"a failed unaligned truncate poisons and clears the transaction");
					check(node&&node->size==2*BLOCK&&node->map_blocks==2,
						"a failed unaligned truncate keeps the committed inode size");
					check(created->f_mapping->size==2*BLOCK,
						"a failed unaligned truncate keeps the committed mapping size");
					r=filemap_fault(created->f_mapping,1,&f);
					check(r==EIO&&!f,
						"a new fault after a failed unaligned truncate returns EIO");
					if(f){folio_unlock(f);folio_put(f);}
				}
				test->fail_event=-1;
				if(created)file_unref(created),created=NULL;
				r=unmount_test_disk(&fs,&root);
				check(r==EROFS&&!fs,
					"unmount after the failed unaligned truncate reports the commit error");
				if(fs)goto out;
				memcpy(snap,test->data,(size_t)BLOCKS*BLOCK);
				check(test_check_truncate(test,snap,false)==0,
					"a failed unaligned truncate keeps every committed byte after remount");
			}
			if(commit!=UINT_MAX&&commit_flush!=UINT_MAX){
				bool ok=true;
				for(unsigned boundary=0;boundary<=events&&ok;boundary++){
					for(unsigned durable=0;durable<2;durable++){
						bool expect_shrunk=durable?
							boundary>commit_flush:boundary>commit;
						test_apply_events(snap,mounted,
							trace->events,boundary,durable!=0);
						if(test_check_truncate(test,snap,
							expect_shrunk)!=0){
							ok=false;
							log_error("unaligned truncate fault boundary %u durable %u expected %s failed (commit %u flush %u events %u)",
								boundary,durable,expect_shrunk?"shrunk":"old",
								commit,commit_flush,events);
							break;
						}
					}
				}
				check(ok,"unaligned truncate fault model preserves committed bytes");
			}
		}else check(false,"allocate unaligned truncate fault buffers");
		test_trace_release(trace);
		free(base);
		free(mounted);
		free(snap);
	}
	{
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		ext_put_le32(test->data+1024+232,12);
		ext_put_le32(inode_bytes(test,12)+20,13);
		ext_put_le32(inode_bytes(test,13)+20,12);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount a filesystem with a cyclic orphan chain");
		if(!r){
			check(fs->userdata&&((ext_super*)fs->userdata)->read_only,
				"a cyclic orphan chain falls back read-only");
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the cyclic orphan fallback");
		}
	}
	{
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		put_be32(test->data+7*BLOCK+24,0xffffffffU);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount a filesystem with a wrapping journal sequence");
		if(!r){
			reset_events(test);
			r=file_create(root,&created,"wrapped",FILE_RW,0600);
			check(r==0,"commit a transaction at the maximum journal sequence");
			if(created)file_unref(created),created=NULL;
			check(be32(test->data+7*BLOCK+24)==0,
				"a maximum journal sequence wraps to zero");
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the wrapped-sequence filesystem");
		}
	}
	{
		uint8_t*raw;
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		ext_put_le16(test->data+1024+58,
			ext_get_le16(test->data+1024+58)&(uint16_t)~EXT_VALID_FS);
		ext_put_le32(test->data+1024+96,
			ext_get_le32(test->data+1024+96)|EXT_INCOMPAT_RECOVER);
		put_be32(test->data+7*BLOCK+24,1);
		put_be32(test->data+7*BLOCK+28,1);
		raw=test->data+8*BLOCK;
		memzero(raw,BLOCK);
		put_be32(raw,JBD2_MAGIC);
		put_be32(raw+4,1);
		put_be32(raw+8,1);
		for(unsigned i=0;i<9;i++){
			uint8_t*tag=raw+12+i*8;
			put_be32(tag,19+i);
			tag[6]=0,tag[7]=(uint8_t)(2|(i==8?8:0));
			memcpy(test->data+(9+i)*BLOCK,"FULL-RING",9);
		}
		raw=test->data+18*BLOCK;
		memzero(raw,BLOCK);
		put_be32(raw,JBD2_MAGIC);
		put_be32(raw+4,JBD2_COMMIT);
		put_be32(raw+8,1);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount a journal transaction that fills the ring");
		if(!r){
			unsigned filled=0;
			for(unsigned i=0;i<9;i++)
				if(!memcmp(test->data+(19+i)*BLOCK,"FULL-RING",9))
					filled++;
			check(filled==9,"replay applies a transaction that fills the ring");
			check(be32(test->data+7*BLOCK+28)==0,
				"replay clears the start of a full journal ring");
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the full journal ring filesystem");
		}
	}
	{
		uint8_t*raw;
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		ext_put_le16(test->data+1024+58,
			ext_get_le16(test->data+1024+58)&(uint16_t)~EXT_VALID_FS);
		ext_put_le32(test->data+1024+96,
			ext_get_le32(test->data+1024+96)|EXT_INCOMPAT_RECOVER);
		put_be32(test->data+7*BLOCK+24,1);
		put_be32(test->data+7*BLOCK+28,1);
		raw=test->data+8*BLOCK;
		memzero(raw,BLOCK);
		put_be32(raw,JBD2_MAGIC);
		put_be32(raw+4,1);
		put_be32(raw+8,1);
		for(unsigned i=0;i<11;i++){
			uint8_t*tag=raw+12+i*8;
			put_be32(tag,20+i);
			tag[6]=0,tag[7]=(uint8_t)(2|(i==10?8:0));
		}
		for(unsigned i=1;i<=10;i++)
			memcpy(test->data+(9+i)*BLOCK,"OVER-RUN!!",10);
		raw=test->data+9*BLOCK;
		memzero(raw,BLOCK);
		put_be32(raw,JBD2_MAGIC);
		put_be32(raw+4,JBD2_COMMIT);
		put_be32(raw+8,1);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r!=0,"mount rejects a journal descriptor that overruns the ring");
		check(test->event_count==0,
			"a journal descriptor overrun performs no writes");
		check(unmount_test_disk(&fs,&root)==0,
			"clean up the journal descriptor overrun mount");
	}
	{
		uint8_t*mounted_base=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*snap=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*second=zalloc((size_t)BLOCKS*BLOCK);
		test_trace*ns_trace=NULL;
		unsigned ns_events=0,ns_commit=UINT_MAX,ns_commit_flush=UINT_MAX;
		unsigned old_probe=UINT_MAX,new_probe=UINT_MAX;
		if(mounted_base&&snap&&second){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount before the strict namespace fault model");
			memcpy(mounted_base,test->data,(size_t)BLOCKS*BLOCK);
			reset_events(test);
			r=file_create(root,&created,"created",FILE_RW,0600);
			ns_trace=test_trace_save(test);
			ns_events=ns_trace?ns_trace->count:0;
			check(r==0,"record the create transaction for the strict fault model");
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==0,
				"unmount before the strict namespace fault model");
			for(unsigned i=0;i<ns_events;i++)
				if(!ns_trace->events[i].flush&&
					be32(ns_trace->events[i].head)==JBD2_MAGIC&&
					be32(ns_trace->events[i].head+4)==JBD2_COMMIT){
					ns_commit=i;
					break;
				}
			if(ns_commit!=UINT_MAX)
				for(unsigned i=ns_commit+1;i<ns_events;i++)
					if(ns_trace->events[i].flush){
						ns_commit_flush=i;
						break;
					}
			check(ns_commit!=UINT_MAX&&ns_commit_flush!=UINT_MAX,
				"record the durable commit fence for namespace checks");
			if(ns_commit!=UINT_MAX&&ns_commit_flush!=UINT_MAX){
				bool ok=true;
				for(unsigned boundary=0;boundary<=ns_events&&ok;boundary++){
					for(unsigned durable=0;durable<2;durable++){
						bool expect_new=durable?
							boundary>ns_commit_flush:
							boundary>ns_commit;
						test_apply_events(snap,mounted_base,
							ns_trace->events,boundary,durable!=0);
						if(test_check_namespace(test,snap,"created",
							expect_new)!=0){
							ok=false;
							log_error("namespace fault boundary %u durable %u expected %s failed (commit %u flush %u events %u)",
								boundary,durable,expect_new?"new":"old",
								ns_commit,ns_commit_flush,ns_events);
							break;
						}
						if(expect_new&&new_probe==UINT_MAX)
							new_probe=boundary;
						if(!expect_new&&old_probe==UINT_MAX)
							old_probe=boundary;
					}
				}
				check(ok,
					"strict fault model enforces committed namespace outcomes");
				unsigned probes[2]={old_probe,new_probe};
				for(unsigned p=0;p<2;p++){
					if(probes[p]==UINT_MAX)continue;
					bool expect_new=p==1;
					test_apply_events(snap,mounted_base,ns_trace->events,
						probes[p],false);
					memcpy(test->data,snap,(size_t)BLOCKS*BLOCK);
					fs=NULL,root=NULL;
					reset_events(test);
					r=mount_test_disk(test,&fs,&root);
					if(r){
						check(false,"record the second-failure recovery trace");
						continue;
					}
					test_trace*rec_trace=test_trace_save(test);
					unsigned rec_events=rec_trace?rec_trace->count:0;
					unmount_test_disk(&fs,&root);
					bool ok2=true;
					for(unsigned j=0;j<=rec_events&&ok2;j++){
						for(unsigned d=0;d<2;d++){
							test_apply_events(second,snap,
								rec_trace->events,j,d!=0);
							if(test_check_namespace(test,second,"created",
								expect_new)!=0){
								ok2=false;
								break;
							}
						}
					}
					check(ok2,
						"a second failure during recovery preserves namespace state");
					test_trace_release(rec_trace);
				}
			}
		}else check(false,"allocate strict namespace fault buffers");
		test_trace_release(ns_trace);
		free(mounted_base);
		free(snap);
		free(second);
	}
	{
		uint8_t*payload_base=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*payload_mounted=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*snap=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*second=zalloc((size_t)BLOCKS*BLOCK);
		test_trace*pay_trace=NULL;
		unsigned pay_events=0,pay_commit=UINT_MAX,pay_commit_flush=UINT_MAX;
		unsigned old_probe=UINT_MAX,new_probe=UINT_MAX;
		if(payload_base&&payload_mounted&&snap&&second){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL,created=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"mount before the payload fault model");
			r=file_create(root,&created,"payload",FILE_RW,0600);
			check(r==0,"create the payload fault model file");
			r=test_write_fill(created,0,0x5a,BLOCK);
			check(r==0,"write the payload base block");
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==0,
				"unmount before the payload fault model");
			memcpy(payload_base,test->data,(size_t)BLOCKS*BLOCK);
			memcpy(test->data,payload_base,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0,"remount before the payload transaction trace");
			memcpy(payload_mounted,test->data,(size_t)BLOCKS*BLOCK);
			r=file_open(root,&created,"payload",FILE_RW);
			check(r==0,"open payload before the transaction trace");
			if(!r&&created){
				reset_events(test);
				r=test_write_fill(created,BLOCK,0xa5,BLOCK);
				pay_trace=test_trace_save(test);
				pay_events=pay_trace?pay_trace->count:0;
				check(r==0,"extend the payload transaction");
				file_unref(created),created=NULL;
			}
			check(unmount_test_disk(&fs,&root)==0,
				"unmount after the payload transaction trace");
			for(unsigned i=0;i<pay_events;i++)
				if(!pay_trace->events[i].flush&&
					be32(pay_trace->events[i].head)==JBD2_MAGIC&&
					be32(pay_trace->events[i].head+4)==JBD2_COMMIT){
					pay_commit=i;
					break;
				}
			if(pay_commit!=UINT_MAX)
				for(unsigned i=pay_commit+1;i<pay_events;i++)
					if(pay_trace->events[i].flush){
						pay_commit_flush=i;
						break;
					}
			check(pay_commit!=UINT_MAX&&pay_commit_flush!=UINT_MAX,
				"record the payload commit fence");
			if(pay_commit!=UINT_MAX&&pay_commit_flush!=UINT_MAX){
				bool ok=true;
				for(unsigned boundary=0;boundary<=pay_events&&ok;boundary++){
					for(unsigned durable=0;durable<2;durable++){
						bool expect_new=durable?
							boundary>pay_commit_flush:
							boundary>pay_commit;
						test_apply_events(snap,payload_mounted,
							pay_trace->events,boundary,durable!=0);
						if(test_check_payload(test,snap,expect_new)!=0){
							ok=false;
							log_error("payload fault boundary %u durable %u expected %s failed (commit %u flush %u events %u)",
								boundary,durable,expect_new?"new":"old",
								pay_commit,pay_commit_flush,pay_events);
							break;
						}
						if(expect_new&&new_probe==UINT_MAX)
							new_probe=boundary;
						if(!expect_new&&old_probe==UINT_MAX)
							old_probe=boundary;
					}
				}
				check(ok,"payload fault model enforces committed content outcomes");
				unsigned probes[2]={old_probe,new_probe};
				for(unsigned p=0;p<2;p++){
					if(probes[p]==UINT_MAX)continue;
					bool expect_new=p==1;
					test_apply_events(snap,payload_mounted,
						pay_trace->events,probes[p],false);
					memcpy(test->data,snap,(size_t)BLOCKS*BLOCK);
					fs=NULL,root=NULL;
					reset_events(test);
					r=mount_test_disk(test,&fs,&root);
					if(r){
						check(false,"record the payload second-failure trace");
						continue;
					}
					test_trace*rec_trace=test_trace_save(test);
					unsigned rec_events=rec_trace?rec_trace->count:0;
					unmount_test_disk(&fs,&root);
					bool ok2=true;
					for(unsigned j=0;j<=rec_events&&ok2;j++){
						for(unsigned d=0;d<2;d++){
							test_apply_events(second,snap,
								rec_trace->events,j,d!=0);
							if(test_check_payload(test,second,
								expect_new)!=0){
								ok2=false;
								break;
							}
						}
					}
					check(ok2,
						"a second failure during recovery preserves payload state");
					test_trace_release(rec_trace);
				}
			}
		}else check(false,"allocate payload fault buffers");
		test_trace_release(pay_trace);
		free(payload_base);
		free(payload_mounted);
		free(snap);
		free(second);
	}
	{
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount for the 32-bit journal tag guard");
		if(!r){
			ext_super*sb=fs->userdata;
			uint8_t*block=zalloc(BLOCK);
			uint64_t saved_blocks=sb->blocks_count;
			if(!block)check(false,"allocate the high block journal tag buffer");
			else{
				sb->blocks_count=0x100000001ULL;
				reset_events(test);
				r=ext_txn_begin(sb);
				if(!r)r=ext_block_write(sb,0x100000000ULL,block);
				if(!r)r=ext_txn_commit(sb);
				check(r==EFBIG&&test->event_count==0,
					"a 32-bit journal refuses a high block without truncation");
				sb->blocks_count=saved_blocks;
				/* This guard probes tag encoding, not a filesystem failure. */
				sb->txn_failed=false,sb->read_only=false;
				free(block);
			}
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the 32-bit journal tag guard filesystem");
		}
	}
	{
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount for the 64-bit journal tag check");
		if(!r){
			ext_super*sb=fs->userdata;
			uint8_t*block=zalloc(BLOCK);
			uint64_t saved_blocks=sb->blocks_count;
			uint32_t saved_features=sb->journal_features;
			if(!block)check(false,"allocate the 64-bit journal tag buffer");
			else{
				sb->blocks_count=0x100000001ULL;
				sb->journal_features|=2U;
				reset_events(test);
				r=ext_txn_begin(sb);
				if(!r)r=ext_block_write(sb,0x100000000ULL,block);
				if(!r)r=ext_txn_commit(sb);
				check(r==EIO&&be32(test->data+8*BLOCK+12)==0&&
					be32(test->data+8*BLOCK+20)==1,
					"a 64-bit journal tag preserves the high block number");
				sb->blocks_count=saved_blocks;
				sb->journal_features=saved_features;
				/* The out-of-range home write is only a tag encoding probe. */
				sb->txn_failed=false,sb->read_only=false;
				free(block);
			}
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the 64-bit journal tag check filesystem");
		}
	}
	{
		uint8_t*saved=zalloc(JOURNAL_BLOCKS*BLOCK);
		memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
		for(unsigned i=1;i<JOURNAL_BLOCKS;i++)
			memset(test->data+(7+i)*BLOCK,(int)(0x40+i),BLOCK);
		test->data[2*BLOCK+10/8]&=(uint8_t)~(1U<<(10&7));
		test_enable_csum(test,false);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount a filesystem with a free internal journal block");
		if(!r){
			r=file_create(root,&created,"journal-free",FILE_RW,0600);
			check(r==0,"create a file before journal-protected allocation");
			if(saved)memcpy(saved,test->data+7*BLOCK,JOURNAL_BLOCKS*BLOCK);
			reset_events(test);
			r=test_write_fill(created,0,0x5a,BLOCK);
			check(r==EIO,
				"allocation refuses a freed internal journal block");
			check(test->event_count==0,
				"refused journal block allocation performs no writes");
			check(saved&&!memcmp(saved,test->data+7*BLOCK,
				JOURNAL_BLOCKS*BLOCK),
				"the internal journal is unchanged after refused allocation");
			check(fs->userdata&&((ext_super*)fs->userdata)->read_only,
				"a freed journal block poisons the mount read-only");
			if(created)file_unref(created),created=NULL;
			check(unmount_test_disk(&fs,&root)==EROFS&&!fs,
				"unmount the protected journal filesystem reports corruption");
			check((ext_get_le16(test->data+1024+58)&EXT_ERROR_FS)&&
				!(ext_get_le16(test->data+1024+58)&EXT_VALID_FS),
				"corruption shutdown writes only the on-disk error marker");
			fs=NULL,root=NULL;
			r=mount_test_disk(test,&fs,&root);
			check(r==0&&fs->userdata&&((ext_super*)fs->userdata)->read_only,
				"corruption marker forces a read-only remount");
			if(fs)unmount_test_disk(&fs,&root);
		}
		free(saved);
	}
	{
		uint8_t*journal;
		uint64_t huge_size=(uint64_t)(EXT4_JOURNAL_SCAN_BLOCKS+1U)*BLOCK;
		memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
		journal=inode_bytes(test,JOURNAL_INO);
		ext_put_le32(journal+4,(uint32_t)huge_size);
		ext_put_le32(journal+108,(uint32_t)(huge_size>>32));
		// the high size word only counts with this feature
		ext_put_le32(test->data+1024+100,ext_get_le32(test->data+1024+100)|EXT_RO_LARGE_FILE);
		test_enable_csum(test,false);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0&&fs&&fs->userdata&&((ext_super*)fs->userdata)->read_only,
			"an oversized journal falls back to a read-only mount");
		if(!r&&fs&&fs->userdata){
			check(filesystem_write_gate_check(fs)==EROFS,
				"an oversized journal rejects writable admission");
			const char*reason=((ext_super*)fs->userdata)->read_only_reason;
			check(reason&&!strcmp(reason,"journal inode exceeds protection limit"),
				"an oversized journal records its read-only reason");
		}
		unmount_test_disk(&fs,&root);
		memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
		journal=inode_bytes(test,JOURNAL_INO);
		ext_put_le32(journal+4,(uint32_t)huge_size);
		ext_put_le32(journal+108,(uint32_t)(huge_size>>32));
		ext_put_le32(test->data+1024+100,ext_get_le32(test->data+1024+100)|EXT_RO_LARGE_FILE);
		test_enable_csum(test,false);
		fs=NULL,root=NULL;
		reset_events(test);
		r=mount_readonly_test_disk(test,&fs,&root);
		check(r==0&&fs&&fs->userdata&&((ext_super*)fs->userdata)->read_only,
			"an oversized journal remains mountable read-only");
		if(fs)unmount_test_disk(&fs,&root);
	}
	{
		uint8_t*journal=inode_bytes(test,JOURNAL_INO);
		memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
		/* The log, a hole, then one unwritten block on a free disk block. */
		ext_put_le32(journal+4,(JOURNAL_BLOCKS+2U)*BLOCK);
		ext_put_le32(journal+28,(JOURNAL_BLOCKS+1U)*BLOCK/512U);
		ext_put_le32(journal+32,EXT_EXTENTS_FL);
		memzero(journal+40,60);
		ext_put_le16(journal+40,EXT_EXT_MAGIC);
		ext_put_le16(journal+42,2);
		ext_put_le16(journal+44,4);
		ext_put_le16(journal+56,JOURNAL_BLOCKS);
		ext_put_le32(journal+60,7);
		ext_put_le32(journal+64,JOURNAL_BLOCKS+1U);
		ext_put_le16(journal+68,0x8001U);
		ext_put_le32(journal+72,FIRST_DATA);
		test_enable_csum(test,false);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"mount with a sparse journal inode tail");
		if(!r){
			r=file_create(root,&created,"journal-tail",FILE_RW,0600);
			check(r==0,"create a file before allocating near the journal tail");
			r=test_write_fill(created,0,0x5a,BLOCK);
			check(r==EIO,"allocation refuses an unwritten journal block");
			if(created)file_unref(created),created=NULL;
			unmount_test_disk(&fs,&root);
		}
	}
	{
		uint8_t*base=zalloc((size_t)BLOCKS*BLOCK);
		if(base){
			uint8_t*raw;
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			ext_put_le32(test->data+1024+96,
				ext_get_le32(test->data+1024+96)|EXT_INCOMPAT_RECOVER);
			put_be32(test->data+7*BLOCK+24,1);
			put_be32(test->data+7*BLOCK+28,1);
			raw=test->data+8*BLOCK;
			memzero(raw,BLOCK);
			put_be32(raw,JBD2_MAGIC);
			put_be32(raw+4,1);
			put_be32(raw+8,1);
			put_be32(raw+12,10);
			raw[18]=0,raw[19]=2;
			put_be32(raw+20,20);
			raw[26]=0,raw[27]=10;
			memcpy(test->data+9*BLOCK,"OVERLAP-ONE",11);
			memcpy(test->data+10*BLOCK,"OVERLAP-TWO",11);
			raw=test->data+11*BLOCK;
			memzero(raw,BLOCK);
			put_be32(raw,JBD2_MAGIC);
			put_be32(raw+4,JBD2_COMMIT);
			put_be32(raw+8,1);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r!=0,"mount rejects a replay target inside the journal");
			check(test->event_count==0,
				"overlapping replay performs no writes");
			check(!memcmp(base,test->data,(size_t)BLOCKS*BLOCK),
				"overlapping replay leaves the journal unchanged");
			unmount_test_disk(&fs,&root);
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r!=0&&test->event_count==0&&
				!memcmp(base,test->data,(size_t)BLOCKS*BLOCK),
				"retrying overlapping replay leaves the journal unchanged");
			unmount_test_disk(&fs,&root);
		}else check(false,"allocate the overlapping replay fixture");
		free(base);
	}
	{
		uint8_t*base=zalloc((size_t)BLOCKS*BLOCK);
		if(base){
			memcpy(test->data,test->pristine,(size_t)BLOCKS*BLOCK);
			test_enable_csum(test,false);
			test_add_orphan(test,12,20);
			test->data[3*BLOCK+11/8]&=(uint8_t)~(1U<<(11&7));
			test_update_csum(test);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			fs=NULL,root=NULL;
			reset_events(test);
			r=mount_test_disk(test,&fs,&root);
			check(r==0&&fs->userdata&&
				((ext_super*)fs->userdata)->read_only&&
				(fs->mount_flags&MS_RDONLY),
				"an orphan with a clear inode bitmap falls back read-only");
			check(test->event_count==0,
				"a stale orphan bitmap check performs no writes");
			check(!memcmp(base,test->data,(size_t)BLOCKS*BLOCK),
				"a stale orphan bitmap leaves counters, chain, data and bitmap unchanged");
			check(ext_get_le32(test->data+1024+232)==12,
				"a stale orphan bitmap keeps the orphan chain");
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the stale orphan bitmap fallback");
		}else check(false,"allocate the stale orphan bitmap fixture");
		free(base);
	}
	{
		uint8_t*base=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*post=zalloc((size_t)BLOCKS*BLOCK);
		uint8_t*snap=zalloc((size_t)BLOCKS*BLOCK);
		if(base&&post&&snap){
			test_prepare_error_fixture(test,true,false,false);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			r=test_check_error_mount(test,base,false);
			check(r==0&&test->event_count==0,
				"home ERROR_FS with an empty journal falls back read-only without writes");
			memcpy(post,test->data,(size_t)BLOCKS*BLOCK);
			check(test_check_error_mount(test,post,false)==0,
				"a second mount of home ERROR_FS stays read-only");
			test_prepare_error_fixture(test,false,true,false);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			r=test_check_error_mount(test,base,false);
			check(r==0&&test->event_count>0,
				"journal s_errno with an empty journal persists ERROR_FS and clears the journal error");
			memcpy(post,test->data,(size_t)BLOCKS*BLOCK);
			check(test_check_error_mount(test,post,false)==0&&
				test->event_count==0,
				"a remounted journal-error filesystem stays read-only without writes");
			test_prepare_error_fixture(test,true,false,true);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			check(test_check_error_mount(test,base,true)==0,
				"replay with home ERROR_FS preserves the error, checksum and orphan list");
			check(test_error_interruption(test,base,post,snap),
				"home ERROR_FS survives replay interruptions");
			test_prepare_error_fixture(test,false,true,true);
			memcpy(base,test->data,(size_t)BLOCKS*BLOCK);
			check(test_check_error_mount(test,base,true)==0,
				"journal s_errno with a pending log replays read-only and preserves the orphan list");
			check(test_error_interruption(test,base,post,snap),
				"journal s_errno survives replay interruptions");
		}else check(false,"allocate journal error test buffers");
		free(base);
		free(post);
		free(snap);
	}
out:
	if(created)file_unref(created);
	if(unmount_test_disk(&fs,&root))failed++;
	if(fs||root||blk_claimed(&test->disk)){
		log_error("ext4 journal selftest kept the test disk referenced after unmount failure");
		return EIO;
	}
	free(test->pristine);
	free(test->data);
	free(test);
	log_info("=== ext4 journal self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ext4_journal,"ext4-journal",
	"Ext4 journal barriers, write-boundary recovery, ERROR_FS and checksum priority",
	ext4_journal_selftest,SELFTEST_EXPLICIT);
