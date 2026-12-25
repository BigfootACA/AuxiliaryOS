/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "sp-sqlite-test"
#include"../../drivers/soc/firmware/qcom-qtee/sp-crypto.h"
#include"../../drivers/soc/firmware/qcom-qtee/sqlite-ro.h"
#include"../../drivers/soc/firmware/qcom-qtee/ce.h"
#include"../../drivers/soc/firmware/qcom-qtee/gpese.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"qcom-sp-sqlite-fixtures.h"

/*
 * A 512-byte-page SQLite file with the locksettings and keystore2 tables the
 * CE unlock reads: 122 locksettings rows (an interior B-tree page), keyentry
 * rows for a TEE key, another TEE key and a StrongBox key, and a 1500-byte
 * blob that spills into overflow pages.
 */
extern const uint8_t fixture[QCOM_SP_SQLITE_FIXTURE_SIZE]
	__asm__("qcom_sp_sqlite_fixture_bin");

typedef struct fixture_view{
	const uint8_t*data;
	size_t size;
}fixture_view;

static int fixture_read(void*ctx,uint64_t off,void*buf,size_t len){
	const fixture_view*view=ctx;
	if(off>view->size||len>view->size-off)return EIO;
	memcpy(buf,view->data+off,len);
	return 0;
}

#define CHECK(cond,what) do{ \
	if(cond)passed++; \
	else{failed++;log_error("FAIL: %s",what);} \
}while(0)

/* An interior page whose every cell is the one at 508, which names child. */
static void hostile_interior(uint8_t*page,size_t hdr,uint8_t cells,uint8_t child){
	memset(page+hdr,0,512U-hdr);
	page[hdr]=0x05;
	page[hdr+4U]=cells;
	page[hdr+11U]=child;
	for(unsigned i=0;i<cells;i++)page[hdr+12U+i*2U]=0x01,page[hdr+13U+i*2U]=0xfc;
	page[511]=child;
}

/* Three pages: the schema root and a page below it lead to one leaf about 50000 times, each time with 40 rows. */
static void hostile_tree(uint8_t*data){
	/* payload 400, rowid 1; a record of one 397-byte blob */
	static const uint8_t cell[]={0x83,0x10,0x01,0x03,0x86,0x26};
	uint8_t*leaf=data+1024;
	memcpy(data,fixture,100);
	hostile_interior(data,100,198,2);
	hostile_interior(data+512,0,248,3);
	memset(leaf,0,512);
	leaf[0]=0x0d;
	leaf[4]=40;
	for(unsigned i=0;i<40U;i++)leaf[9U+i*2U]=100;
	memcpy(leaf+100,cell,sizeof(cell));
}

static int sqlite_ro_selftest(void){
	static uint8_t blob[2048];
	static uint8_t bad[sizeof(fixture)];
	fixture_view view={fixture,sizeof(fixture)},bad_view={bad,sizeof(bad)};
	sqlite_ro_db db;
	char value[32];
	size_t size=0;
	unsigned passed=0,failed=0;
	bool pattern=true;
	CHECK(sqlite_ro_init(&db,fixture_read,&view,sizeof(fixture))==0&&db.page_size==512U&&
		db.page_count==sizeof(fixture)/512U,"the fixture opens with 512-byte pages");
	CHECK(sqlite_ro_find_locksetting(&db,0,"sp-handle",value,sizeof(value))==0&&
		!strcmp(value,"1234567890abcdef"),"user 0's sp-handle is found past an interior page");
	CHECK(sqlite_ro_find_locksetting(&db,10,"sp-handle",value,sizeof(value))==0&&
		!strcmp(value,"deadbeef"),"the same name for another user is told apart");
	CHECK(sqlite_ro_find_locksetting(&db,0,"no-such-setting",value,sizeof(value))==ENOENT&&!value[0],
		"a missing setting is ENOENT");
	CHECK(sqlite_ro_find_locksetting(&db,0,"sp-handle",value,8)==EMSGSIZE,
		"a value larger than the buffer is refused");
	CHECK(sqlite_ro_find_keystore_blob(&db,0,1000,"synthetic_password_1",blob,sizeof(blob),&size)==0&&
		size==1500U,"a TEE key's blob is read across overflow pages");
	for(size_t i=0;i<1500U&&pattern;i++)pattern=blob[i]==(uint8_t)(i*7U+3U);
	CHECK(pattern,"the overflowed blob matches byte for byte");
	CHECK(sqlite_ro_find_keystore_blob(&db,0,1000,"strongbox_key",blob,sizeof(blob),&size)==ENOTSUP&&!size,
		"a key held by another KeyMint is not read");
	CHECK(sqlite_ro_find_keystore_blob(&db,0,1000,"missing_alias",blob,sizeof(blob),&size)==ENOENT,
		"a missing alias is ENOENT");
	CHECK(sqlite_ro_find_keystore_blob(&db,0,1000,"synthetic_password_1",blob,1000,&size)==EMSGSIZE&&
		!size&&!blob[0]&&!blob[999],"a blob larger than the buffer is refused and the buffer cleared");
	CHECK(sqlite_ro_init(&db,fixture_read,&view,100)==EINVAL,"a file shorter than a page is refused");
	memcpy(bad,fixture,sizeof(bad));
	bad[0]^=0xffU;
	CHECK(sqlite_ro_init(&db,fixture_read,&bad_view,sizeof(bad))==EPROTO,"a bad magic is refused");
	memcpy(bad,fixture,sizeof(bad));
	bad[16]=0x03;bad[17]=0x00;
	CHECK(sqlite_ro_init(&db,fixture_read,&bad_view,sizeof(bad))==EPROTO,"a page size not a power of two is refused");
	CHECK(sqlite_ro_init(&db,fixture_read,&view,SQLITE_RO_MAX_FILE+1U)==EFBIG,"a file past the size limit is refused");
	CHECK(sqlite_ro_init(&db,fixture_read,&view,(SQLITE_RO_MAX_PAGES+1U)*UINT64_C(512))==EFBIG,
		"a file with too many small pages is refused");
	hostile_tree(bad);
	CHECK(sqlite_ro_init(&db,fixture_read,&bad_view,SQLITE_RO_MAX_PAGES*UINT64_C(512))==0&&
		sqlite_ro_find_locksetting(&db,0,"sp-handle",value,sizeof(value))==EFBIG,
		"a small tree that names the same rows over and over is given up");
	log_info("read-only SQLite: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int sp_crypto_test(void){
	/* McGrew-Viega GCM test case 14: AES-256, zero key, IV and plaintext. */
	static const uint8_t key[32]={0};
	static const uint8_t blob[12+16+16]={
		0,0,0,0,0,0,0,0,0,0,0,0,
		0xce,0xa7,0x40,0x3d,0x4d,0x60,0x6b,0x6e,0x07,0x4e,0xc5,0xd3,0xba,0xf3,0x9d,0x18,
		0xd0,0xd1,0xc8,0xa7,0x99,0x99,0x6b,0xf0,0x26,0x5b,0x98,0xb5,0xd4,0x8a,0xb9,0x19,
	};
	static const uint8_t zero[16]={0};
	uint8_t out[16],tampered[sizeof(blob)],spblob[2+sizeof(blob)];
	const uint8_t*body=NULL;
	size_t size=0,body_size=0;
	unsigned passed=0,failed=0;
	CHECK(sp_crypto_selftest()==0,"scrypt, personalizedHash and SP800 known answers");
	memset(out,0xff,sizeof(out));
	CHECK(sp_gcm_decrypt(key,sizeof(key),blob,sizeof(blob),out,sizeof(out),&size)==0&&
		size==16U&&!memcmp(out,zero,16),"AES-256-GCM known answer decrypts");
	memcpy(tampered,blob,sizeof(blob));
	tampered[sizeof(tampered)-1]^=1U;
	CHECK(sp_gcm_decrypt(key,sizeof(key),tampered,sizeof(tampered),out,sizeof(out),&size)==EBADMSG,
		"a changed tag is EBADMSG");
	CHECK(sp_gcm_decrypt(key,16,blob,sizeof(blob),out,sizeof(out),&size)==EINVAL,"a 128-bit key is refused");
	CHECK(sp_gcm_decrypt(key,sizeof(key),blob,sizeof(blob),out,8,&size)==EINVAL,"a short output buffer is refused");
	CHECK(sp_gcm_decrypt(key,sizeof(key),blob,27,out,sizeof(out),&size)==EINVAL,"a blob shorter than IV and tag is refused");
	spblob[0]=3;spblob[1]=0;
	memcpy(spblob+2,blob,sizeof(blob));
	CHECK(sp_spblob_v3_body(spblob,sizeof(spblob),&body,&body_size)==0&&body==spblob+2&&
		body_size==sizeof(blob),"a v3 password blob yields its GCM body");
	spblob[0]=2;
	CHECK(sp_spblob_v3_body(spblob,sizeof(spblob),&body,&body_size)==ENOTSUP,"another version is ENOTSUP");
	CHECK(sp_spblob_v3_body(spblob,29,&body,&body_size)==EINVAL,"a truncated blob is refused");
	log_info("synthetic password crypto: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

/*
 * keystore2 with one alias in three places: Domain.SELINUX (2) namespace
 * 103, where AOSP keeps SP protector keys (fill 0xa1); Domain.GRANT (1) 103
 * (fill 0xb2); and the app domain 0 namespace 1000 (fill 0xc3). Each blob is
 * 64 bytes of its fill byte. Made with Python's sqlite3, 512-byte pages.
 */
extern const uint8_t keystore_fixture[QCOM_SP_SQLITE_KEYSTORE_SIZE]
	__asm__("qcom_sp_sqlite_keystore_bin");

static int spblob_write(file*dir,const char*name,uint8_t value,size_t size){
	uint8_t*data=malloc(size);
	file*f=NULL;
	int r;
	if(!data)return ENOMEM;
	memset(data,value,size);
	r=file_create(dir,&f,name,FILE_RW,0600);
	if(!r)r=file_pwrite(f,0,data,size);
	if(f)file_unref(f);
	free(data);
	return r;
}

static int(*spblob_real_open)(file*parent,file**out,const char*name,file_flag flag);

/* Protector 8 has a .weaver on a bad sector, protector 9 a .pwd nobody may look up. */
static int spblob_fault_open(file*parent,file**out,const char*name,file_flag flag){
	if(!strcmp(name,"0000000000000008.weaver"))return EIO;
	if(!strcmp(name,"0000000000000009.pwd"))return EACCES;
	return spblob_real_open(parent,out,name,flag);
}

/* The protector files of a user without a screen lock, and of users with one. */
static void unlocked_secret_selftest(unsigned*passes,unsigned*failures){
	/* SHA-512("secdiscardable-transform" padded to 128 bytes, then 16384 bytes of 0x5a). */
	static const uint8_t expected[SP_SHA512_SIZE]={
		0x64,0x33,0x53,0x95,0x62,0xd0,0x41,0x53,0x6f,0xf4,0x08,0x9d,0x85,0x2f,0xb0,0x8f,
		0x94,0x6c,0x80,0x8d,0xd0,0x75,0x34,0x6c,0xab,0xdc,0xea,0xd6,0x57,0xf1,0x33,0x0f,
		0xfa,0x50,0x65,0xe6,0x6c,0x52,0xc4,0x53,0x05,0xb9,0x73,0x65,0xff,0xbd,0x3b,0xb4,
		0xdb,0x17,0x70,0x50,0x00,0x44,0x58,0x0a,0xe1,0x5a,0xf0,0x2f,0x91,0xe0,0x36,0x0e,
	};
	static const char*const steps[]={"system_de","0","spblob"};
	static fs_driver faulty;
	uint8_t token[SP_PASSWORD_TOKEN_SIZE],secret[SP_SHA512_SIZE];
	unsigned passed=0,failed=0;
	filesystem*fs=filesystem_new();
	file*root=file_new(),*dir=NULL,*next;
	bool zero=true;
	int r=ENOMEM;
	if(fs&&root){
		fs->drv=fs_driver_lookup("tmpfs");
		fs->anonymous=true;
		root->fs=fs;
		root->type=FILE_FOLDER;
		root->flags=FILE_RW;
		r=fs->drv?fs->drv->fs_mount(fs,root):ENODEV;
	}
	CHECK(!r,"open a memory filesystem for the protector files");
	if(r)goto out;
	dir=file_ref(root);
	for(size_t i=0;!r&&i<ARRAY_SIZE(steps);i++){
		next=NULL;
		if((r=file_mkdir(dir,&next,steps[i],0700)))break;
		file_unref(dir);
		dir=next;
	}
	/* 1: no lock, 2: its .secdis is short, 3: a PIN, 4: a Weaver slot alone, 5: nothing at all. */
	if(!r)r=spblob_write(dir,"0000000000000001.secdis",0x5a,QCOM_CE_SECDISCARDABLE_SIZE);
	if(!r)r=spblob_write(dir,"0000000000000002.secdis",0x5a,QCOM_CE_SECDISCARDABLE_SIZE-1U);
	if(!r)r=spblob_write(dir,"0000000000000003.secdis",0x5a,QCOM_CE_SECDISCARDABLE_SIZE);
	if(!r)r=spblob_write(dir,"0000000000000003.pwd",0,32);
	if(!r)r=spblob_write(dir,"0000000000000004.secdis",0x5a,QCOM_CE_SECDISCARDABLE_SIZE);
	if(!r)r=spblob_write(dir,"0000000000000004.weaver",0,5);
	/* 6: .pwd is a folder, 7: .secdis is one, 8 and 9: a lookup that fails. */
	for(size_t i=0;!r&&i<3;i++){
		static const char*const good[]={"0000000000000006.secdis","0000000000000008.secdis","0000000000000009.secdis"};
		r=spblob_write(dir,good[i],0x5a,QCOM_CE_SECDISCARDABLE_SIZE);
	}
	for(size_t i=0;!r&&i<2;i++){
		static const char*const folders[]={"0000000000000006.pwd","0000000000000007.secdis"};
		next=NULL;
		r=file_mkdir(dir,&next,folders[i],0700);
		file_unref(next);
	}
	CHECK(!r,"write the protector files");
	if(r)goto out;
	fs_driver*real=fs->drv;
	faulty=*real;
	spblob_real_open=real->fs_open;
	faulty.fs_open=spblob_fault_open;
	fs->drv=&faulty;
	CHECK(!qcom_ce_unlocked_secret(root,1,token,secret)&&!memcmp(token,"default-password",16)&&
		!memcmp(secret,expected,sizeof(expected)),"without a screen lock the token is default-password and .secdis the secret");
	for(size_t i=16;i<sizeof(token);i++)if(token[i])zero=false;
	CHECK(zero,"default-password is padded with zeros");
	for(uint64_t handle=2;handle<=9;handle++){
		static const int errors[]={EPROTO,EACCES,EACCES,ENOENT,EACCES,EINVAL,EIO,EACCES};
		static const char*const what[]={"a short .secdis is refused","a user with a PIN is not taken for one without",
			"nor is one with a Weaver slot","a protector without files is refused","a .pwd that is no file still counts",
			"a .secdis that is no file is refused","an unreadable .weaver is not an absent one",
			"nor is a .pwd that may not be looked up"};
		memset(token,0xa5,sizeof(token));
		memset(secret,0xa5,sizeof(secret));
		r=qcom_ce_unlocked_secret(root,handle,token,secret);
		zero=true;
		for(size_t i=0;i<sizeof(token);i++)if(token[i])zero=false;
		for(size_t i=0;i<sizeof(secret);i++)if(secret[i])zero=false;
		CHECK(r==errors[handle-2U]&&zero,what[handle-2U]);
	}
	fs->drv=real;
out:
	if(fs&&(!root||!root->fs))filesystem_unref(fs);
	file_unref(dir);
	file_unref(root);
	*passes+=passed;
	*failures+=failed;
}

/* The CE unlock's own parsing, with the inputs AOSP writes and with malformed ones. */
static int ce_input_selftest(void){
	static uint8_t blob[128];
	fixture_view view={keystore_fixture,sizeof(keystore_fixture)};
	sqlite_ro_db db;
	char alias[64];
	uint8_t pwd[32],salt[16],ln=0,lr=0,lp=0,value[QCOM_WEAVER_VALUE_SIZE],reply[24];
	uint8_t reqhdr[20],rsphdr[24],out[64];
	qcom_qtee_arg args[QCOM_GP_OPENSESSION_ARGS];
	int64_t domain=-1,ns=-1;
	size_t size=0,salt_len=0;
	uint32_t slot=99;
	unsigned passed=0,failed=0;
	bool empty=true;

	memset(out,0xa5,sizeof(out));
	CHECK(qcom_keymint_ce_weaver_unlock(NULL,0,NULL,NULL,out)==EINVAL&&!out[0]&&!out[31]&&out[32]==0xa5U,
		"a refused unlock leaves nothing old in the disk key");
	/* Keystore2 domain and alias, as SyntheticPasswordManager writes them. */
	qcom_ce_protector_keystore(&domain,&ns);
	CHECK(domain==2&&ns==103,"protector keys are looked up in Domain.SELINUX (2), namespace 103");
	CHECK(sqlite_ro_init(&db,fixture_read,&view,sizeof(keystore_fixture))==0&&
		sqlite_ro_find_keystore_blob(&db,domain,ns,"synthetic_password_1",blob,sizeof(blob),&size)==0&&
		size==64U&&blob[0]==0xa1U&&blob[63]==0xa1U,"that lookup finds the SELINUX row, not the GRANT or app one");
	CHECK(!qcom_ce_protector_alias(1,alias,sizeof(alias))&&!strcmp(alias,"synthetic_password_1"),
		"a small protector id is not zero-padded");
	CHECK(!qcom_ce_protector_alias(UINT64_C(0x0123456789abcdef),alias,sizeof(alias))&&
		!strcmp(alias,"synthetic_password_123456789abcdef"),"nor is one whose top nibble is zero");
	CHECK(qcom_ce_protector_alias(1,alias,8)==ENOSPC,"an alias that does not fit is refused");

	/* .pwd: cred_type, logN, logR, logP, salt_len(BE), salt. */
	memset(pwd,0,sizeof(pwd));
	pwd[4]=11;pwd[5]=3;pwd[6]=1;pwd[10]=4;memset(pwd+11,0x5a,4);
	CHECK(!qcom_ce_parse_pwd(pwd,15,&ln,&lr,&lp,salt,sizeof(salt),&salt_len)&&ln==11&&lr==3&&lp==1&&
		salt_len==4&&salt[3]==0x5a,"AOSP's scrypt parameters (11, 3, 1) and the salt are read");
	pwd[4]=9;
	CHECK(!qcom_ce_parse_pwd(pwd,15,&ln,&lr,&lp,salt,sizeof(salt),&salt_len)&&ln==9,"so are the later (9, 3, 1)");
	pwd[4]=19;pwd[5]=0;pwd[6]=15;
	CHECK(qcom_ce_parse_pwd(pwd,15,&ln,&lr,&lp,salt,sizeof(salt),&salt_len)==EPROTO,
		"parameters AOSP never writes (19, 0, 15) are refused before any scrypt");
	pwd[4]=11;pwd[5]=3;pwd[6]=1;pwd[10]=0;
	CHECK(qcom_ce_parse_pwd(pwd,15,&ln,&lr,&lp,salt,sizeof(salt),&salt_len)==EPROTO,"an empty salt is refused");
	pwd[10]=9;
	CHECK(qcom_ce_parse_pwd(pwd,15,&ln,&lr,&lp,salt,sizeof(salt),&salt_len)==EPROTO,"a salt past the file is refused");
	CHECK(qcom_ce_parse_pwd(pwd,10,&ln,&lr,&lp,salt,sizeof(salt),&salt_len)==EPROTO,"a truncated file is refused");
	/* 8 MiB of B and 512 KiB of V fit the memory cap; only the work cap stops this. */
	CHECK(sp_scrypt((const uint8_t*)"1",1,salt,4,11,1,15,out,sizeof(out))==EINVAL,
		"scrypt itself refuses work beyond AOSP's largest parameters");
	CHECK(!sp_scrypt((const uint8_t*)"1",1,salt,4,11,3,1,out,sizeof(out)),"and runs AOSP's largest ones");

	/* .weaver: version 1, slot BE, five bytes. */
	const uint8_t weaver_ok[5]={1,0,0,0,3},weaver_v2[5]={2,0,0,0,3},weaver_slot[5]={1,0,0,0,QCOM_WEAVER_SLOTS};
	const uint8_t weaver_long[6]={1,0,0,0,3,0};
	CHECK(!qcom_ce_parse_weaver(weaver_ok,5,&slot)&&slot==3,"a version 1 slot file names its slot");
	CHECK(qcom_ce_parse_weaver(weaver_v2,5,&slot)==EPROTO,"another version is refused");
	CHECK(qcom_ce_parse_weaver(weaver_slot,5,&slot)==EPROTO,"a slot the Weaver does not have is refused");
	CHECK(qcom_ce_parse_weaver(weaver_long,6,&slot)==EPROTO&&qcom_ce_parse_weaver(weaver_ok,4,&slot)==EPROTO,
		"a slot file that is not exactly five bytes is refused");

	unlocked_secret_selftest(&passed,&failed);

	/* Weaver Read reply: result, then exactly 16 value bytes. */
	memset(reply,0,sizeof(reply));
	for(unsigned i=0;i<16;i++)reply[1+i]=(uint8_t)(0x40+i);
	CHECK(!qcom_gpese_weaver_parse(reply,17,value)&&value[0]==0x40&&value[15]==0x4f,"a 17-byte reply gives its 16-byte value");
	CHECK(qcom_gpese_weaver_parse(reply,16,value)==EPROTO&&qcom_gpese_weaver_parse(reply,18,value)==EPROTO&&
		qcom_gpese_weaver_parse(reply,2,value)==EPROTO,"a value of any other length is refused");
	reply[0]=1;
	CHECK(qcom_gpese_weaver_parse(reply,17,value)==EACCES,"a nonzero result is a refusal, not a value");

	/* OpenSession: ib6 ob5 io5 oo1, every input object slot empty. */
	memset(args,0xa5,sizeof(args));
	qcom_gpese_open_session_args(args,reqhdr,sizeof(reqhdr),rsphdr,sizeof(rsphdr));
	CHECK(args[0].data==reqhdr&&args[0].size==sizeof(reqhdr)&&args[1].size==16U&&args[1].data&&
		args[6].data==rsphdr&&args[6].size==sizeof(rsphdr)&&qcom_qtee_read32(reqhdr+4)==1U,
		"OpenSession sends its header, the TA's UUID and LOGIN_USER, and takes the response header");
	for(unsigned i=2;i<QCOM_GP_OPENSESSION_ARGS;i++)
		if(i!=6&&(args[i].data||args[i].size||args[i].object))empty=false;
	CHECK(empty,"every other argument, the five input objects and the session out included, starts empty");
	log_info("CE unlock inputs: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_ce_inputs,"qcom-ce-inputs","Android CE unlock inputs as AOSP writes them",
	ce_input_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_sqlite_ro,"qcom-sqlite-ro","Read-only SQLite reader for Android credentials",sqlite_ro_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_sp_crypto,"qcom-sp-crypto","Android synthetic password cryptography",sp_crypto_test,SELFTEST_DEFAULT);
