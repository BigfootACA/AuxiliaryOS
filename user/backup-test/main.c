/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<backup.h>
#include<errno.h>
#include<ipcbus-value.h>
#include<mbedtls/upstream/include/mbedtls/sha256.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static unsigned checks,failures;

static void check(int ok,const char*name){
	checks++;
	if(!ok){
		failures++;
	printf("FAIL backup: %s (%d)\n",name,errno);
	}
}

static void store32(uint8_t*at,uint32_t value){
	for(unsigned index=0;index<4;index++)at[index]=(uint8_t)(value>>(index*8));
}

static uint32_t load32(const uint8_t*at){
	uint32_t value=0;
	for(unsigned index=0;index<4;index++)value|=(uint32_t)at[index]<<(index*8);
	return value;
}

static int wrap_body(const void*body,size_t body_length,void**archive,size_t*length){
	size_t total=AUX_BACKUP_HEADER_SIZE+body_length+AUX_BACKUP_DIGEST_SIZE;
	uint8_t*digest,*output;
	if(body_length>AUX_BACKUP_ARCHIVE_MAX-AUX_BACKUP_HEADER_SIZE-AUX_BACKUP_DIGEST_SIZE||
		total>AUX_BACKUP_ARCHIVE_MAX)return E2BIG;
	if(!(output=malloc(total)))return ENOMEM;
	memcpy(output,AUX_BACKUP_MAGIC,AUX_BACKUP_MAGIC_SIZE);
	store32(output+AUX_BACKUP_MAGIC_SIZE,(uint32_t)body_length);
	memcpy(output+AUX_BACKUP_HEADER_SIZE,body,body_length);
	digest=output+AUX_BACKUP_HEADER_SIZE+body_length;
	if(mbedtls_sha256(output,AUX_BACKUP_HEADER_SIZE+body_length,digest,0)<0){
		free(output);return EIO;
	}
	*archive=output;*length=total;return 0;
}

static int raw_body(ipcbus_writer*writer,void**archive,size_t*length){
	const void*body;
	size_t body_length;
	int result=ipcbus_writer_finish(writer,&body,&body_length);
	if(!result)result=wrap_body(body,body_length,archive,length);
	ipcbus_writer_fini(writer);
	return result;
}

static void rehash(void*archive,size_t length){
	uint8_t*digest=archive;
	uint32_t body_length=load32(digest+AUX_BACKUP_MAGIC_SIZE);
	digest+=(size_t)AUX_BACKUP_HEADER_SIZE+body_length;
	(void)mbedtls_sha256(archive,(size_t)AUX_BACKUP_HEADER_SIZE+body_length,digest,0);
	(void)length;
}

static void expect_error(const void*archive,size_t length,int expected,const char*name){
	aux_backup value={.kind=AUX_BACKUP_KIND_APP};
	int result;
	errno=0;result=aux_backup_decode(archive,length,&value);
	check(result<0&&errno==expected&&value.kind==AUX_BACKUP_KIND_INVALID,name);
	aux_backup_free(&value);
}

static const uint8_t empty_settings_vector[]={
	0x41,0x55,0x58,0x42,0x41,0x43,0x4b,0x31,0x88,0x00,0x00,0x00,
	0x08,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x88,0x00,0x00,0x00,
	0x70,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x6b,0x69,0x6e,0x64,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x00,0x00,0x00,
	0x0d,0x00,0x00,0x00,0x6d,0x69,0x6d,0x65,0x2d,0x64,0x65,0x66,
	0x61,0x75,0x6c,0x74,0x73,0x00,0x00,0x00,0x05,0x00,0x00,0x00,
	0x6f,0x77,0x6e,0x65,0x72,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x03,0x01,0x00,0x00,0xe8,0x03,0x00,0x00,0x07,0x00,0x00,0x00,
	0x65,0x6e,0x74,0x72,0x69,0x65,0x73,0x00,0x00,0x00,0x00,0x00,
	0x07,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x10,0x00,0x00,0x00,
	0x10,0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x38,0x00,0x00,0x00,
	0x50,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x01,0x00,0x00,0x00,0x75,0x64,0x05,0x0d,0x02,0x8b,0xf9,0x03,
	0x30,0x81,0x01,0x11,0xb7,0x45,0x76,0x04,0xbf,0xe2,0x40,0xa1,
	0x5b,0x28,0xf2,0xe5,0x71,0x85,0xfe,0x7a,0xad,0x74,0x7e,0x6e,
};

static const uint8_t app_vector_legacy[] __attribute__((unused))={
	0x41,0x55,0x58,0x42,0x41,0x43,0x4b,0x31,0x55,0x01,0x00,0x00,
	0x08,0x00,0x00,0x00,0x07,0x00,0x00,0x00,0x55,0x01,0x00,0x00,
	0x1d,0x01,0x00,0x00,0x04,0x00,0x00,0x00,0x6b,0x69,0x6e,0x64,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x03,
	0x00,0x00,0x00,0x61,0x70,0x70,0x00,0x00,0x00,0x00,0x05,0x00,
	0x00,0x00,0x6f,0x77,0x6e,0x65,0x72,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x03,0x01,0x00,0x00,0xe8,0x03,0x00,0x00,0x02,0x00,
	0x00,0x00,0x69,0x64,0x00,0x05,0x00,0x00,0x00,0x09,0x00,0x00,
	0x00,0x6e,0x6f,0x74,0x65,0x73,0x2e,0x61,0x70,0x70,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x73,0x69,0x67,0x6e,
	0x65,0x72,0x00,0x00,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x0e,
	0x00,0x00,0x00,0x66,0x69,0x78,0x74,0x75,0x72,0x65,0x2d,0x73,0x69,
	0x67,0x6e,0x65,0x72,0x00,0x04,0x00,0x00,0x00,0x63,0x6f,0x64,0x65,
	0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x01,0x00,0x00,0x07,0x00,0x00,
	0x00,0x0b,0x00,0x00,0x00,0x70,0x61,0x63,0x6b,0x61,0x67,0x65,0x48,
	0x61,0x73,0x68,0x05,0x00,0x00,0x00,0x40,0x00,0x00,0x00,0x30,0x31,
	0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x61,0x62,0x63,0x64,0x65,
	0x66,0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x61,0x62,
	0x63,0x64,0x65,0x66,0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,
	0x39,0x61,0x62,0x63,0x64,0x65,0x66,0x30,0x31,0x32,0x33,0x34,0x35,
	0x36,0x37,0x38,0x39,0x61,0x62,0x63,0x64,0x65,0x66,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x64,0x61,0x74,0x61,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x05,0x00,0x00,
	0x00,0x00,0xff,0x41,0x00,0x7f,0x00,0x00,0x00,0x10,0x00,0x00,0x00,
	0x2e,0x00,0x00,0x00,0x45,0x00,0x00,0x00,0x63,0x00,0x00,0x00,0x89,
	0x00,0x00,0x00,0xa0,0x00,0x00,0x00,0xfe,0x00,0x00,0x00,0x04,0x00,
	0x00,0x00,0x06,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x01,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x03,0x00,0x00,0x00,
	0x13,0xa5,0x6d,0x99,0x71,0xc9,0x32,0x41,0xbe,0x3f,0xa6,0xd4,0x00,
	0xda,0xaa,0xbc,0xd3,0x87,0x00,0x53,0x2b,0xe2,0x39,0xd9,0x9c,0x47,
	0xdb,0x8f,0xd1,0x99,0x46,0x49,
};
static const uint8_t app_vector_digest[]={
	0xfb,0xbd,0x51,0x97,0x9f,0x99,0xc4,0x88,0x1e,0xbb,0x7e,0xdb,
	0x90,0x26,0xbc,0xae,0x61,0xc0,0x46,0xf0,0x82,0xf7,0x91,0x4d,
	0x11,0xa1,0x38,0x9c,0xbd,0x0c,0xee,0x23,
};

static void test_settings_vectors(void){
	aux_backup_settings settings={.owner=1000};
	aux_backup first={.kind=AUX_BACKUP_KIND_MIME_DEFAULTS,.data.settings=settings};
	aux_backup_mime_entry entries[]={{"image/png","viewer"},{"Text/Plain","notes"}};
	aux_backup_mime_entry reversed[]={{"Text/Plain","notes"},{"image/png","viewer"}};
	aux_backup_settings populated={.owner=1000,.entries=entries,.count=2};
	aux_backup_settings populated_reversed={.owner=1000,.entries=reversed,.count=2};
	aux_backup second={.kind=AUX_BACKUP_KIND_MIME_DEFAULTS,.data.settings=populated};
	aux_backup third={.kind=AUX_BACKUP_KIND_MIME_DEFAULTS,.data.settings=populated_reversed};
	void*empty=NULL,*left=NULL,*right=NULL;
	size_t empty_length=0,left_length=0,right_length=0;
	aux_backup decoded={0};
	check(!aux_backup_encode(&first,&empty,&empty_length),"encode empty MIME set");
	check(empty_length==sizeof(empty_settings_vector)&&!memcmp(empty,empty_settings_vector,
		empty_length),"empty MIME fixed vector");
	check(!aux_backup_decode(empty,empty_length,&decoded)&&decoded.kind==
		AUX_BACKUP_KIND_MIME_DEFAULTS&&decoded.data.settings.owner==1000&&
		decoded.data.settings.count==0,"decode empty MIME set");
	aux_backup_free(&decoded);
	check(!aux_backup_encode(&second,&left,&left_length)&&
		!aux_backup_encode(&third,&right,&right_length)&&left_length==right_length&&
		!memcmp(left,right,left_length),"MIME entries have canonical order");
	aux_backup_archive_free(empty,empty_length);
	aux_backup_archive_free(left,left_length);
	aux_backup_archive_free(right,right_length);
}

static void test_app_vectors(void){
	static const uint8_t data[]={0x00,0xff,0x41,0x00,0x7f};
	static const char hash[]="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	aux_backup value={.kind=AUX_BACKUP_KIND_APP,.data.app={
		.owner=1000,.id="notes.app",.signer="fixture-signer",.code=7,
		.package_hash=hash,.data=data,.data_size=sizeof(data),
	}};
	void*archive=NULL,*copy=NULL;
	size_t length=0;
	aux_backup decoded={0};
	check(!aux_backup_encode(&value,&archive,&length),"encode App with binary data");
	uint8_t digest[AUX_BACKUP_DIGEST_SIZE];
	check(archive&&length==396U&&!mbedtls_sha256(archive,length-AUX_BACKUP_DIGEST_SIZE,
		digest,0)&&!memcmp(digest,app_vector_digest,sizeof(digest)),
		"App binary fixed vector");
	if(archive){
		copy=malloc(length);
		check(copy&&(!copy||!(memcpy(copy,archive,length),0)),"copy archive for independent reader");
	}
	check(copy&&(!aux_backup_decode(copy,length,&decoded))&&decoded.kind==AUX_BACKUP_KIND_APP&&
		decoded.data.app.owner==value.data.app.owner&&decoded.data.app.code==7&&
		!strcmp(decoded.data.app.id,value.data.app.id)&&!strcmp(decoded.data.app.signer,value.data.app.signer)&&
		!strcmp(decoded.data.app.package_hash,hash)&&decoded.data.app.data_size==sizeof(data)&&
		!memcmp(decoded.data.app.data,data,sizeof(data)),"independent App reader round trip");
	aux_backup_free(&decoded);free(copy);aux_backup_archive_free(archive,length);
}

static void test_limits(void){
	static const char hash[]="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	uint8_t*data=calloc(AUX_BACKUP_APP_DATA_MAX+1U,1);
	aux_backup app={.kind=AUX_BACKUP_KIND_APP,.data.app={.owner=1,.id="a",.signer="s",
		.code=1,.package_hash=hash,.data=data,.data_size=sizeof(data)}};
	void*archive=NULL;size_t length=0;
	app.data.app.data_size=AUX_BACKUP_APP_DATA_MAX+1U;
	check(data!=NULL,"allocate App limit fixture");
	errno=0;check(aux_backup_encode(&app,&archive,&length)<0&&errno==E2BIG,
		"App data over limit is rejected");
	aux_backup_mime_entry*entries=calloc(AUX_BACKUP_SETTINGS_MAX_ITEMS+1U,sizeof(*entries));
	for(size_t index=0;index<AUX_BACKUP_SETTINGS_MAX_ITEMS+1U;index++)
		entries[index]=(aux_backup_mime_entry){"a/a","a"};
	aux_backup settings={.kind=AUX_BACKUP_KIND_MIME_DEFAULTS,.data.settings={
		.owner=1,.entries=entries,.count=AUX_BACKUP_SETTINGS_MAX_ITEMS+1U,
	}};
	errno=0;check(aux_backup_encode(&settings,&archive,&length)<0&&errno==E2BIG,
		"MIME entry count over limit is rejected");
	entries[1]=(aux_backup_mime_entry){"a/a","b"};
	settings.data.settings.count=2;
	errno=0;check(aux_backup_encode(&settings,&archive,&length)<0&&errno==EINVAL,
		"duplicate MIME is rejected");
	free(entries);free(data);
}

static void test_framing_errors(void){
	static const char hash[]="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	aux_backup value={.kind=AUX_BACKUP_KIND_APP,.data.app={.owner=1,.id="a",.signer="s",
		.code=1,.package_hash=hash}};
	void*archive=NULL,*copy=NULL;size_t length=0;
	check(!aux_backup_encode(&value,&archive,&length),"make framing error fixture");
	if(!archive)return;
	copy=malloc(length+1U);
	check(copy!=NULL,"allocate framing error fixture");
	if(!copy){aux_backup_archive_free(archive,length);return;}
	memcpy(copy,archive,length);
	expect_error(copy,length-1U,EBADMSG,"truncated archive is rejected");
	memcpy(copy,archive,length);((uint8_t*)copy)[AUX_BACKUP_MAGIC_SIZE]=0xff;
	expect_error(copy,length,EBADMSG,"length mismatch is rejected");
	memcpy(copy,archive,length);((uint8_t*)copy)[0]='X';
	expect_error(copy,length,EPROTONOSUPPORT,"unknown magic is rejected");
	memcpy(copy,archive,length);((uint8_t*)copy)[length-1U]^=1U;
	expect_error(copy,length,EBADMSG,"digest mismatch is rejected");
	memcpy(copy,archive,length);rehash(copy,length);
	uint32_t body_length=load32((uint8_t*)copy+AUX_BACKUP_MAGIC_SIZE);
	if(body_length>=16U){
		uint8_t*body=(uint8_t*)copy+AUX_BACKUP_HEADER_SIZE;
		/* The app map contains two four-byte keys: change data into code. */
		for(size_t index=0;index+8U<=body_length;index++)if(
			body[index]==4U&&body[index+1U]==0&&body[index+2U]==0&&body[index+3U]==0&&
			!memcmp(body+index+4U,"data",4U)){
			memcpy(body+index+4U,"code",4U);break;
		}
		rehash(copy,length);
		expect_error(copy,length,EBADMSG,"duplicate map key is rejected");
	}
	memcpy(copy,archive,length);
	((uint8_t*)copy)[length]=0;
	expect_error(copy,length+1U,EBADMSG,"trailing archive bytes are rejected");
	memcpy(copy,archive,length);store32((uint8_t*)copy+AUX_BACKUP_MAGIC_SIZE,UINT32_MAX);
	expect_error(copy,length,EBADMSG,"length addition overflow is rejected");
	memcpy(copy,archive,length);
	body_length=load32((uint8_t*)copy+AUX_BACKUP_MAGIC_SIZE);
	(void)mbedtls_sha256((uint8_t*)copy+AUX_BACKUP_HEADER_SIZE,body_length,
		(uint8_t*)copy+AUX_BACKUP_HEADER_SIZE+body_length,0);
	expect_error(copy,length,EBADMSG,"digest excluding header is rejected");
	free(copy);aux_backup_archive_free(archive,length);
}

static void test_malformed_values(void){
	ipcbus_writer writer;
	void*archive=NULL;size_t length=0;
	ipcbus_writer_init(&writer,NULL,0);
	check(!ipcbus_write_map_begin(&writer)&&!ipcbus_write_key(&writer,"kind")&&
		!ipcbus_write_string(&writer,"unknown")&&!ipcbus_write_map_end(&writer)&&
		!raw_body(&writer,&archive,&length),"make unknown kind fixture");
	if(archive){expect_error(archive,length,EINVAL,"unknown kind is rejected");
		aux_backup_archive_free(archive,length);archive=NULL;}
	ipcbus_writer_init(&writer,NULL,0);
	check(!ipcbus_write_map_begin(&writer)&&!ipcbus_write_key(&writer,"kind")&&
		!ipcbus_write_fd(&writer,0)&&!ipcbus_write_map_end(&writer)&&
		!raw_body(&writer,&archive,&length),"make FD fixture");
	if(archive){expect_error(archive,length,EBADMSG,"FD value is rejected");
		aux_backup_archive_free(archive,length);archive=NULL;}
	ipcbus_writer_init(&writer,NULL,0);
	check(!ipcbus_write_array_begin(&writer)&&!ipcbus_write_array_begin(&writer)&&
		!ipcbus_write_array_begin(&writer)&&!ipcbus_write_array_begin(&writer)&&
		!ipcbus_write_array_begin(&writer)&&!ipcbus_write_null(&writer)&&
		!ipcbus_write_array_end(&writer)&&!ipcbus_write_array_end(&writer)&&
		!ipcbus_write_array_end(&writer)&&!ipcbus_write_array_end(&writer)&&
		!ipcbus_write_array_end(&writer)&&!raw_body(&writer,&archive,&length),
		"make deep value fixture");
	if(archive){expect_error(archive,length,EBADMSG,"excessive depth is rejected");
		aux_backup_archive_free(archive,length);}
}

int main(void){
	test_settings_vectors();
	test_app_vectors();
	test_limits();
	test_framing_errors();
	test_malformed_values();
	printf("backup: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
