/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/f2fs/f2fs.h"
#include<kernel/fs/block-volume.h>
#include<kernel/fs/f2fs.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdio.h>
#include<sys/statfs.h>

#include"../../fs/f2fs/writer-private.h"

#ifndef F2FS_FEATURE_PRJQUOTA
#define F2FS_FEATURE_PRJQUOTA 0x00000010U
#endif
#ifndef F2FS_FEATURE_QUOTA_INO
#define F2FS_FEATURE_QUOTA_INO 0x00000080U
#endif
#ifndef F2FS_FEATURE_VERITY
#define F2FS_FEATURE_VERITY 0x00000400U
#endif
#ifndef F2FS_FEATURE_CASEFOLD
#define F2FS_FEATURE_CASEFOLD 0x00001000U
#endif
#ifndef F2FS_FEATURE_RO
#define F2FS_FEATURE_RO 0x00004000U
#endif

typedef struct f2fs_fake{
	gendisk disk;
	request_queue queue;
	uint8_t super[2][4096],cp[2][4096],summary[4096],inode[4096];
	unsigned reads,writes,flushes,resets;
	uint64_t fail_block;
	int fail_error;
}f2fs_fake;

typedef struct f2fs_probe_log{
	bool super,geometry,layout,checkpoint,errors,stop;
	bool reject_feature,reject_flags,reject_geometry,reject_counter;
}f2fs_probe_log;

static bool capture_probe(log_level level,const char*text,size_t length,void*data){
	f2fs_probe_log*log=data;
	(void)level;(void)length;
	if(strstr(text,"metadata f2fs super feature=0x800 encryption=none level=2 qf_ino=101,102,103"))log->super=true;
	if(strstr(text,"metadata f2fs geometry block_count=4608 segment_count=8 ckpt=2 sit=2 nat=2 ssa=1 main=1 segs_per_sec=1 section_count=1"))log->geometry=true;
	if(strstr(text,"metadata f2fs layout main_blkaddr=4096 ssa_blkaddr=3584 nat_blkaddr=2560 sit_blkaddr=1536 cp_blkaddr=512 segment0_blkaddr=512"))log->layout=true;
	if(strstr(text,"metadata f2fs checkpoint version=2 ckpt_flags=0x5 user_block_count=256 valid_block_count=1 valid_node_count=1 free_segment_count=1"))log->checkpoint=true;
	if(strstr(text,"metadata f2fs counters s_errors=00000000000000000000000000000000"))log->errors=true;
	if(strstr(text,"metadata f2fs counters s_stop_reason=0000000000000000000000000000000000000000000000000000000000000000"))log->stop=true;
	if(strstr(text,"metadata f2fs reject field=feature"))log->reject_feature=true;
	if(strstr(text,"metadata f2fs reject field=ckpt_flags"))log->reject_flags=true;
	if(strstr(text,"metadata f2fs reject field=")&&
		(strstr(text,"segment_count")||strstr(text,"blkaddr")||strstr(text,"geometry")||strstr(text,"checkpoint_counters")||strstr(text,"qf_ino")))log->reject_geometry=true;
	if(strstr(text,"metadata f2fs reject field=s_errors")||strstr(text,"metadata f2fs reject field=s_stop_reason"))log->reject_counter=true;
	return true;
}

static void le16(void*p,uint16_t v){uint8_t*b=p;b[0]=v;b[1]=v>>8;}
static void le32(void*p,uint32_t v){
	uint8_t*b=p;
	for(unsigned i=0;i<4;i++)b[i]=v>>(i*8U);
}
static void le64(void*p,uint64_t v){le32(p,v);le32((uint8_t*)p+4,v>>32);}

static uint8_t*super_block(f2fs_fake*f,unsigned copy){return f->super[copy]+1024;}
static uint8_t*checkpoint_block(f2fs_fake*f,unsigned copy){return f->cp[copy];}
static void refresh_super(f2fs_fake*f){
	for(unsigned copy=0;copy<2U;copy++)le32(super_block(f,copy)+F2FS_SUPER_CRC_OFFSET,
		f2fs_crc32(F2FS_MAGIC,super_block(f,copy),F2FS_SUPER_CRC_OFFSET));
}
static void refresh_checkpoint(f2fs_fake*f){
	for(unsigned copy=0;copy<2U;copy++)le32(checkpoint_block(f,copy)+F2FS_CP_CHECKSUM,
		f2fs_crc32(F2FS_MAGIC,checkpoint_block(f,copy),F2FS_CP_CHECKSUM));
}
static void set_super_u32(f2fs_fake*f,unsigned offset,uint32_t value){
	for(unsigned copy=0;copy<2U;copy++)le32(super_block(f,copy)+offset,value);
	refresh_super(f);
}
static void set_checkpoint_u32(f2fs_fake*f,unsigned offset,uint32_t value){
	for(unsigned copy=0;copy<2U;copy++)le32(checkpoint_block(f,copy)+offset,value);
	refresh_checkpoint(f);
}
static void set_checkpoint_u64(f2fs_fake*f,unsigned offset,uint64_t value){
	for(unsigned copy=0;copy<2U;copy++)le64(checkpoint_block(f,copy)+offset,value);
	refresh_checkpoint(f);
}

static int submit(gendisk*d,bio*b){
	f2fs_fake*f=d->private;
	uint64_t offset=b->sector*512U;
	int r=0;
	if(b->op!=BIO_READ){f->writes++;return EROFS;}
	f->reads++;
	for(size_t i=0;i<b->vec_count&&!r;i++)for(size_t j=0;j<b->vecs[i].len;j+=4096){
		uint64_t block=offset/4096;
		const uint8_t*data=NULL;
		if(f->fail_error&&block==f->fail_block){r=f->fail_error;break;}
		if(block<2)data=f->super[block];
		else if(block==512||block==514)data=f->cp[0];
		else if(block==1024||block==1026)data=f->cp[1];
		else if(block==513||block==1025)data=f->summary;
		else if(block==4096)data=f->inode;
		if(!data){r=EIO;break;}
		memcpy((uint8_t*)bio_vec_data(&b->vecs[i])+j,data,4096);offset+=4096;
	}
	bio_endio(b,r);
	return 0;
}

static int flush(gendisk*d){f2fs_fake*f=d->private;f->flushes++;return EROFS;}
static int reset(gendisk*d,bool verify){f2fs_fake*f=d->private;(void)verify;f->resets++;return EROFS;}
static const block_device_operations ops={.submit=submit,.flush=flush,.reset=reset};

static void checkpoint(uint8_t*p,uint64_t version,uint32_t flags){
	le64(p,version);le64(p+8,256);le64(p+16,1);
	le32(p+132,flags);le32(p+136,3);le32(p+140,1);le32(p+144,1);le32(p+148,1);
	le32(p+156,64);le32(p+160,64);le32(p+164,4092);
	le32(p+4092,f2fs_crc32(F2FS_MAGIC,p,4092));
}

static void fixture(f2fs_fake*f,unsigned entries){
	memzero(f,sizeof(*f));
	uint8_t*s=super_block(f,0);
	le32(s,F2FS_MAGIC);le32(s+8,9);le32(s+12,3);le32(s+16,12);le32(s+20,9);
	le32(s+24,1);le32(s+28,1);le64(s+36,4608);le32(s+44,1);le32(s+48,8);
	le32(s+52,2);le32(s+56,2);le32(s+60,2);le32(s+64,1);le32(s+68,1);
	le32(s+72,512);le32(s+76,512);le32(s+80,1536);le32(s+84,2560);le32(s+88,3584);
	le32(s+92,4096);le32(s+96,3);le32(s+100,1);le32(s+104,2);
	le32(s+2180,0x800);s[2184]=2;
	le32(s+2745,101);le32(s+2749,102);le32(s+2753,103);
	memset(s+2762,0,F2FS_MAX_STOP_REASON+F2FS_MAX_ERRORS);
	le32(s+32,3068);le32(s+3068,f2fs_crc32(F2FS_MAGIC,s,3068));
	memcpy(f->super[1],f->super[0],4096);
	checkpoint(f->cp[0],1,5);checkpoint(f->cp[1],2,5);
	/* overprovisioned segments, then free ones */
	le32(f->cp[1]+28,2);le32(f->cp[1]+32,1);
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

static void long_name_fixture(f2fs_fake*f){
	unsigned region=(F2FS_DEF_ADDRS_PER_INODE-F2FS_DEFAULT_INLINE_XATTR_ADDRS-1U)*4U;
	unsigned count=region*8U/(F2FS_DENTRY_SIZE*8U+F2FS_SLOT_SIZE*8U+1U);
	unsigned bitmap=(count+7U)/8U,reserved=region-count*(F2FS_DENTRY_SIZE+F2FS_SLOT_SIZE)-bitmap;
	uint8_t*base=f->inode+F2FS_INODE_ADDR_OFFSET+4,*entry=base+bitmap+reserved;
	uint8_t*name=base+bitmap+reserved+count*F2FS_DENTRY_SIZE;
	memset(base,0,region);
	for(unsigned i=0;i<32U;i++)base[i/8U]|=1U<<(i&7U);
	le32(entry+4,4);le16(entry+8,F2FS_NAME_MAX);entry[10]=2;
	memset(name,0x80,F2FS_NAME_MAX);
}

static bool expect_error(f2fs_fake*f,f2fs_probe_log*probe,int expected,bool*field){
	unsigned writes=f->writes,flushes=f->flushes,resets=f->resets;
	memset(probe,0,sizeof(*probe));
	int r=f2fs_readonly_probe(&f->disk);log_flush_sync();
	return r==expected&&f->writes==writes&&f->flushes==flushes&&f->resets==resets&&
		!f->disk.shared_claim_count&&(!field||*field);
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
	f2fs_probe_log probe={0};
	log_backend*backend=log_register_flush_cb_no_replay(
		"f2fs-readonly-probe-test",LOG_INFO,capture_probe,&probe);
	check(backend!=NULL,"capture f2fs probe records");
	fixture(f,1);
	fixture(f, 1);
	f->cp[1][400] ^= 1;
	check(!f2fs_probe_superblock_magic(&f->disk) && f->reads == 2 &&
	      !f->writes && !f->flushes && !f->resets,
	      "magic probe reads only two superblock units even with a bad checkpoint");
	fixture(f, 1);
	f->super[0][1024] ^= 1;
	check(f2fs_probe_superblock_magic(&f->disk) == EBADMSG && f->reads == 1,
	      "magic probe stops immediately on a bad first unit");
	fixture(f, 1);
	f->super[1][1024] ^= 1;
	check(f2fs_probe_superblock_magic(&f->disk) == EBADMSG && f->reads == 2,
	      "magic probe rejects a bad backup superblock");
	fixture(f, 1);
	check(!f2fs_readonly_probe(&f->disk),"valid coherent superblocks and clean CRC checkpoints list one root");
	log_flush_sync();
	check(probe.super&&probe.geometry&&probe.layout&&probe.checkpoint&&probe.errors&&probe.stop,
		"probe reports every geometry, counter and checkpoint field");
	check(f->reads&&!f->writes&&!f->flushes&&!f->resets&&!f->disk.shared_claim_count,
		"private mount/unmount uses reads and drops all claims without flush");
	fixture(f,1);long_name_fixture(f);
	check(sizeof(((f2fs_dirent*)0)->name)==FILE_NAME_MAX&&!f2fs_readonly_probe(&f->disk)&&!f->writes,
		"255-byte high-byte root name stays within the bounded escape buffer");
	fixture(f,1);
	check(!f2fs_verify_default_key(&f->disk),"metadata verifier accepts valid superblocks and checkpoints");
	f->fail_block=4096,f->fail_error=EIO;
	check(!f2fs_verify_default_key(&f->disk),"metadata verifier does not read the root inode");
	f->fail_block=1024,f->fail_error=EIO;
	check(f2fs_verify_default_key(&f->disk)==EIO,"metadata verifier preserves a checkpoint read error");
	f->fail_error=0;
	{
		uint8_t saved0=f->cp[0][4092],saved1=f->cp[1][4092];
		f->cp[0][4092]^=1,f->cp[1][4092]^=1;
		check(f2fs_verify_default_key(&f->disk)==EKEYREJECTED,
			"metadata verifier distinguishes checkpoint corruption from read failure");
		f->cp[0][4092]=saved0,f->cp[1][4092]=saved1;
	}
	fixture(f,70);
	check(!f2fs_readonly_probe(&f->disk)&&!f->writes,"large root listing truncates at 64 entries");
	fixture(f,1);f->disk.capacity=4096U*8U;
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"truncated disk capacity is rejected");
	fixture(f,1);set_super_u32(f,48,UINT32_MAX);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"segment count overflow is rejected");
	fixture(f,1);set_super_u32(f,64,0);
	check(expect_error(f,&probe,EUCLEAN,NULL),"zero SSA segments are rejected");
	fixture(f,1);set_super_u32(f,24,0);
	check(expect_error(f,&probe,EUCLEAN,NULL),"zero segments per section are rejected");
	fixture(f,1);set_super_u32(f,44,2);
	check(expect_error(f,&probe,EUCLEAN,NULL),"section geometry mismatch is rejected");
	fixture(f,1);set_super_u32(f,92,4095);
	check(expect_error(f,&probe,EUCLEAN,NULL),"main block address mismatch is rejected");
	fixture(f,1);set_super_u32(f,36,4095);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"block count below the layout is rejected");
	fixture(f,1);set_super_u32(f,2180,0x40000800U);
	check(expect_error(f,&probe,ENOTSUP,&probe.reject_feature),"unknown feature bits are rejected");
	fixture(f,1);set_super_u32(f,2180,F2FS_FEATURE_PRJQUOTA|F2FS_FEATURE_QUOTA_INO|
		F2FS_FEATURE_VERITY|F2FS_FEATURE_CASEFOLD|F2FS_FEATURE_SB_CHKSUM);
	set_super_u32(f,F2FS_SUPER_ENCODING_OFFSET,1);
	check(!f2fs_readonly_probe(&f->disk),
		"metadata-safe Android features including quota inode are accepted");
	fixture(f,1);set_super_u32(f,2180,F2FS_FEATURE_COMPRESSION|F2FS_FEATURE_SB_CHKSUM);
	check(!f2fs_readonly_probe(&f->disk),
		"read-only geometry probe accepts Android compression metadata");
	fixture(f,1);set_checkpoint_u32(f,132,F2FS_CP_UMOUNT|
		F2FS_CP_COMPACT_SUM|F2FS_CP_CRC_RECOVERY);
	check(!f2fs_readonly_probe(&f->disk),
		"read-only geometry probe accepts a CRC recovery checkpoint");
	static const struct {
		uint32_t feature;
		const char*name;
	} unsafe_features[]={
		{F2FS_FEATURE_BLKZONED,"blkzoned"},
		{F2FS_FEATURE_RO,"read-only"},
		{F2FS_FEATURE_DEVICE_ALIAS,"device alias"},
		{F2FS_FEATURE_PACKED_SSA,"packed SSA"}
	};
	for(unsigned i=0;i<ARRAY_SIZE(unsafe_features);i++){
		fixture(f,1);set_super_u32(f,2180,unsafe_features[i].feature);
		check(expect_error(f,&probe,ENOTSUP,&probe.reject_feature),
			unsafe_features[i].name);
	}
	fixture(f,1);set_checkpoint_u32(f,132,0x8001U);
	check(expect_error(f,&probe,ENOTSUP,&probe.reject_flags),"unknown checkpoint flags are rejected");
	fixture(f,1);set_super_u32(f,56,0);
	check(expect_error(f,&probe,EUCLEAN,NULL),"zero SIT segments are rejected");
	fixture(f,1);set_super_u32(f,60,0);
	check(expect_error(f,&probe,EUCLEAN,NULL),"zero NAT segments are rejected");
	fixture(f,1);set_super_u32(f,48,UINT32_MAX);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"segment count multiplication overflow is rejected");
	fixture(f,1);set_checkpoint_u32(f,164,191);
	check(expect_error(f,&probe,EINVAL,NULL),"checkpoint checksum offset is rejected");
	fixture(f,1);set_checkpoint_u32(f,136,0);
	check(expect_error(f,&probe,EINVAL,NULL),"checkpoint pack truncation is rejected");
	fixture(f,1);set_checkpoint_u32(f,136,UINT32_MAX);
	check(expect_error(f,&probe,EINVAL,NULL),"checkpoint payload overflow is rejected");
	fixture(f,1);set_super_u32(f,2794,1);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_counter),"nonzero error counter is rejected");
	fixture(f,1);set_super_u32(f,2762,1);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_counter),"nonzero stop counter is rejected");
	fixture(f,1);set_checkpoint_u32(f,32,UINT32_MAX);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"free segment count overflow is rejected");
	fixture(f,1);set_checkpoint_u64(f,8,511);
	check(!f2fs_readonly_probe(&f->disk),"user block count one below the main limit is accepted");
	fixture(f,1);set_checkpoint_u64(f,8,0);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"zero user block count is rejected");
	fixture(f,1);set_checkpoint_u64(f,8,512);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"user block count equal to the main limit is rejected");
	fixture(f,1);set_checkpoint_u64(f,8,513);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"user block count beyond main area is rejected");
	fixture(f,1);set_checkpoint_u32(f,144,UINT32_MAX);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"valid node count overflow is rejected");
	fixture(f,1);le32(super_block(f,0)+2745,UINT32_MAX);le32(super_block(f,1)+2745,UINT32_MAX);refresh_super(f);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_geometry),"quota inode outside NAT is rejected");
	static const uint32_t dirty[]={0x2U,0x8U,0x10U,0x800U,0x1000U,0x2000U,0x4000U};
	for(unsigned i=0;i<ARRAY_SIZE(dirty);i++){
		fixture(f,1);set_checkpoint_u32(f,132,0x5U|dirty[i]);
		check(expect_error(f,&probe,EUCLEAN,&probe.reject_flags),
			"unsafe checkpoint flag is rejected with field=ckpt_flags");
	}
	fixture(f,1);set_checkpoint_u32(f,132,0x4U);
	check(expect_error(f,&probe,EUCLEAN,&probe.reject_flags),
		"missing checkpoint UMOUNT is rejected with field=ckpt_flags");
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
	if(backend)check(!log_unregister_flush_cb(backend),"remove f2fs probe record capture");
	free(f);
	log_info("=== F2FS read-only self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(f2fs_readonly,"f2fs-readonly","Strict clean checkpoint metadata probe",f2fs_readonly_selftest,SELFTEST_DEFAULT);

#define F2FS_GATE_CP_BLK 512U
#define F2FS_GATE_SIT_BLK 1536U
#define F2FS_GATE_NAT_BLK 2560U
#define F2FS_GATE_SSA_BLK 3584U
#define F2FS_GATE_MAIN_BLK 4096U
#define F2FS_GATE_BLOCKS 7168U
#define F2FS_GATE_MAIN_SEGS 6U
#define F2FS_GATE_WRITE_PAGES 32U

typedef struct f2fs_gate_write_page{
	uint32_t block;
	uint8_t data[F2FS_BLOCK_SIZE];
}f2fs_gate_write_page;

typedef struct f2fs_gate_disk{
	gendisk disk;
	request_queue queue;
	uint8_t super[2][4096];
	uint8_t cp[2][4096];
	uint8_t summaries[6][4096];
	uint8_t sit[4096];
	uint8_t nat[4096];
	uint8_t zero[4096];
	uint8_t root[4096];
	unsigned reads,writes;
	bool fail_writes;
	unsigned write_page_count;
	f2fs_gate_write_page write_pages[F2FS_GATE_WRITE_PAGES];
}f2fs_gate_disk;

static void f2fs_gate_summary(uint8_t*block,bool node){
	memzero(block,F2FS_BLOCK_SIZE);
	block[F2FS_SUM_TYPE]=node?1:0;
}

static void f2fs_gate_sit(uint8_t*block){
	memzero(block,F2FS_BLOCK_SIZE);
	le16(block,1);
	block[2]=0x80;
}

static void f2fs_gate_nat(uint8_t*block){
	unsigned offset=3U*F2FS_NAT_ENTRY_SIZE;
	memzero(block,F2FS_BLOCK_SIZE);
	block[offset]=0;
	le32(block+offset+1,3);
	le32(block+offset+5,F2FS_GATE_MAIN_BLK);
}

static const uint8_t*f2fs_gate_base_block(f2fs_gate_disk*g,uint64_t block){
	if(block<2U)return g->super[block];
	if(block==F2FS_GATE_CP_BLK||block==F2FS_GATE_CP_BLK+7U)return g->cp[0];
	if(block==F2FS_GATE_CP_BLK+512U||block==F2FS_GATE_CP_BLK+512U+7U)
		return g->cp[1];
	if(block>=F2FS_GATE_CP_BLK+1U&&block<=F2FS_GATE_CP_BLK+6U)
		return g->summaries[block-F2FS_GATE_CP_BLK-1U];
	if(block>=F2FS_GATE_CP_BLK+512U+1U&&
	   block<=F2FS_GATE_CP_BLK+512U+6U)
		return g->summaries[block-F2FS_GATE_CP_BLK-512U-1U];
	if(block==F2FS_GATE_SIT_BLK)return g->sit;
	if(block==F2FS_GATE_NAT_BLK)return g->nat;
	if(block==F2FS_GATE_MAIN_BLK)return g->root;
	return g->zero;
}

static f2fs_gate_write_page*f2fs_gate_write_page_find(
	f2fs_gate_disk*g,uint64_t block
){
	for(unsigned i=0;i<g->write_page_count;i++)
		if(g->write_pages[i].block==block)return g->write_pages+i;
	return NULL;
}

static bool f2fs_gate_written_umount_checkpoint(f2fs_gate_disk*g){
	static const uint32_t blocks[]={
		F2FS_GATE_CP_BLK,F2FS_GATE_CP_BLK+7U,
		F2FS_GATE_CP_BLK+512U,F2FS_GATE_CP_BLK+512U+7U,
	};
	for(size_t i=0;i<ARRAYLEN(blocks);i++){
		f2fs_gate_write_page*page=f2fs_gate_write_page_find(g,blocks[i]);
		if(page&&(optical_le32(page->data+132)&F2FS_CP_UMOUNT))return true;
	}
	return false;
}

static int f2fs_gate_submit(gendisk*disk,bio*b){
	f2fs_gate_disk*g=disk->private;
	if(!g||!b)return EINVAL;
	if(b->op==BIO_WRITE){
		g->writes++;
		int r=g->fail_writes?EIO:0;
		uint64_t offset=b->sector*512U;
		for(size_t i=0;i<b->vec_count&&!r;i++){
			const uint8_t*src=b->vecs[i].data;
			size_t done=0;
			while(done<b->vecs[i].len){
				uint64_t block=offset/F2FS_BLOCK_SIZE;
				if(block>=F2FS_GATE_BLOCKS){r=EIO;break;}
				size_t inside=(size_t)(offset%F2FS_BLOCK_SIZE);
				size_t chunk=MIN(b->vecs[i].len-done,
					(size_t)F2FS_BLOCK_SIZE-inside);
				f2fs_gate_write_page*page=
					f2fs_gate_write_page_find(g,block);
				if(!page){
					if(g->write_page_count>=F2FS_GATE_WRITE_PAGES){
						r=ENOSPC;
						break;
					}
					page=g->write_pages+g->write_page_count++;
					page->block=(uint32_t)block;
					memcpy(page->data,f2fs_gate_base_block(g,block),
						sizeof(page->data));
				}
				memcpy(page->data+inside,src+done,chunk);
				offset+=chunk,done+=chunk;
			}
		}
		bio_endio(b,r);
		return 0;
	}
	if(b->op!=BIO_READ)return EINVAL;
	g->reads++;
	uint64_t offset=b->sector*512U;
	for(size_t i=0;i<b->vec_count;i++){
		uint8_t*dst=b->vecs[i].data;
		size_t done=0;
		while(done<b->vecs[i].len){
			uint64_t block=offset/F2FS_BLOCK_SIZE;
			size_t inside=(size_t)(offset%F2FS_BLOCK_SIZE);
			size_t chunk=MIN(b->vecs[i].len-done,
				(size_t)F2FS_BLOCK_SIZE-inside);
			f2fs_gate_write_page*page=f2fs_gate_write_page_find(g,block);
			const uint8_t*data=page?page->data:
				f2fs_gate_base_block(g,block);
			memcpy(dst+done,data+inside,chunk);
			offset+=chunk,done+=chunk;
		}
	}
	bio_endio(b,0);
	return 0;
}

static int f2fs_gate_flush(gendisk*disk){
	(void)disk;
	return 0;
}

static const block_device_operations f2fs_gate_ops={
	.submit=f2fs_gate_submit,
	.flush=f2fs_gate_flush,
};

static void f2fs_gate_checkpoint(uint8_t*block,uint64_t version,uint32_t flags){
	memzero(block,F2FS_BLOCK_SIZE);
	le64(block+0,version);
	le64(block+8,512);
	le64(block+16,1);
	le32(block+28,5);
	le32(block+132,flags);
	le32(block+136,8);
	le32(block+140,1);
	le32(block+144,1);
	le32(block+148,1);
	le32(block+156,64);
	le32(block+160,64);
	le32(block+164,F2FS_CP_CHECKSUM);
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++){
		bool node=i>=F2FS_HOT_NODE;
		le32(block+(node?36:84)+4*(i%3),i);
		le16(block+(node?68:116)+2*(i%3),0);
	}
	le32(block+F2FS_CP_CHECKSUM,f2fs_crc32(F2FS_MAGIC,block,F2FS_CP_CHECKSUM));
}

static void f2fs_gate_fixture(f2fs_gate_disk*g,uint32_t cp_flags,uint32_t feature){
	memzero(g,sizeof(*g));
	uint8_t*s=g->super[0]+F2FS_SUPER_OFFSET;
	le32(s+0,F2FS_MAGIC);
	le32(s+8,9);le32(s+12,3);le32(s+16,12);le32(s+20,9);
	le32(s+24,1);le32(s+28,1);le64(s+36,F2FS_GATE_BLOCKS);
	le32(s+44,F2FS_GATE_MAIN_SEGS);le32(s+48,13);le32(s+52,2);
	le32(s+56,2);le32(s+60,2);le32(s+64,1);le32(s+68,F2FS_GATE_MAIN_SEGS);
	le32(s+72,F2FS_GATE_CP_BLK);le32(s+76,F2FS_GATE_CP_BLK);
	le32(s+80,F2FS_GATE_SIT_BLK);le32(s+84,F2FS_GATE_NAT_BLK);
	le32(s+88,F2FS_GATE_SSA_BLK);le32(s+92,F2FS_GATE_MAIN_BLK);
	le32(s+96,3);le32(s+100,1);le32(s+104,2);
	le32(s+2180,feature);s[2184]=0;
	memset(s+2762,0,F2FS_MAX_STOP_REASON+F2FS_MAX_ERRORS);
	le32(s+32,F2FS_SUPER_CRC_OFFSET);
	le32(s+3068,f2fs_crc32(F2FS_MAGIC,s,F2FS_SUPER_CRC_OFFSET));
	memcpy(g->super[1],g->super[0],F2FS_BLOCK_SIZE);
	f2fs_gate_checkpoint(g->cp[0],1,cp_flags);
	f2fs_gate_checkpoint(g->cp[1],2,cp_flags);
	for(unsigned i=0;i<6U;i++)f2fs_gate_summary(g->summaries[i],i>=3U);
	f2fs_gate_sit(g->sit);
	f2fs_gate_nat(g->nat);
	le16(g->root,S_IFDIR|0700);g->root[3]=F2FS_INLINE_DENTRY;
	le64(g->root+16,F2FS_BLOCK_SIZE);le64(g->root+24,1);
	le32(g->root+F2FS_NODE_FOOTER_OFFSET,3);
	le32(g->root+F2FS_NODE_FOOTER_OFFSET+4,3);
	blk_queue_init(&g->queue);
	g->disk=(gendisk){
		.capacity=(uint64_t)F2FS_GATE_BLOCKS*(F2FS_BLOCK_SIZE/512U),
		.logical_block_size=F2FS_BLOCK_SIZE,.registered=true,
		.queue=&g->queue,.ops=&f2fs_gate_ops,.private=g,
	};
	spinlock_init(&g->disk.claim_lock);
	spinlock_init(&g->disk.lifetime_lock);
	g->fail_writes=true;
}

static bool f2fs_gate_check(bool ok,const char*what){
	if(!ok)log_error("F2FS write gate: FAIL: %s",what);
	return ok;
}

/* A volume left mounted still uses the fixture, so it is kept, not freed. */
static void f2fs_gate_disk_free(f2fs_gate_disk*g){
	if(g&&blk_claimed(&g->disk)){
		(void)f2fs_gate_check(false,"keep the disk of a volume that did not unmount");
		return;
	}
	free(g);
}

static int f2fs_gate_mount(
	f2fs_gate_disk*g,const char*name,const char*options,
	file**folder_out,filesystem**fs_out
){
	file*folder=NULL;
	int r=file_mkdir(filesystem_get_root(),&folder,name,0755);
	if(r)return r;
	r=filesystem_mount_ex(folder,"f2fs",name,&g->disk,0,options,fs_out);
	if(r){
		(void)file_remove(folder);
		file_unref(folder);
		return r;
	}
	*folder_out=folder;
	return 0;
}

static int f2fs_gate_readonly_fallback(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	int shared_token;
	struct statfs st;
	bool ok=true;
	int r=ENOMEM;
	if(!g)return ENOMEM;
	f2fs_gate_fixture(g,F2FS_CP_CRC_RECOVERY,
		F2FS_FEATURE_SB_CHKSUM);
	r=f2fs_gate_mount(g,"f2fs-gate-ro",NULL,&folder,&fs);
	if(r)goto out;
	ok&=f2fs_gate_check(fs&&(fs->mount_flags&MS_RDONLY)&&
		!fs->write_admitted,
		"checkpoint without UMOUNT stays read-only without rw consent");
	ok&=f2fs_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_RDONLY),
		"F2FS fallback statfs reports read-only");
	ok&=f2fs_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"F2FS fallback cannot be remounted writable");
	ok&=f2fs_gate_check(file_create(folder,&fo,"blocked",FILE_RW,0600)==EROFS,
		"F2FS fallback refuses creation");
	ok&=f2fs_gate_check(!g->writes,"F2FS read-only fallback never writes media");
	int claim_result=blk_claim_range_shared(&g->disk,&shared_token,0,
		g->disk.capacity);
	ok&=f2fs_gate_check(!claim_result,
		"F2FS read-only fallback holds a shared claim");
	if(!claim_result)blk_release_range(&g->disk,&shared_token,0,g->disk.capacity);
	ok&=f2fs_gate_check(filesystem_umount(folder)==0,"unmount read-only F2FS");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	f2fs_gate_disk_free(g);
	return r;
}

static int f2fs_gate_default_readonly(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	bool ok=true;
	int r=ENOMEM;
	if(!g)return ENOMEM;
	f2fs_gate_fixture(g,F2FS_CP_UMOUNT,F2FS_FEATURE_SB_CHKSUM);
	g->fail_writes=false;
	r=f2fs_gate_mount(g,"f2fs-gate-default",NULL,&folder,&fs);
	if(r)goto out;
	ok&=f2fs_gate_check((fs->mount_flags&MS_RDONLY)&&!fs->write_admitted,
		"clean F2FS mounts read-only without rw consent");
	ok&=f2fs_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_RDONLY),
		"default read-only F2FS statfs reports ST_RDONLY");
	ok&=f2fs_gate_check(!g->writes,
		"default read-only F2FS mount does not write media");
	r=file_create(folder,&fo,"blocked",FILE_RW,0600);
	ok&=f2fs_gate_check(r==EROFS&&!fo,
		"default read-only F2FS refuses metadata creation");
	if(fo)file_unref(fo),fo=NULL;
	ok&=f2fs_gate_check(!filesystem_umount(folder),
		"unmount default read-only F2FS");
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
	f2fs_gate_disk_free(g);
	return r;
}

static int f2fs_gate_forced_write(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	bool ok=true;
	int r=ENOMEM;
	if(!g)return ENOMEM;
	f2fs_gate_fixture(g,F2FS_CP_CRC_RECOVERY,
		F2FS_FEATURE_SB_CHKSUM);
	r=f2fs_gate_mount(g,"f2fs-gate-rw","rw",&folder,&fs);
	ok&=f2fs_gate_check(r==EUCLEAN&&!fs,
		"F2FS rejects writable mount without checkpoint UMOUNT");
	ok&=f2fs_gate_check(!g->writes&&!blk_claimed(&g->disk),
		"F2FS forced rejection leaves no writes or claim");
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	r=f2fs_gate_mount(g,"f2fs-gate-force","rw,force",&folder,&fs);
	ok&=f2fs_gate_check(r!=0&&!fs,
		"F2FS force option cannot bypass the write gate");
	r=ok?0:EIO;
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	f2fs_gate_disk_free(g);
	return r;
}

static int f2fs_gate_volatile_media(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	file*folder=NULL;
	filesystem*fs=NULL;
	struct statfs st;
	bool published=false,ok=true;
	int r=ENOMEM;
	if(!g)return ENOMEM;
	f2fs_gate_fixture(g,F2FS_CP_UMOUNT,F2FS_FEATURE_SB_CHKSUM);
	strlcpy(g->disk.name,"f2fs-gate-volatile-ro",sizeof(g->disk.name));
	g->disk.dev=makedev(246,4);
	g->disk.private_copy=false;
	g->disk.registered=false;
	g->fail_writes=false;
	r=blk_disk_test_publish(&g->disk);
	if(r)goto out;
	published=true;
	blk_disk_probe_stop(&g->disk);
	r=f2fs_gate_mount(g,"f2fs-gate-user-volatile","volatile",
		&folder,&fs);
	ok&=f2fs_gate_check(r==EINVAL&&!fs,
		"registered non-private media rejects user volatile before claims");
	ok&=f2fs_gate_check(!blk_claimed(&g->disk),
		"rejected F2FS volatile mount acquires no block claim");
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder),folder=NULL,fs=NULL;
	}
	r=blk_disk_test_unpublish(&g->disk);
	ok&=f2fs_gate_check(!r,"unpublish the non-private F2FS volatile fixture");
	if(r)goto out;
	published=false;
	f2fs_gate_fixture(g,F2FS_CP_UMOUNT,F2FS_FEATURE_SB_CHKSUM);
	strlcpy(g->disk.name,"f2fs-gate-volatile",sizeof(g->disk.name));
	g->disk.dev=makedev(246,5);
	g->disk.private_copy=true;
	g->disk.registered=false;
	g->fail_writes=false;
	r=blk_disk_test_publish(&g->disk);
	if(r)goto out;
	published=true;
	blk_disk_probe_stop(&g->disk);
	r=f2fs_gate_mount(g,"f2fs-gate-private-volatile","rw,volatile",
		&folder,&fs);
	if(r)goto out;
	ok&=f2fs_gate_check(fs->volatile_media&&fs->write_admitted&&
		filesystem_mount_has_option(fs,"volatile"),
		"registered private F2FS media admits the kernel volatile option");
	ok&=f2fs_gate_check(!file_statfs(folder,&st)&&(st.f_flags&ST_VOLATILE),
		"private volatile F2FS media is reported through statfs");
	ok&=f2fs_gate_check(!g->writes,
		"private volatile F2FS mount does not write before admission returns");
	ok&=f2fs_gate_check(!filesystem_umount(folder),
		"unmount private volatile F2FS");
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
		blk_disk_probe_stop(&g->disk);
		int unpublish=blk_disk_test_unpublish(&g->disk);
		if(unpublish){
			log_error("F2FS volatile test disk unpublish failed: %d",unpublish);
			r=unpublish;
		}
	}
	f2fs_gate_disk_free(g);
	return r;
}

static int f2fs_gate_poison(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	bool ok=true;
	int r=ENOMEM;
	if(!g)return ENOMEM;
	f2fs_gate_fixture(g,F2FS_CP_UMOUNT,F2FS_FEATURE_SB_CHKSUM);
	r=f2fs_gate_mount(g,"f2fs-gate-poison","rw",&folder,&fs);
	if(r)goto out;
	ok&=f2fs_gate_check(!(fs->mount_flags&MS_RDONLY)&&fs->write_admitted,
		"clean F2FS mounts writable through the gate");
	r=file_create(folder,&fo,"broken",FILE_RW,0600);
	ok&=f2fs_gate_check(r==EIO,"injected F2FS write failure returns EIO");
	ok&=f2fs_gate_check(fs->poisoned&&fs->write_stopped&&
		(filesystem_mount_flags(folder)&MS_RDONLY),
		"unrecoverable F2FS write error poisons the mount");
	ok&=f2fs_gate_check(file_create(folder,&fo,"later",FILE_RW,0600)==EROFS,
		"poisoned F2FS refuses later writes");
	if(fo)file_unref(fo),fo=NULL;
	ok&=f2fs_gate_check(filesystem_umount(folder)==0,"unmount poisoned F2FS");
	(void)file_remove(folder);
	if(folder)file_unref(folder);
	folder=NULL;
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder)file_unref(folder);
	f2fs_gate_disk_free(g);
	return r;
}

static int f2fs_gate_crc_roundtrip(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	file*folder=NULL,*fo=NULL;
	filesystem*fs=NULL;
	size_t done=0;
	int shared_token;
	bool ok=true;
	int r=ENOMEM;
	if(!g)return ENOMEM;
	f2fs_gate_fixture(g,F2FS_CP_UMOUNT|F2FS_CP_CRC_RECOVERY,
		F2FS_FEATURE_SB_CHKSUM);
	g->fail_writes=false;
	r=f2fs_gate_mount(g,"f2fs-gate-crc-first","rw",&folder,&fs);
	if(r)goto out;
	ok&=f2fs_gate_check(fs->write_admitted&&
		!(fs->mount_flags&MS_RDONLY),
		"CRC_RECOVERY is writable while the checkpoint is clean and unmounted");
	ok&=f2fs_gate_check(!file_create(folder,&fo,"roundtrip",FILE_RW,0600)&&
		!file_write_at(fo,0,"checkpoint",10,&done)&&done==10,
		"write data through the CRC_RECOVERY checkpoint");
	if(fo){file_unref(fo);fo=NULL;}
	ok&=f2fs_gate_check(!filesystem_write_gate_check(fs)&&fs->write_admitted,
		"checkpoint admission remains writable after a CRC_RECOVERY commit");
	ok&=f2fs_gate_check(!filesystem_remount(folder,MS_REMOUNT|MS_RDONLY)&&
		(fs->mount_flags&MS_RDONLY)&&fs->write_stopped,
		"RW-to-RO remount closes the F2FS writer session");
	int claim_result=blk_claim_range_shared(&g->disk,&shared_token,0,
		g->disk.capacity);
	ok&=f2fs_gate_check(!claim_result,
		"F2FS remount releases the exclusive range claim");
	if(!claim_result)blk_release_range(&g->disk,&shared_token,0,g->disk.capacity);
	ok&=f2fs_gate_check(filesystem_remount(folder,MS_REMOUNT)==EROFS,
		"F2FS does not upgrade an RO remount to RW");
	ok&=f2fs_gate_check(!filesystem_umount(folder),
		"unmount after a CRC_RECOVERY checkpoint write");
	(void)file_remove(folder);
	file_unref(folder),folder=NULL,fs=NULL;
	r=f2fs_gate_mount(g,"f2fs-gate-close-checkpoint","rw",&folder,&fs);
	if(r)ok=false;
	optical_super*closed_super=fs?fs->userdata:NULL;
	f2fs_volume*closed_volume=closed_super?f2fs_volume_of(closed_super):NULL;
	ok&=f2fs_gate_check(closed_volume&&
		(closed_volume->cp_flags&F2FS_CP_UMOUNT)&&
		f2fs_gate_written_umount_checkpoint(g),
		"read back the UMOUNT checkpoint persisted by the closed writer");
	if(folder){
		if(filesystem_umount(folder))ok=false;
		(void)file_remove(folder);
		file_unref(folder);
		folder=NULL,fs=NULL;
	}
	g->write_page_count=0;
	f2fs_gate_checkpoint(g->cp[0],3,
		F2FS_CP_UMOUNT|F2FS_CP_CRC_RECOVERY);
	f2fs_gate_checkpoint(g->cp[1],4,
		F2FS_CP_UMOUNT|F2FS_CP_CRC_RECOVERY);
	r=f2fs_gate_mount(g,"f2fs-gate-crc-remount","rw",&folder,&fs);
	ok&=f2fs_gate_check(!r&&fs&&fs->write_admitted&&
		!(fs->mount_flags&MS_RDONLY),
		"rw remount admits the CRC_RECOVERY checkpoint after clean unmount");
	if(folder){
		if(filesystem_umount(folder))ok=false;
		(void)file_remove(folder);
		file_unref(folder);
		folder=NULL,fs=NULL;
	}
	r=ok?0:EIO;
out:
	if(fo)file_unref(fo);
	if(folder){
		if(fs)(void)filesystem_umount(folder);
		(void)file_remove(folder);
		file_unref(folder);
	}
	f2fs_gate_disk_free(g);
	log_info("F2FS CRC checkpoint roundtrip: %s",r?"failed":"passed");
	return r;
}

static int f2fs_gate_shared_attach(void){
	f2fs_gate_disk*g=zalloc(sizeof(*g));
	fs_driver*driver=fs_driver_lookup("f2fs");
	file*first=NULL,*second=NULL,*fo=NULL;
	filesystem*fs=NULL;
	size_t done=0;
	bool disk_added=false,ok=true;
	int r=ENOMEM,create_result,write_result;
	if(!g||!driver){r=ENOMEM;goto out;}
	f2fs_gate_fixture(g,F2FS_CP_UMOUNT,F2FS_FEATURE_SB_CHKSUM);
	g->fail_writes=false;
	g->disk.registered=false;
	g->disk.private_copy=false;
	g->disk.no_partition_scan=true;
	strlcpy(g->disk.name,"f2fs-gate-block",sizeof(g->disk.name));
	g->disk.dev=makedev(246,3);
	if((r=blk_disk_test_publish(&g->disk)))goto out;
	disk_added=true;
	/* Keep block-link probes from outliving this stack-owned test disk. */
	blk_disk_probe_stop(&g->disk);
	r=file_open_block_volume_ex(driver,g->disk.registry_id,false,0,&first);
	if(r)goto out;
	fs=first->fs;
	ok&=f2fs_gate_check(fs->write_admitted&&
		!(fs->mount_flags&MS_RDONLY),"block-volume creator is admitted");
	create_result=file_create(first,&fo,"shared",FILE_RW,0600);
	write_result=create_result?create_result:
		file_write_at(fo,0,"checkpoint",10,&done);
	if(create_result||write_result||done!=10)
		log_error("F2FS block-volume writer result create=%d write=%d done=%zu pages=%u",
			create_result,write_result,done,g->write_page_count);
	ok&=f2fs_gate_check(!create_result&&!write_result&&done==10,
		"block-volume writer commits a CRC_RECOVERY checkpoint");
	optical_super*super=fs->userdata;
	f2fs_volume*volume=f2fs_volume_of(super);
	ok&=f2fs_gate_check(volume&&(volume->cp_flags&F2FS_CP_CRC_RECOVERY),
		"the committed checkpoint advertises CRC_RECOVERY");
	ok&=f2fs_gate_check(!filesystem_write_gate_check(fs)&&fs->write_admitted,
		"the writer remains admitted after checkpoint commit");
	r=file_open_block_volume_ex(driver,g->disk.registry_id,false,0,&second);
	if(r)log_error("F2FS later block-volume attach result=%d",r);
	ok&=f2fs_gate_check(!r&&second,
		"a later block-volume attach opens the admitted volume");
	ok&=f2fs_gate_check(second&&second->fs==fs,
		"a later block-volume attach reuses the writer filesystem");
	ok&=f2fs_gate_check(fs->write_admitted&&!(fs->mount_flags&MS_RDONLY),
		"a later block-volume attach preserves the admitted writer");
	r=ok?0:EIO;
out:
	if(fo){
		int sync=file_sync(fo);
		if(sync){
			log_error("F2FS block-volume test file sync failed: %d",sync);
			ok=false;
			r=sync;
		}
		file_unref(fo),fo=NULL;
	}
	if(second)file_unref(second);
	if(first)file_unref(first);
	if(disk_added){
		blk_disk_probe_stop(&g->disk);
		int unpublish=blk_disk_test_unpublish(&g->disk);
		if(unpublish){
			unsigned openers,in_flight,probe_users;
			spinlock_lock(&g->disk.lifetime_lock);
			openers=g->disk.openers;
			in_flight=g->disk.in_flight;
			probe_users=g->disk.probe_users;
			spinlock_unlock(&g->disk.lifetime_lock);
			log_error("F2FS test disk unpublish failed: %d "
				"openers=%u in_flight=%u probes=%u claimed=%u",
				unpublish,openers,in_flight,probe_users,
				(unsigned)blk_claimed(&g->disk));
			r=unpublish;
			ok=false;
		}else disk_added=false;
	}
	if(!disk_added)free(g);
	if(!ok&&!r)r=EIO;
	log_info("F2FS shared checkpoint attach: %s",r?"failed":"passed");
	return r;
}

static int f2fs_gate_selftest(void){
	int r=0,e;
	if((e=f2fs_gate_default_readonly())&&!r)r=e;
	if((e=f2fs_gate_readonly_fallback())&&!r)r=e;
	if((e=f2fs_gate_forced_write())&&!r)r=e;
	if((e=f2fs_gate_volatile_media())&&!r)r=e;
	if((e=f2fs_gate_poison())&&!r)r=e;
	if((e=f2fs_gate_crc_roundtrip())&&!r)r=e;
	if((e=f2fs_gate_shared_attach())&&!r)r=e;
	log_info("F2FS write gate self test: %s",r?"failed":"passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(f2fs_gate,"f2fs-gate",
	"F2FS read-only fallback, forced-write rejection and write poisoning",
	f2fs_gate_selftest,SELFTEST_DEFAULT);
