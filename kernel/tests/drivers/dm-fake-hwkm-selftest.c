/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-fake-hwkm"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/f2fs.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/storage/virtio-block-test.h>
#include<kernel/tests/selftest.h>

#define FAKE_HWKM_WRAPPED_SIZE 100U
#define FAKE_HWKM_RAW_SIZE 64U
#define FAKE_HWKM_BLOCK_SIZE 4096U
#define FAKE_HWKM_FIXTURE "/fixtures/dm-fake-hwkm"

static bool fake_hwkm_hex(const char*text,uint8_t*out,size_t size){
	if(!text||strlen(text)!=size*2U)return false;
	for(size_t index=0;index<size;index++){
		uint8_t value=0;
		for(unsigned half=0;half<2;half++){
			char c=text[index*2U+half];
			uint8_t digit;
			if(c>='0'&&c<='9')digit=(uint8_t)(c-'0');
			else if(c>='a'&&c<='f')digit=(uint8_t)(c-'a'+10);
			else if(c>='A'&&c<='F')digit=(uint8_t)(c-'A'+10);
			else return false;
			value=(uint8_t)((value<<4U)|digit);
		}
		out[index]=value;
	}
	return true;
}

static bool fake_hwkm_number(const char*text,unsigned*value){
	char*end=NULL;
	unsigned long parsed;
	if(!text||!*text||!value)return false;
	errno=0,parsed=strtoul(text,&end,10);
	if(errno||end==text||*end||parsed>UINT32_MAX)return false;
	*value=(unsigned)parsed;
	return true;
}

typedef struct fake_hwkm_fields{
	char*disk,*key,*wrong_key,*file_key,*raw_key,*file_raw,*scratch,*skip;
}fake_hwkm_fields;

static void fake_hwkm_parse(char*text,fake_hwkm_fields*fields){
	memset(fields,0,sizeof(*fields));
	for(char*line=text;line&&*line;){
		char*next=strchr(line,'\n');
		char*equals;
		if(next)*next++=0;
		if(line[0]!='#'&&(equals=strchr(line,'='))){
			*equals=0;
			char*value=equals+1;
			if(!strcmp(line,"disk"))fields->disk=value;
			else if(!strcmp(line,"key"))fields->key=value;
			else if(!strcmp(line,"wrong_key"))fields->wrong_key=value;
			else if(!strcmp(line,"file_key"))fields->file_key=value;
			else if(!strcmp(line,"raw_key"))fields->raw_key=value;
			else if(!strcmp(line,"file_raw"))fields->file_raw=value;
			else if(!strcmp(line,"scratch_lba"))fields->scratch=value;
			else if(!strcmp(line,"skip_lba"))fields->skip=value;
		}
		line=next;
	}
}

static int fake_hwkm_xts(const uint8_t raw[FAKE_HWKM_RAW_SIZE],const void*input,
	void*output,size_t bytes,uint64_t dun
){
	uint8_t iv[CRYPTO_AES_BLOCK_SIZE]={0};
	crypto_request request={
		.algorithm=CRYPTO_ALGORITHM_AES_XTS,
		.encrypt=true,
		.key=raw,
		.key_length=FAKE_HWKM_RAW_SIZE,
		.iv=iv,
		.iv_length=sizeof(iv),
		.src=input,
		.dst=output,
		.length=bytes,
	};
	for(unsigned index=0;index<sizeof(dun);index++)iv[index]=(uint8_t)(dun>>(index*8U));
	return crypto_submit_provider("software-aes",&request);
}

static int dm_fake_hwkm_selftest(void){
	uint8_t meta_bytes[FAKE_HWKM_WRAPPED_SIZE],wrong_bytes[FAKE_HWKM_WRAPPED_SIZE];
	uint8_t file_bytes[FAKE_HWKM_WRAPPED_SIZE],meta_raw[FAKE_HWKM_RAW_SIZE],file_raw[FAKE_HWKM_RAW_SIZE];
	dm_default_key_params params={.sector_size=4096,.wrapped_key=true,.skip=true};
	uint64_t file_dun[BLK_CRYPTO_DUN_ARRAY_SIZE];
	blk_crypto_key meta,wrong,file_key;
	gendisk*disk=NULL,*backing=NULL,*mapped=NULL,*wrong_mapped=NULL;
	dm_target target={0},wrong_target={0};
	uint8_t*plain=NULL,*cipher=NULL,*expected=NULL,*buffer=NULL;
	file*fixture_file=NULL;
	char*fixture=NULL,*disk_name,*key_text,*wrong_text,*file_text,*raw_text,*file_raw_text;
	char*scratch_text,*skip_text;
	fake_hwkm_fields fields;
	bio_vec vec;
	bio request={0};
	size_t length=0;
	unsigned scratch=0,skip=0,programs=0,duplicates=0,evicts=0;
	bool target_owned=false,wrong_owned=false,enabled=false;
	int r,failed=0;
	#define verify(c,w) do{if(c){passed++;}else{failed++;log_error("FAIL: %s",w);}}while(0)
	unsigned passed=0;
	if((r=file_open(NULL,&fixture_file,FAKE_HWKM_FIXTURE,FILE_READ))!=0){
		log_error("missing test-only fake HWKM fixture");return r;
	}
	r=file_read_all(fixture_file,(void**)&fixture,&length);
	file_close(fixture_file);
	fixture_file=NULL;
	if(r){log_error("cannot read test-only fake HWKM fixture");goto out;}
	fake_hwkm_parse(fixture,&fields);
	disk_name=fields.disk,key_text=fields.key,wrong_text=fields.wrong_key;
	file_text=fields.file_key,raw_text=fields.raw_key,file_raw_text=fields.file_raw;
	scratch_text=fields.scratch,skip_text=fields.skip;
	if(!disk_name||!*disk_name||!key_text||!wrong_text||!file_text||!raw_text||
		!file_raw_text||!scratch_text||!skip_text){
		log_error("incomplete test-only fake HWKM fixture len=%zu disk=%u key=%u wrong=%u file=%u raw=%u file_raw=%u scratch=%u skip=%u",
			length,!!disk_name,!!key_text,!!wrong_text,!!file_text,!!raw_text,!!file_raw_text,
			!!scratch_text,!!skip_text);
		r=EINVAL;goto out;
	}
	if(!fake_hwkm_hex(key_text,meta_bytes,sizeof(meta_bytes))||
		!fake_hwkm_hex(wrong_text,wrong_bytes,sizeof(wrong_bytes))||
		!fake_hwkm_hex(file_text,file_bytes,sizeof(file_bytes))||
		!fake_hwkm_hex(raw_text,meta_raw,sizeof(meta_raw))||
		!fake_hwkm_hex(file_raw_text,file_raw,sizeof(file_raw))||
		!fake_hwkm_number(scratch_text,&scratch)||!fake_hwkm_number(skip_text,&skip)){
		log_error("invalid fake HWKM fixture parameters");r=EINVAL;goto out;
	}
	plain=malloc(FAKE_HWKM_BLOCK_SIZE*3U);
	buffer=malloc(FAKE_HWKM_BLOCK_SIZE);
	if(!plain||!buffer){log_error("allocate fake HWKM buffers");r=ENOMEM;goto out;}
	cipher=plain+FAKE_HWKM_BLOCK_SIZE,expected=cipher+FAKE_HWKM_BLOCK_SIZE;
	for(size_t index=0;index<FAKE_HWKM_BLOCK_SIZE;index++)
		plain[index]=(uint8_t)((index*29U+11U)&0xffU);
	vec=(bio_vec){.data=plain,.len=FAKE_HWKM_BLOCK_SIZE};
	request=(bio){.op=BIO_WRITE,.vecs=&vec,.vec_count=1,.bytes=FAKE_HWKM_BLOCK_SIZE};
	if(blk_crypto_init_key(&meta,meta_bytes,sizeof(meta_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)||
		blk_crypto_init_key(&wrong,wrong_bytes,sizeof(wrong_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
			BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)||
		blk_crypto_init_key(&file_key,file_bytes,sizeof(file_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
			BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){
		log_error("initialize fake HWKM keys");r=EINVAL;goto out;
	}
	if(!(disk=blk_disk_get_by_name(disk_name))){log_error("fake HWKM disk not found");r=ENODEV;goto out;}
	if((r=virtio_blk_test_hwkm_enable(disk))!=0){log_error("enable fake HWKM profile: %s",strerror(r));goto out;}
	enabled=true;
	if(!(backing=blk_disk_get_by_name(disk_name))){r=ENODEV;goto out;}
	if((r=dm_target_default_key(&target,0,disk->capacity,backing,0,&params,&meta))!=0){
		blk_disk_put(backing);backing=NULL;goto out;
	}
	backing=NULL,target_owned=true;
	if((r=dm_create("fake-hwkm-map",NULL,&target,1,false,&mapped))!=0){log_error("create fake HWKM mapping: %s",strerror(r));goto out;}
	target_owned=false;
	r=f2fs_verify_default_key(mapped);
	verify(!r,"verify decrypted F2FS metadata through the wrapped mapping");
	if(r)log_error("F2FS default-key verification errno=%d",r);
	verify(virtio_blk_test_hwkm_stats(disk,&programs,&duplicates,&evicts)&&programs==1&&duplicates==0,
		"program the fake HWKM slot once for the metadata mapping");
	verify(!blk_write(mapped,(sector_t)scratch*8U,plain,FAKE_HWKM_BLOCK_SIZE),
		"write plaintext through the wrapped mapping");
	verify(!blk_read_raw(disk,(sector_t)scratch*8U,cipher,FAKE_HWKM_BLOCK_SIZE),
		"read the virtio ciphertext without a key context");
	verify(!fake_hwkm_xts(meta_raw,plain,expected,FAKE_HWKM_BLOCK_SIZE,scratch)&&
		!memcmp(cipher,expected,FAKE_HWKM_BLOCK_SIZE),
		"virtio disk bytes match the raw-key XTS oracle");
	memzero(file_dun,sizeof(file_dun)),file_dun[0]=skip;
	request.disk=mapped,request.sector=(sector_t)skip*8U;
	verify(!fscrypt_bio_set_ctx(&request,&request,&file_key,file_dun),"attach the wrapped file key");
	verify(!submit_bio_wait(&request),"write skipped file data with its own wrapped key");
	bio_crypt_free_ctx(&request);
	verify(!blk_read_raw(disk,(sector_t)skip*8U,cipher,FAKE_HWKM_BLOCK_SIZE),
		"read skipped file ciphertext without a key context");
	verify(!fake_hwkm_xts(file_raw,plain,expected,FAKE_HWKM_BLOCK_SIZE,skip)&&
		!memcmp(cipher,expected,FAKE_HWKM_BLOCK_SIZE),
		"skipped data uses the file key instead of the default key");
	verify(!dm_remove(mapped),"remove the wrapped metadata mapping");mapped=NULL;
	if(!(backing=blk_disk_get_by_name(disk_name))){r=ENODEV;goto out;}
	if((r=dm_target_default_key(&wrong_target,0,disk->capacity,backing,0,&params,&wrong))!=0){
		blk_disk_put(backing);backing=NULL;goto out;
	}
	backing=NULL,wrong_owned=true;
	if((r=dm_create("fake-hwkm-wrong-map",NULL,&wrong_target,1,false,&wrong_mapped))!=0){
		log_error("create wrong-key mapping: %s",strerror(r));goto out;
	}
	wrong_owned=false;
	verify(!blk_read(wrong_mapped,0,buffer,FAKE_HWKM_BLOCK_SIZE),
		"wrong wrapped key still completes I/O without an I/O error");
	verify(f2fs_verify_default_key(wrong_mapped)==EKEYREJECTED&&
		memcmp(buffer,plain,FAKE_HWKM_BLOCK_SIZE),
		"wrong wrapped key fails metadata verification as shrink.key_verify");
	verify(!dm_remove(wrong_mapped),"remove the wrong-key mapping");wrong_mapped=NULL;
	log_info("FAKE_HWKM_CIPHERTEXT scratch_lba=%u skip_lba=%u",scratch,skip);
out:
	if(fixture_file)file_close(fixture_file);
	if(request.crypt_ctx)bio_crypt_free_ctx(&request);
	if(wrong_mapped)dm_remove(wrong_mapped);
	if(mapped)dm_remove(mapped);
	if(wrong_owned)dm_target_destroy(&wrong_target);
	if(target_owned)dm_target_destroy(&target);
	if(backing)blk_disk_put(backing);
	if(enabled&&virtio_blk_test_hwkm_disable(disk)!=0)log_warn("disable fake HWKM profile failed");
	if(disk)blk_disk_put(disk);
	free(plain);free(buffer);
	if(fixture){explicit_bzero(fixture,length);free(fixture);}
	explicit_bzero(meta_bytes,sizeof(meta_bytes));explicit_bzero(wrong_bytes,sizeof(wrong_bytes));
	explicit_bzero(file_bytes,sizeof(file_bytes));explicit_bzero(meta_raw,sizeof(meta_raw));
	explicit_bzero(file_raw,sizeof(file_raw));explicit_bzero(&meta,sizeof(meta));
	explicit_bzero(&wrong,sizeof(wrong));explicit_bzero(&file_key,sizeof(file_key));
	log_info("dm fake HWKM self test: %u passed, %u failed",passed,(unsigned)failed);
	#undef verify
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(dm_fake_hwkm,"dm-fake-hwkm",
	"Wrapped default-key virtio data path",dm_fake_hwkm_selftest,SELFTEST_EXPLICIT);
