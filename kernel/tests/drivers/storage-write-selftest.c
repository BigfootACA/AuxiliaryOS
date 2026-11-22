#define TAG "ufs-write-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hash.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<install/protected-partition.h>

#define WRITE_CHUNK (1024U*1024U)
#define LARGE_BYTES (64U*1024U*1024U)
#define CONCURRENT_BYTES (8U*1024U*1024U)
#define UNALIGNED_OFFSET (72U*1024U*1024U+12345U)
#define UNALIGNED_BYTES 65537U

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static uint64_t pattern_next(uint64_t*state){
	uint64_t x=*state;
	x^=x<<13,x^=x>>7,x^=x<<17;
	return *state=x;
}

static void pattern_fill(uint8_t*buffer,size_t length,uint64_t seed){
	uint64_t state=seed?:1U;
	for(size_t i=0;i<length;i+=sizeof(state)){
		uint64_t value=pattern_next(&state);
		size_t chunk=MIN(length-i,sizeof(value));
		memcpy(buffer+i,&value,chunk);
	}
}

static file*open_partition(const char*label,bool write){
	char path[FILE_PATH_MAX];
	file*f=NULL;
	int r;
	if(snprintf(path,sizeof(path),"/dev/disk/by-partlabel/%s",label)<0)return NULL;
	r=file_open(NULL,&f,path,write?FILE_RW:FILE_READ);
	if(r){errno=r;return NULL;}
	return f;
}

static int write_region(
	file*fo,uint64_t offset,uint64_t length,uint64_t seed,
	uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE]
){
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	uint8_t*buffer=malloc(WRITE_CHUNK);
	uint64_t done=0;
	int r=0;
	if(!hash||!buffer){r=ENOMEM;goto out;}
	while(done<length){
		size_t chunk=(size_t)MIN(length-done,(uint64_t)WRITE_CHUNK);
		pattern_fill(buffer,chunk,seed+(uint64_t)done);
		if((r=crypto_hash_update(hash,buffer,chunk))!=0)break;
		if((r=file_pwrite(fo,(off_t)(offset+done),buffer,chunk))!=0)break;
		done+=chunk;
	}
	if(!r)r=file_sync(fo);
	if(!r)r=crypto_hash_final(hash,expected,CRYPTO_SHA256_DIGEST_SIZE);
out:
	free(buffer);
	crypto_hash_free(hash);
	return r;
}

static int verify_region(
	file*fo,uint64_t offset,uint64_t length,
	const uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE]
){
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	uint8_t*buffer=malloc(WRITE_CHUNK),digest[CRYPTO_SHA256_DIGEST_SIZE];
	uint64_t done=0;
	int r=0;
	if(!hash||!buffer){r=ENOMEM;goto out;}
	while(done<length){
		size_t chunk=(size_t)MIN(length-done,(uint64_t)WRITE_CHUNK);
		if((r=file_pread(fo,(off_t)(offset+done),buffer,chunk))!=0)break;
		if((r=crypto_hash_update(hash,buffer,chunk))!=0)break;
		done+=chunk;
	}
	if(!r)r=crypto_hash_final(hash,digest,sizeof(digest));
	if(!r&&memcmp(digest,expected,sizeof(digest)))r=EIO;
out:
	free(buffer);
	crypto_hash_free(hash);
	return r;
}

static int pattern_digest(
	uint64_t length,uint64_t seed,
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE]
){
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	uint8_t*buffer=malloc(WRITE_CHUNK);
	uint64_t done=0;
	int r=hash&&buffer?0:ENOMEM;
	while(!r&&done<length){
		size_t chunk=(size_t)MIN(length-done,(uint64_t)WRITE_CHUNK);
		pattern_fill(buffer,chunk,seed+done);
		r=crypto_hash_update(hash,buffer,chunk);
		done+=chunk;
	}
	if(!r)r=crypto_hash_final(hash,digest,CRYPTO_SHA256_DIGEST_SIZE);
	free(buffer),crypto_hash_free(hash);
	return r;
}

typedef struct write_worker{
	const char*label;
	uint64_t seed;
	uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE];
	int result;
}write_worker;

static int concurrent_worker(void*data){
	write_worker*worker=data;
	file*fo=open_partition(worker->label,true);
	if(!fo)return errno?:ENODEV;
	worker->result=write_region(fo,0,CONCURRENT_BYTES,worker->seed,worker->expected);
	file_unref(fo);
	return worker->result;
}

static bool write_concurrent_partitions(gendisk*a,gendisk*b){
	write_worker workers[2]={{.label="ufs-b",.seed=0x123456789abcdef0ULL},
		{.label="ufs-c",.seed=0xfedcba9876543210ULL}};
	task*tasks[2]={NULL,NULL};
	int codes[2]={0,0};
	bool ok=true;
	for(unsigned i=0;i<2U;i++){
		if(!(tasks[i]=task_create_kernel_ex("ufs-write-worker",concurrent_worker,
			&workers[i],TASK_PRIORITY_DEFAULT,false))||task_start(tasks[i])){
			check(false,"start concurrent partition writers");
			ok=false;
			break;
		}
	}
	for(unsigned i=0;i<2U;i++)if(tasks[i]){
		if(task_join(tasks[i],&codes[i])||codes[i]){
			log_error("concurrent worker %s failed: %s",workers[i].label,
				strerror(codes[i]?:EIO));
			ok=false;
		}
		tasks[i]=NULL;
	}
	check(ok,"concurrent writers finish on separate partitions");
	for(unsigned i=0;i<2U;i++){
		file*fo=open_partition(workers[i].label,false);
		bool valid=fo&&!verify_region(fo,0,CONCURRENT_BYTES,workers[i].expected);
		if(fo)file_unref(fo);
		check(valid,"concurrent partition data reads back");
	}
	check(a&&b&&a->parent!=b->parent,"concurrent partitions span UFS logical units");
	return ok;
}

static gendisk*partition(const char*label){
	gendisk*d=blk_disk_get_by_partlabel(label);
	if(!d)log_error("missing UFS test partition %s",label);
	return d;
}

static void test_shared_protected_policy(void){
	uint8_t boot_type[16],safe_type[16],firmware_type[16];
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE];
	check(install_protected_partition_guid_parse(
		"20117f86-e985-4357-b9ee-374bc1d8487d",boot_type)&&
		install_protected_partition_guid_parse(
		"0fc63daf-8483-4772-8e79-3d69d8477de4",safe_type)&&
		install_protected_partition_guid_parse(
		"a11d2a7c-d82a-4c2f-8a01-1805240e6626",firmware_type),
		"parse protected-partition GPT test GUIDs");
	check(install_protected_partition_guid_format(boot_type,text)&&
		!strcmp(text,"20117f86-e985-4357-b9ee-374bc1d8487d"),
		"format protected-partition GPT test GUIDs");
	check(install_protected_partition_name_matches("persist",7)&&
		install_protected_partition_name_matches("PERSIST_B",9)&&
		install_protected_partition_name_matches("rpmb_a",6)&&
		install_protected_partition_name_matches("FSG_B",5)&&
		install_protected_partition_name_matches("rpmb",4)&&
		install_protected_partition_name_matches("fsg",3)&&
		install_protected_partition_name_matches(" modem_a",8)&&
		!install_protected_partition_name_matches("userdata",8)&&
		!install_protected_partition_name_matches("test_a",6),
		"shared partition-name policy is length safe and canonical");
	check(!install_protected_partition_type_matches(boot_type)&&
		install_protected_partition_install_type_matches(boot_type)&&
		!install_protected_partition_type_matches(safe_type)&&
		!install_protected_partition_install_type_matches(safe_type),
		"shared GPT type tables separate firmware from install targets");
	check(install_protected_partition_classify("persist",7,safe_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_protected_partition_classify("rpmb_a",6,safe_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_protected_partition_classify("FSG_B",5,safe_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_protected_partition_classify("boot_a",6,boot_type)==
		INSTALL_PARTITION_INSTALL_TARGET&&
		install_protected_partition_classify("userdata",8,safe_type)==
		INSTALL_PARTITION_NORMAL,
		"kernel and user space share the three policy classes");
	check(install_protected_partition_classify("boot_a",6,firmware_type)==
		INSTALL_PARTITION_ALWAYS_DENY&&
		install_protected_partition_classify("userdata",8,boot_type)==
		INSTALL_PARTITION_INSTALL_TARGET,
		"always-deny GUIDs outrank install-target names in the kernel");
}

static void write_phase(void){
	gendisk*a=partition("ufs-a"),*b=partition("ufs-b"),*c=partition("ufs-c");
	gendisk*ro=partition("ufs-ro"),*err=partition("ufs-err");
	uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE];
	file*fo=NULL;
	int r;
	check(a&&b&&c&&ro&&err,"discover every UFS and GPT test partition");
	test_shared_protected_policy();
	check(a&&b&&a->parent==b->parent&&c&&a->parent!=c->parent,
		"discover partitions on multiple UFS logical units");
	if(ro)check(blk_disk_read_only(ro),"report the read-only UFS logical unit");
	if(ro){
		errno=0,fo=open_partition("ufs-ro",true);
		check(!fo&&errno==EROFS,"refuse writes to the read-only UFS partition");
		if(fo)file_unref(fo);
	}
	if(err&&(fo=open_partition("ufs-err",true))){
		uint8_t block[BLOCK_SECTOR_SIZE]={0};
		r=file_pwrite(fo,0,block,sizeof(block));
		if(!r)r=file_sync(fo);
		check(r==EIO,"propagate an injected UFS write error");
		file_unref(fo);
	}else check(false,"open the error-injection UFS partition");
	if((fo=open_partition("ufs-a",true))){
		r=write_region(fo,0,LARGE_BYTES,0x4753463132333435ULL,expected);
		check(r==0,"write and hash a large image to a UFS partition");
		check(r==0&&verify_region(fo,0,LARGE_BYTES,expected)==0,
			"read back the large UFS partition image by SHA-256");
		r=write_region(fo,UNALIGNED_OFFSET,UNALIGNED_BYTES,0x8877665544332211ULL,expected);
		check(r==0,"write an unaligned image shorter than a filesystem block");
		check(r==0&&verify_region(fo,UNALIGNED_OFFSET,UNALIGNED_BYTES,
			expected)==0,
			"read back the unaligned short UFS partition image");
		if(a){
			uint8_t block[BLOCK_SECTOR_SIZE]={0};
			uint64_t end=a->capacity*BLOCK_SECTOR_SIZE;
			r=file_pwrite(fo,(off_t)(end-BLOCK_SECTOR_SIZE),block,sizeof(block)*2U);
			check(r==EIO,"reject a write crossing the partition boundary");
		}
		file_unref(fo);
	}else check(false,"open the writable UFS partition");
	write_concurrent_partitions(b,c);
	if(a)blk_disk_put(a);
	if(b)blk_disk_put(b);
	if(c)blk_disk_put(c);
	if(ro)blk_disk_put(ro);
	if(err)blk_disk_put(err);
}

static void verify_phase(void){
	gendisk*a=partition("ufs-a"),*b=partition("ufs-b"),*c=partition("ufs-c");
	uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE];
	file*fo=open_partition("ufs-a",false);
	check(a&&b&&c&&fo,"find the persisted UFS partitions");
	if(fo){
		int r=pattern_digest(LARGE_BYTES,0x4753463132333435ULL,expected);
		check(r==0&&verify_region(fo,0,LARGE_BYTES,expected)==0,
			"large UFS image persists across reboot by SHA-256");
		r=pattern_digest(UNALIGNED_BYTES,0x8877665544332211ULL,expected);
		check(r==0&&verify_region(fo,UNALIGNED_OFFSET,UNALIGNED_BYTES,
			expected)==0,
			"unaligned UFS image persists across reboot by SHA-256");
		file_unref(fo);
	}
	check(b&&c,"find the concurrent UFS partitions after reboot");
	for(unsigned i=0;i<2U;i++){
		const char*label=i?"ufs-c":"ufs-b";
		uint64_t seed=i?0xfedcba9876543210ULL:0x123456789abcdef0ULL;
		int r=pattern_digest(CONCURRENT_BYTES,seed,expected);
		file*part=open_partition(label,false);
		check(r==0&&part&&verify_region(part,0,CONCURRENT_BYTES,expected)==0,
			"concurrent UFS partition image persists across reboot");
		if(part)file_unref(part);
	}
	if(a)blk_disk_put(a);
	if(b)blk_disk_put(b);
	if(c)blk_disk_put(c);
}

static int ufs_write_selftest(void){
	char phase[16];
	if(!cmdline_get_value(phase,sizeof(phase),"ufs_write_phase"))return ENODEV;
	passed=failed=0;
	log_info("=== UFS write self test start: %s ===",phase);
	if(!strcmp(phase,"write"))write_phase();
	else if(!strcmp(phase,"verify"))verify_phase();
	else{
		log_error("unknown ufs_write_phase=%s",phase);
		return EINVAL;
	}
	log_info("=== UFS write self test done: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ufs_write,"ufs-write","UFS partition write self test",
	ufs_write_selftest,SELFTEST_DEFAULT|SELFTEST_ALLOW_ENODEV);
