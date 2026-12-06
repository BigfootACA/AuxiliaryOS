/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/f2fs/f2fs.h"
#include<kernel/fs/f2fs.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdio.h>

typedef struct f2fs_fake{
	gendisk disk;
	request_queue queue;
	uint8_t super[2][4096],cp[2][4096],summary[4096],inode[4096];
	unsigned reads,writes,flushes,resets;
}f2fs_fake;

typedef struct f2fs_probe_log{
	unsigned records;
}f2fs_probe_log;

static bool capture_probe(log_level level,const char*text,size_t length,void*data){
	f2fs_probe_log*log=data;
	(void)level;(void)length;
	if(strstr(text,"metadata f2fs"))log->records++;
	return true;
}

static void le16(void*p,uint16_t v){uint8_t*b=p;b[0]=v;b[1]=v>>8;}
static void le32(void*p,uint32_t v){
	uint8_t*b=p;
	for(unsigned i=0;i<4;i++)b[i]=v>>(i*8U);
}
static void le64(void*p,uint64_t v){le32(p,v);le32((uint8_t*)p+4,v>>32);}

static int submit(gendisk*d,bio*b){
	f2fs_fake*f=d->private;
	uint64_t offset=b->sector*512U;
	int r=0;
	if(b->op!=BIO_READ){f->writes++;return EROFS;}
	f->reads++;
	for(size_t i=0;i<b->vec_count&&!r;i++)for(size_t j=0;j<b->vecs[i].len;j+=4096){
		uint64_t block=offset/4096;
		const uint8_t*data=NULL;
		if(block<2)data=f->super[block];
		else if(block==512||block==514)data=f->cp[0];
		else if(block==1024||block==1026)data=f->cp[1];
		else if(block==513||block==1025)data=f->summary;
		else if(block==4096)data=f->inode;
		if(!data){r=EIO;break;}
		memcpy((uint8_t*)b->vecs[i].data+j,data,4096);offset+=4096;
	}
	bio_endio(b,r);
	return 0;
}

static int flush(gendisk*d){f2fs_fake*f=d->private;f->flushes++;return EROFS;}
static int reset(gendisk*d,bool verify){f2fs_fake*f=d->private;(void)verify;f->resets++;return EROFS;}
static const block_device_operations ops={.submit=submit,.flush=flush,.reset=reset};

static void checkpoint(uint8_t*p,uint64_t version,uint32_t flags){
	le64(p,version);le64(p+8,512);le64(p+16,1);
	le32(p+132,flags);le32(p+136,3);le32(p+140,1);le32(p+144,1);le32(p+148,1);
	le32(p+156,64);le32(p+160,64);le32(p+164,4092);
	le32(p+4092,f2fs_crc32(F2FS_MAGIC,p,4092));
}

static void fixture(f2fs_fake*f,unsigned entries){
	memzero(f,sizeof(*f));
	uint8_t*s=f->super[0]+1024;
	le32(s,F2FS_MAGIC);le32(s+8,9);le32(s+12,3);le32(s+16,12);le32(s+20,9);
	le32(s+24,1);le32(s+28,1);le64(s+36,4608);le32(s+44,1);le32(s+48,8);
	le32(s+52,2);le32(s+56,2);le32(s+60,2);le32(s+64,1);le32(s+68,1);
	le32(s+72,512);le32(s+76,512);le32(s+80,1536);le32(s+84,2560);le32(s+88,3584);
	le32(s+92,4096);le32(s+96,3);le32(s+100,1);le32(s+104,2);
	le32(s+2180,0x800);s[2184]=2;
	le32(s+2745,101);le32(s+2749,102);le32(s+2753,103);
	s[2762]=1;s[2763]=0x80;s[2794]=2;
	le32(s+32,3068);le32(s+3068,f2fs_crc32(F2FS_MAGIC,s,3068));
	memcpy(f->super[1],f->super[0],4096);
	checkpoint(f->cp[0],1,5);checkpoint(f->cp[1],2,5);
	le32(f->cp[1]+28,7);
	le32(f->cp[1]+4092,f2fs_crc32(F2FS_MAGIC,f->cp[1],4092));
	le16(f->summary,1);le32(f->summary+2,3);le32(f->summary+7,3);le32(f->summary+11,4096);
	le16(f->summary+F2FS_SUM_JOURNAL_SIZE,1);
	le16(f->summary+F2FS_SUM_JOURNAL_SIZE+6,1);f->summary[F2FS_SUM_JOURNAL_SIZE+8]=0x80;
	le16(f->inode,S_IFDIR|0700);f->inode[3]=F2FS_INLINE_DENTRY;
	le64(f->inode+16,4096);le64(f->inode+24,1);
	le32(f->inode+F2FS_NODE_FOOTER_OFFSET,3);le32(f->inode+F2FS_NODE_FOOTER_OFFSET+4,3);
	unsigned region=(F2FS_DEF_ADDRS_PER_INODE-F2FS_DEFAULT_INLINE_XATTR_ADDRS-1U)*4U;
	unsigned count=region*8U/(F2FS_DENTRY_SIZE*8U+F2FS_SLOT_SIZE*8U+1U);
	unsigned bitmap=(count+7U)/8U,reserved=region-count*(F2FS_DENTRY_SIZE+F2FS_SLOT_SIZE)-bitmap;
	uint8_t*base=f->inode+F2FS_INODE_ADDR_OFFSET+4;
	for(unsigned i=0;i<entries;i++){
		uint8_t*entry=base+bitmap+reserved+i*F2FS_DENTRY_SIZE;
		char name[9];snprintf(name,sizeof(name),"entry%03u",i);
		base[i/8U]|=1U<<(i&7U);le32(entry+4,4+i);le16(entry+8,8);entry[10]=2;
		memcpy(base+bitmap+reserved+count*F2FS_DENTRY_SIZE+i*8U,name,8);
	}
	blk_queue_init(&f->queue);
	f->disk=(gendisk){.capacity=4608U*8U,.logical_block_size=4096,.read_only=true,.registered=true,
		.queue=&f->queue,.ops=&ops,.private=f};
	spinlock_init(&f->disk.claim_lock);spinlock_init(&f->disk.lifetime_lock);
}

static int f2fs_readonly_selftest(void){
	f2fs_fake*f=zalloc(sizeof(*f));
	uint8_t*scratch=malloc(64U);
	unsigned passed=0,failed=0;
	if(!f||!scratch){free(f);free(scratch);return ENOMEM;}
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	memset(scratch,0xa5,64U);
	f2fs_wipe(scratch,37U);
	check(!scratch[0]&&!scratch[36]&&scratch[37]==0xa5,"secure wipe honors the exact allocation byte count");
	free(scratch);
	fixture(f,1);
	f2fs_probe_log probe={0};
	log_backend*backend=log_register_flush_cb_no_replay(
		"f2fs-readonly-probe-test",LOG_INFO,capture_probe,&probe);
	check(backend!=NULL,"capture f2fs probe records");
	check(!f2fs_readonly_probe(&f->disk),"valid coherent superblocks and clean CRC checkpoints list one root");
	log_flush_sync();
	check(probe.records>=6U,
		"probe records f2fs geometry, checkpoint and non-secret flags");
	if(backend)check(!log_unregister_flush_cb(backend),"remove f2fs probe record capture");
	check(f->reads&&!f->writes&&!f->flushes&&!f->resets&&!f->disk.shared_claim_count,"private mount/unmount uses reads and drops all claims without flush");
	fixture(f,70);
	check(!f2fs_readonly_probe(&f->disk)&&!f->writes,"large root listing truncates at 64 entries");
	static const uint32_t dirty[]={4,7,13,21,0x1005,0x2005};
	for(unsigned i=0;i<ARRAY_SIZE(dirty);i++){
		fixture(f,1);checkpoint(f->cp[1],2,dirty[i]);
		check(f2fs_readonly_probe(&f->disk)!=0&&!f->writes&&!f->flushes&&!f->resets,
			"dirty orphan error fsck and disabled checkpoint flags stop without recovery");
	}
	fixture(f,1);f->super[1][1024]^=1;
	check(f2fs_readonly_probe(&f->disk)!=0&&f->reads==2,"bad second superblock stops before checkpoint reads");
	fixture(f,1);f->super[1][1400]^=1;
	check(f2fs_readonly_probe(&f->disk)!=0,"superblock checksum corruption stops");
	fixture(f,1);f->cp[1][400]^=1;
	check(f2fs_readonly_probe(&f->disk)!=0,"strict mount refuses one corrupted checkpoint copy");
	fixture(f,1);f->inode[2]=4;
	check(f2fs_readonly_probe(&f->disk)==ENOKEY&&!f->writes,"encrypted root stops before displaying encoded names");
	fixture(f,1);le32(f->inode+76,99);
	check(f2fs_readonly_probe(&f->disk)==ENOTSUP&&!f->writes,"unresolved external root attributes fail closed");
	fixture(f,1);f->super[1][1024+124]=1;
	le32(f->super[1]+1024+3068,f2fs_crc32(F2FS_MAGIC,f->super[1]+1024,3068));
	check(f2fs_readonly_probe(&f->disk)==EBADMSG,"individually valid but inconsistent superblock copies stop");
	free(f);
	log_info("=== F2FS read-only self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(f2fs_readonly,"f2fs-readonly","Strict clean checkpoint metadata probe",f2fs_readonly_selftest,SELFTEST_DEFAULT);
