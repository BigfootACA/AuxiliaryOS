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

static int raw_app_archive(
	int64_t owner,const char*id,const char*signer,int64_t code,const char*hash,
	const void*data,size_t data_size,void**archive,size_t*length){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	result=ipcbus_write_map_begin(&writer);
	if(!result)result=ipcbus_write_key(&writer,"kind");
	if(!result)result=ipcbus_write_string(&writer,"app");
	if(!result)result=ipcbus_write_key(&writer,"owner");
	if(!result)result=ipcbus_write_int(&writer,owner);
	if(!result)result=ipcbus_write_key(&writer,"id");
	if(!result)result=ipcbus_write_string(&writer,id);
	if(!result)result=ipcbus_write_key(&writer,"signer");
	if(!result)result=ipcbus_write_string(&writer,signer);
	if(!result)result=ipcbus_write_key(&writer,"code");
	if(!result)result=ipcbus_write_int(&writer,code);
	if(!result)result=ipcbus_write_key(&writer,"packageHash");
	if(!result)result=ipcbus_write_string(&writer,hash);
	if(!result)result=ipcbus_write_key(&writer,"data");
	if(!result)result=ipcbus_write_blob(&writer,data,data_size);
	if(!result)result=ipcbus_write_map_end(&writer);
	if(result){
		ipcbus_writer_fini(&writer);
		return result;
	}
	return raw_body(&writer,archive,length);
}

static int raw_settings_archive(
	int64_t owner,const aux_backup_mime_entry*entries,size_t count,void**archive,size_t*length){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	result=ipcbus_write_map_begin(&writer);
	if(!result)result=ipcbus_write_key(&writer,"kind");
	if(!result)result=ipcbus_write_string(&writer,"mime-defaults");
	if(!result)result=ipcbus_write_key(&writer,"owner");
	if(!result)result=ipcbus_write_int(&writer,owner);
	if(!result)result=ipcbus_write_key(&writer,"entries");
	if(!result)result=ipcbus_write_array_begin(&writer);
	for(size_t index=0;!result&&index<count;index++){
		result=ipcbus_write_map_begin(&writer);
		if(!result)result=ipcbus_write_key(&writer,"mime");
		if(!result)result=ipcbus_write_string(&writer,entries[index].mime);
		if(!result)result=ipcbus_write_key(&writer,"app");
		if(!result)result=ipcbus_write_string(&writer,entries[index].app);
		if(!result)result=ipcbus_write_map_end(&writer);
	}
	if(!result)result=ipcbus_write_array_end(&writer);
	if(!result)result=ipcbus_write_map_end(&writer);
	if(result){
		ipcbus_writer_fini(&writer);
		return result;
	}
	return raw_body(&writer,archive,length);
}

static char* repeated(char value,size_t length){
	char*text=malloc(length+1U);
	if(!text)return NULL;
	memset(text,value,length);text[length]=0;
	return text;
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

static const uint8_t app_vector[]={
	0x41,0x55,0x58,0x42,0x41,0x43,0x4b,0x31,0x60,0x01,0x00,0x00,
	0x08,0x00,0x00,0x00,0x07,0x00,0x00,0x00,0x60,0x01,0x00,0x00,
	0x28,0x01,0x00,0x00,0x04,0x00,0x00,0x00,0x6b,0x69,0x6e,0x64,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x00,0x00,0x00,
	0x03,0x00,0x00,0x00,0x61,0x70,0x70,0x00,0x00,0x00,0x00,0x00,
	0x05,0x00,0x00,0x00,0x6f,0x77,0x6e,0x65,0x72,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x03,0x01,0x00,0x00,0xe8,0x03,0x00,0x00,
	0x02,0x00,0x00,0x00,0x69,0x64,0x00,0x00,0x05,0x00,0x00,0x00,
	0x09,0x00,0x00,0x00,0x6e,0x6f,0x74,0x65,0x73,0x2e,0x61,0x70,
	0x70,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x06,0x00,0x00,0x00,
	0x73,0x69,0x67,0x6e,0x65,0x72,0x00,0x00,0x00,0x00,0x00,0x00,
	0x05,0x00,0x00,0x00,0x0e,0x00,0x00,0x00,0x66,0x69,0x78,0x74,
	0x75,0x72,0x65,0x2d,0x73,0x69,0x67,0x6e,0x65,0x72,0x00,0x00,
	0x04,0x00,0x00,0x00,0x63,0x6f,0x64,0x65,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x03,0x01,0x00,0x00,0x07,0x00,0x00,0x00,
	0x0b,0x00,0x00,0x00,0x70,0x61,0x63,0x6b,0x61,0x67,0x65,0x48,
	0x61,0x73,0x68,0x00,0x05,0x00,0x00,0x00,0x40,0x00,0x00,0x00,
	0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x61,0x62,
	0x63,0x64,0x65,0x66,0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
	0x38,0x39,0x61,0x62,0x63,0x64,0x65,0x66,0x30,0x31,0x32,0x33,
	0x34,0x35,0x36,0x37,0x38,0x39,0x61,0x62,0x63,0x64,0x65,0x66,
	0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x61,0x62,0x63,
	0x64,0x65,0x66,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x04,0x00,0x00,0x00,0x64,0x61,0x74,0x61,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x05,0x00,0x00,0x00,
	0x00,0xff,0x41,0x00,0x7f,0x00,0x00,0x00,0x10,0x00,0x00,0x00,
	0x30,0x00,0x00,0x00,0x48,0x00,0x00,0x00,0x68,0x00,0x00,0x00,
	0x90,0x00,0x00,0x00,0xa8,0x00,0x00,0x00,0x08,0x01,0x00,0x00,
	0x04,0x00,0x00,0x00,0x06,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x05,0x00,0x00,0x00,
	0x03,0x00,0x00,0x00,0xfb,0xbd,0x51,0x97,0x9f,0x99,0xc4,0x88,
	0x1e,0xbb,0x7e,0xdb,0x90,0x26,0xbc,0xae,0x61,0xc0,0x46,0xf0,
	0x82,0xf7,0x91,0x4d,0x11,0xa1,0x38,0x9c,0xbd,0x0c,0xee,0x23,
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
	check(archive&&length==sizeof(app_vector)&&!memcmp(archive,app_vector,
		sizeof(app_vector)),"App fixed vector encode bytes");
	check(!aux_backup_decode(app_vector,sizeof(app_vector),&decoded)&&
		decoded.kind==AUX_BACKUP_KIND_APP,"App fixed vector decode");
	{
		void*fixed_again=NULL;
		size_t fixed_again_length=0;
		check(decoded.kind==AUX_BACKUP_KIND_APP&&
			!aux_backup_encode(&decoded,&fixed_again,&fixed_again_length)&&
			fixed_again_length==sizeof(app_vector)&&
			!memcmp(fixed_again,app_vector,sizeof(app_vector)),
			"App fixed vector re-encode bytes");
		aux_backup_archive_free(fixed_again,fixed_again_length);
	}
	aux_backup_free(&decoded);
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

static void test_app_policy(void){
	static const char hash[]="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	static const uint8_t byte=0x5a;
	aux_backup value={.kind=AUX_BACKUP_KIND_APP,.data.app={
		.owner=1,.id="a",.signer="s",.code=1,.package_hash=hash,.data=&byte,.data_size=1,
	}};
	void*archive=NULL;
	size_t length=0;
	char*text;
	aux_backup decoded={0};
	uint8_t*data=malloc(AUX_BACKUP_APP_DATA_MAX);
	check(data!=NULL,"allocate exact App data fixture");
	if(data){
		for(size_t index=0;index<AUX_BACKUP_APP_DATA_MAX;index++)data[index]=(uint8_t)index;
		value.data.app.data=data;value.data.app.data_size=AUX_BACKUP_APP_DATA_MAX;
		errno=0;
		check(!aux_backup_encode(&value,&archive,&length),"App exact data limit encodes");
		if(archive){
			errno=0;
			check(!aux_backup_decode(archive,length,&decoded)&&
				decoded.data.app.data_size==AUX_BACKUP_APP_DATA_MAX&&
				!memcmp(decoded.data.app.data,data,AUX_BACKUP_APP_DATA_MAX),
				"App exact data limit round trips");
			aux_backup_free(&decoded);
			aux_backup_archive_free(archive,length);archive=NULL;
		}
		free(data);
	}
	value.data.app.data=&byte;value.data.app.data_size=1;
	value.data.app.signer="";
	errno=0;
	check(aux_backup_encode(&value,&archive,&length)<0&&errno==EINVAL,
		"empty signer is rejected");
	{
		char invalid_signer[]={(char)0xc0,(char)0x80,0};
		value.data.app.signer=invalid_signer;errno=0;
		check(aux_backup_encode(&value,&archive,&length)<0&&errno==EINVAL,
			"non UTF-8 signer is rejected");
	}
	value.data.app.signer="s";
	text=repeated('s',AUX_BACKUP_SIGNER_MAX+1U);
	check(text!=NULL,"allocate signer limit fixture");
	if(text){
		value.data.app.signer=text;errno=0;
		check(aux_backup_encode(&value,&archive,&length)<0&&errno==E2BIG,
			"signer over limit is E2BIG");
		free(text);
		value.data.app.signer="s";
	}
	text=repeated('a',AUX_BACKUP_APP_ID_MAX+1U);
	check(text!=NULL,"allocate App ID limit fixture");
	if(text){
		value.data.app.id=text;errno=0;
		check(aux_backup_encode(&value,&archive,&length)<0&&errno==E2BIG,
			"App ID over limit is E2BIG");
		free(text);
	}
	value.data.app.id="a";
	value.data.app.owner=AUX_BACKUP_OWNER_MAX;
	value.data.app.code=AUX_BACKUP_CODE_MAX;
	errno=0;
	check(!aux_backup_encode(&value,&archive,&length),"owner and code maximum encode");
	if(archive){
		errno=0;
		check(!aux_backup_decode(archive,length,&decoded)&&
			decoded.data.app.owner==AUX_BACKUP_OWNER_MAX&&
			decoded.data.app.code==AUX_BACKUP_CODE_MAX,
			"owner and code maximum decode");
		aux_backup_free(&decoded);aux_backup_archive_free(archive,length);archive=NULL;
	}
	value.data.app.owner=(int64_t)AUX_BACKUP_OWNER_MAX+1;errno=0;
	check(aux_backup_encode(&value,&archive,&length)<0&&errno==EINVAL,
		"owner over maximum is rejected");
	value.data.app.owner=0;value.data.app.code=(int64_t)AUX_BACKUP_CODE_MAX+1;errno=0;
	check(aux_backup_encode(&value,&archive,&length)<0&&errno==EINVAL,
		"code over maximum is rejected");
	value.data.app.owner=-1;value.data.app.code=1;errno=0;
	check(aux_backup_encode(&value,&archive,&length)<0&&errno==EINVAL,
		"negative owner is rejected");
	value.data.app.owner=1;value.data.app.code=-1;errno=0;
	check(aux_backup_encode(&value,&archive,&length)<0&&errno==EINVAL,
		"negative code is rejected");
	{
		uint8_t*large=calloc(AUX_BACKUP_ARCHIVE_MAX+1U,1);
		check(large!=NULL,"allocate archive over-limit fixture");
		if(large){
			expect_error(large,AUX_BACKUP_ARCHIVE_MAX+1U,E2BIG,
				"archive over limit is E2BIG");
			free(large);
		}
	}
}

static void test_decode_policy(void){
	static const char hash[]="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	static const uint8_t byte=0x2a;
	void*archive=NULL;
	size_t length=0;
	char*text;
	aux_backup_mime_entry entries[2]={{"a/a","a"},{"b/b","b"}};
	int result;
	text=repeated('s',AUX_BACKUP_SIGNER_MAX+1U);
	check(text!=NULL,"allocate decode signer fixture");
	if(text){
		result=raw_app_archive(1,"a",text,1,hash,&byte,1,&archive,&length);
		check(!result,"make decode signer fixture");
		if(!result){
			expect_error(archive,length,E2BIG,"decode signer over limit is E2BIG");
			aux_backup_archive_free(archive,length);archive=NULL;
		}
		free(text);
	}
	text=repeated('a',AUX_BACKUP_APP_ID_MAX+1U);
	check(text!=NULL,"allocate decode App ID fixture");
	if(text){
		result=raw_app_archive(1,text,"s",1,hash,&byte,1,&archive,&length);
		check(!result,"make decode App ID fixture");
		if(!result){
			expect_error(archive,length,E2BIG,"decode App ID over limit is E2BIG");
			aux_backup_archive_free(archive,length);archive=NULL;
		}
		free(text);
	}
	text=repeated('a',AUX_BACKUP_MIME_MAX+1U);
	check(text!=NULL,"allocate decode MIME fixture");
	if(text){
		text[32]='/';
		entries[0].mime=text;
		result=raw_settings_archive(1,entries,1,&archive,&length);
		check(!result,"make decode MIME fixture");
		if(!result){
			expect_error(archive,length,E2BIG,"decode MIME over limit is E2BIG");
			aux_backup_archive_free(archive,length);archive=NULL;
		}
		free(text);
		entries[0].mime="a/a";
	}
	{
		uint8_t*data=calloc(AUX_BACKUP_APP_DATA_MAX+1U,1);
		check(data!=NULL,"allocate decode data fixture");
		if(data){
			result=raw_app_archive(1,"a","s",1,hash,data,AUX_BACKUP_APP_DATA_MAX+1U,
				&archive,&length);
			check(!result,"make decode data fixture");
			if(!result){
				expect_error(archive,length,E2BIG,"decode data over limit is E2BIG");
				aux_backup_archive_free(archive,length);archive=NULL;
			}
			free(data);
		}
	}
	{
		aux_backup_mime_entry*many=calloc(AUX_BACKUP_SETTINGS_MAX_ITEMS+1U,sizeof(*many));
		check(many!=NULL,"allocate decode count fixture");
		if(many){
			static char mimes[AUX_BACKUP_SETTINGS_MAX_ITEMS+1U][8];
			static char apps[AUX_BACKUP_SETTINGS_MAX_ITEMS+1U][8];
			for(size_t index=0;index<AUX_BACKUP_SETTINGS_MAX_ITEMS+1U;index++){
				snprintf(mimes[index],sizeof(mimes[index]),"x/%03u",(unsigned)index);
				snprintf(apps[index],sizeof(apps[index]),"a%03u",(unsigned)index);
				many[index]=(aux_backup_mime_entry){mimes[index],apps[index]};
			}
			result=raw_settings_archive(1,many,AUX_BACKUP_SETTINGS_MAX_ITEMS+1U,&archive,&length);
			check(!result,"make decode count fixture");
			if(!result){
				expect_error(archive,length,E2BIG,"decode count over limit is E2BIG");
				aux_backup_archive_free(archive,length);archive=NULL;
			}
			free(many);
		}
	}
	result=raw_settings_archive(1,entries,2,&archive,&length);
	check(!result,"make unsorted settings fixture");
	if(!result){
		/* Reverse the two entries in the input order while keeping the digest valid. */
		aux_backup_archive_free(archive,length);archive=NULL;
		aux_backup_mime_entry reversed[2]={{"b/b","b"},{"a/a","a"}};
		result=raw_settings_archive(1,reversed,2,&archive,&length);
		check(!result,"make reversed settings fixture");
		if(!result){
			expect_error(archive,length,EINVAL,"decode unsorted MIME is rejected");
			aux_backup_archive_free(archive,length);archive=NULL;
		}
	}
	result=raw_settings_archive(1,entries,2,&archive,&length);
	check(!result,"make duplicate settings fixture");
	if(!result){
		/* The folded MIME comparison rejects the duplicate before any output is published. */
		aux_backup_archive_free(archive,length);archive=NULL;
		aux_backup_mime_entry duplicate[2]={{"a/a","a"},{"a/a","b"}};
		result=raw_settings_archive(1,duplicate,2,&archive,&length);
		check(!result,"make duplicate MIME fixture");
		if(!result){
			expect_error(archive,length,EINVAL,"decode duplicate MIME is rejected");
			aux_backup_archive_free(archive,length);archive=NULL;
		}
	}
	result=raw_app_archive(1,"a","",1,hash,&byte,1,&archive,&length);
	check(!result,"make empty signer decode fixture");
	if(!result){
		expect_error(archive,length,EINVAL,"decode empty signer is rejected");
		aux_backup_archive_free(archive,length);archive=NULL;
	}
	result=raw_app_archive((int64_t)AUX_BACKUP_OWNER_MAX+1,"a","s",1,hash,&byte,1,
		&archive,&length);
	check(!result,"make owner semantic decode fixture");
	if(!result){
		expect_error(archive,length,EINVAL,"decode owner over maximum is rejected");
		aux_backup_archive_free(archive,length);archive=NULL;
	}
	result=raw_app_archive(1,"a","s",(int64_t)AUX_BACKUP_CODE_MAX+1,hash,&byte,1,
		&archive,&length);
	check(!result,"make code semantic decode fixture");
	if(!result){
		expect_error(archive,length,EINVAL,"decode code over maximum is rejected");
		aux_backup_archive_free(archive,length);
	}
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
	expect_error(copy,length,E2BIG,"declared body over limit is E2BIG");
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
	check(!ipcbus_write_map_begin(&writer)&&!ipcbus_write_key(&writer,"kind")&&
		!ipcbus_write_shm(&writer,0,0,1,false)&&!ipcbus_write_map_end(&writer)&&
		!raw_body(&writer,&archive,&length),"make SHM fixture");
	if(archive){expect_error(archive,length,EBADMSG,"SHM value is rejected");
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
	{
		uint8_t*copy=malloc(sizeof(app_vector));
		check(copy!=NULL,"allocate non UTF-8 decode fixture");
		if(copy){
			memcpy(copy,app_vector,sizeof(app_vector));
			for(size_t index=AUX_BACKUP_HEADER_SIZE;index+15U<sizeof(app_vector);index++)
				if(!memcmp(copy+index,"fixture-signer",14U)){
					copy[index]=(uint8_t)0xc0;break;
				}
			rehash(copy,sizeof(app_vector));
			expect_error(copy,sizeof(app_vector),EBADMSG,"decode non UTF-8 signer is rejected");
			free(copy);
		}
	}
	{
		uint8_t*copy=malloc(sizeof(app_vector));
		check(copy!=NULL,"allocate semantic decode fixture");
		if(copy){
			memcpy(copy,app_vector,sizeof(app_vector));
			for(size_t index=AUX_BACKUP_HEADER_SIZE;index+11U<sizeof(app_vector);index++)
				if(copy[index]==5U&&copy[index+1U]==0&&copy[index+2U]==0&&copy[index+3U]==0&&
					copy[index+4U]==3U&&copy[index+5U]==0&&copy[index+6U]==0&&copy[index+7U]==0&&
					!memcmp(copy+index+8U,"app",3U)){
					memcpy(copy+index+8U,"bad",3U);break;
				}
			rehash(copy,sizeof(app_vector));
			expect_error(copy,sizeof(app_vector),EINVAL,
				"rehashed semantic kind error is rejected");
			free(copy);
		}
	}
	ipcbus_writer_init(&writer,NULL,0);
	check(!ipcbus_write_map_begin(&writer)&&!ipcbus_write_key(&writer,"kind")&&
		!ipcbus_write_string(&writer,"mime-defaults")&&!ipcbus_write_key(&writer,"owner")&&
		!ipcbus_write_string(&writer,"wrong-type")&&!ipcbus_write_key(&writer,"entries")&&
		!ipcbus_write_array_begin(&writer)&&!ipcbus_write_array_end(&writer)&&
		!ipcbus_write_map_end(&writer)&&!raw_body(&writer,&archive,&length),
		"make settings output-state fixture");
	if(archive){expect_error(archive,length,EINVAL,"settings failure clears output kind");
		aux_backup_archive_free(archive,length);}
}

int main(void){
	test_settings_vectors();
	test_app_vectors();
	test_limits();
	test_app_policy();
	test_decode_policy();
	test_framing_errors();
	test_malformed_values();
	printf("backup: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
