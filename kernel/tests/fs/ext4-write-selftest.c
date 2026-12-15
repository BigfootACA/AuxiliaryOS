/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/ext4/ext4.h"
#include<kernel/tests/selftest.h>

#define BLOCK 4096U
#define BLOCKS 128U
#define INODES 32U
#define INODE_BYTES 256U
#define JOURNAL_INO 8U
#define JOURNAL_BLOCKS 12U
#define FIRST_DATA 19U
#define TEST_EVENTS 64U
#define JBD2_MAGIC 0xc03b3998U
#define JBD2_COMMIT 2U

typedef struct test_event{
	bool flush;
	uint64_t block;
	uint8_t head[8];
}test_event;

typedef struct test_disk{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	uint8_t*pristine;
	test_event events[TEST_EVENTS];
	unsigned event_count;
	int fail_event;
	unsigned injected;
}test_disk;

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
	unsigned index;
	if(unlikely(!test||!b||(b->op!=BIO_READ&&b->op!=BIO_WRITE)))RET(EINVAL);
	if(unlikely(offset>size||b->bytes>size-offset))RET(EIO);
	if(b->op==BIO_WRITE){
		index=test->event_count++;
		if(unlikely(index>=TEST_EVENTS))RET(ENOSPC);
		test->events[index]=(test_event){
			.flush=false,.block=offset/BLOCK,
		};
		if(b->vec_count&&b->vecs[0].len)
			memcpy(test->events[index].head,b->vecs[0].data,
				MIN((size_t)sizeof(test->events[index].head),b->vecs[0].len));
		if((int)index==test->fail_event){
			test->injected++;
			RET(EIO);
		}
	}
	for(size_t i=0;i<b->vec_count;i++){
		const bio_vec*vec=b->vecs+i;
		if(unlikely(vec->len>size-offset))RET(EIO);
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
	if((int)index==test->fail_event){
		test->injected++;
		RET(EIO);
	}
	return 0;
}

static const block_device_operations test_ops={.submit=test_submit,.flush=test_flush};
static const block_device_operations test_noflush_ops={.submit=test_submit};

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
		if((*fs)->userdata)r=ext_super_umount(*fs);
		filesystem_unref(*fs),*fs=NULL;
	}
	return r;
}

static void reset_events(test_disk*test){
	test->event_count=0;
	test->fail_event=-1;
	test->injected=0;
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
			check(ext_txn_preflight(sb,EXT_TX_MAX_BLOCKS+1)==ENOSPC,
				"transaction preflight rejects the transaction block limit");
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
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		test->disk.ops=&test_noflush_ops;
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
		test->disk.ops=saved_ops;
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
	for(unsigned boundary=0;boundary<healthy_events;boundary++){
		memcpy(test->data,test->pristine,BLOCKS*BLOCK);
		fs=NULL,root=NULL,created=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		if(r){check(false,"remount before boundary fault injection");continue;}
		reset_events(test);
		test->fail_event=(int)boundary;
		r=file_create(root,&created,"created",FILE_RW,0600);
		if(created)file_unref(created),created=NULL;
		check(r!=0&&test->injected==1,"each commit write/flush boundary reports failure");
		check(unmount_test_disk(&fs,&root)==0,
			"an aborted commit unmounts without checkpointing");
		fs=NULL,root=NULL;
		reset_events(test);
		r=mount_test_disk(test,&fs,&root);
		check(r==0,"remount and replay after a commit boundary fault");
		if(r)continue;
		r=file_open(root,&created,"created",FILE_PATH);
		if(r!=0)check(r==ENOENT,"recovery observes either the old or new state");
		if(created)file_unref(created),created=NULL;
		check(unmount_test_disk(&fs,&root)==0,"cleanly unmount after replay");
		check((ext_get_le16(test->data+1024+58)&EXT_VALID_FS)&&
			!has_bit(ext_get_le32(test->data+1024+96),EXT_INCOMPAT_RECOVER),
			"clean unmount clears recovery state");
		check(be32(test->data+7*BLOCK+28)==0,"journal replay clears the journal start");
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
				free(block);
			}
			check(unmount_test_disk(&fs,&root)==0,
				"unmount the 64-bit journal tag check filesystem");
		}
	}
	memcpy(test->data,test->pristine,BLOCKS*BLOCK);
	ext_put_le16(test->data+1024+58,EXT_ERROR_FS);
	ext_put_le32(test->data+1024+96,
		EXT_INCOMPAT_FILETYPE|EXT_INCOMPAT_EXTENTS|EXT_INCOMPAT_RECOVER);
	fs=NULL,root=NULL;
	reset_events(test);
	r=mount_test_disk(test,&fs,&root);
	check(r==0,"mount a filesystem with ERROR_FS and a pending recovery");
	if(!r){
		check(unmount_test_disk(&fs,&root)==0,"unmount the ERROR_FS filesystem");
		check(ext_get_le16(test->data+1024+58)&EXT_ERROR_FS,
			"journal replay preserves EXT_ERROR_FS");
	}
out:
	if(created)file_unref(created);
	if(unmount_test_disk(&fs,&root))failed++;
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
