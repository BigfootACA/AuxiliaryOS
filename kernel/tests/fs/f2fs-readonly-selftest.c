/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/f2fs/f2fs.h"
#include<kernel/fs/f2fs.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdio.h>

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
		memcpy((uint8_t*)b->vecs[i].data+j,data,4096);offset+=4096;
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
	le32(f->cp[1]+28,1);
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
	static const struct {
		uint32_t feature;
		const char*name;
	} unsafe_features[]={
		{F2FS_FEATURE_COMPRESSION,"compression"},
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
	fixture(f,1);set_checkpoint_u32(f,28,UINT32_MAX);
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
