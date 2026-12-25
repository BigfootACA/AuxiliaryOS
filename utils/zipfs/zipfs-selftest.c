/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<time.h>
#include<zip.h>
#include"zipfs-check.h"
#include"zipfs-limits.h"
#include"zipfs-name.h"
#include"zipfs-time.h"

#define TEST_TIME 1704164646LL

typedef struct buffer{
	uint8_t data[8192];
	size_t size;
}buffer;

typedef struct fixture_entry{
	const char*name;
	const char*data;
	mode_t mode;
	uint16_t method;
	uint16_t flags;
	uint32_t crc_xor;
	uint16_t central_method;
}fixture_entry;

static size_t failed;

static int memory_read(void*context,uint64_t offset,void*buffer,size_t length);

static void check(bool ok,const char*what){
	if(ok)return;
	fprintf(stderr,"FAIL: %s\n",what);
	failed++;
}

static void put16(buffer*b,uint16_t value){
	b->data[b->size++]=(uint8_t)value;
	b->data[b->size++]=(uint8_t)(value>>8);
}

static void put32(buffer*b,uint32_t value){
	for(unsigned shift=0;shift<32;shift+=8)b->data[b->size++]=(uint8_t)(value>>shift);
}

static void set16(buffer*b,size_t offset,uint16_t value){
	b->data[offset]=(uint8_t)value;
	b->data[offset+1]=(uint8_t)(value>>8);
}

static void set32(buffer*b,size_t offset,uint32_t value){
	for(unsigned shift=0;shift<32;shift+=8)b->data[offset+shift/8]=(uint8_t)(value>>shift);
}

static uint32_t crc32(const char*data,size_t length){
	uint32_t crc=0xffffffffU;
	for(size_t at=0;at<length;at++){
		crc^=(uint8_t)data[at];
		for(unsigned bit=0;bit<8;bit++)crc=crc&1?crc>>1^0xedb88320U:crc>>1;
	}
	return ~crc;
}

static size_t local_header(buffer*b,const fixture_entry*entry,uint32_t crc){
	size_t start=b->size,length=strlen(entry->name);
	put32(b,0x04034b50U),put16(b,20),put16(b,entry->flags),put16(b,entry->method);
	put16(b,0x1883),put16(b,0x5822),put32(b,crc^entry->crc_xor);
	put32(b,(uint32_t)strlen(entry->data)),put32(b,(uint32_t)strlen(entry->data));
	put16(b,(uint16_t)length),put16(b,0);
	memcpy(b->data+b->size,entry->name,length),b->size+=length;
	memcpy(b->data+b->size,entry->data,strlen(entry->data)),b->size+=strlen(entry->data);
	return start;
}

static void central_header(buffer*b,const fixture_entry*entry,uint32_t crc,uint32_t offset){
	size_t length=strlen(entry->name);
	put32(b,0x02014b50U),put16(b,(3U<<8)|20U),put16(b,20),put16(b,entry->flags);
	put16(b,entry->central_method),put16(b,0x1883),put16(b,0x5822),put32(b,crc^entry->crc_xor);
	put32(b,(uint32_t)strlen(entry->data)),put32(b,(uint32_t)strlen(entry->data));
	put16(b,(uint16_t)length),put16(b,0),put16(b,0),put16(b,0),put16(b,0);
	put32(b,(uint32_t)entry->mode<<16),put32(b,offset);
	memcpy(b->data+b->size,entry->name,length),b->size+=length;
}

static void build_fixture(buffer*b,const fixture_entry*entries,size_t count){
	uint32_t offsets[8],crcs[8];
	size_t central_start;
	size_t central_size;
	memset(b,0,sizeof(*b));
	for(size_t index=0;index<count;index++){
		crcs[index]=crc32(entries[index].data,strlen(entries[index].data));
		offsets[index]=(uint32_t)b->size;
		local_header(b,entries+index,crcs[index]);
	}
	central_start=b->size;
	for(size_t index=0;index<count;index++)central_header(b,entries+index,crcs[index],offsets[index]);
	central_size=b->size-central_start;
	put32(b,0x06054b50U),put16(b,0),put16(b,0),put16(b,(uint16_t)count),put16(b,(uint16_t)count);
	put32(b,(uint32_t)central_size),put32(b,(uint32_t)central_start),put16(b,0);
}

static zip_t*open_fixture(buffer*b,bool report){
	zip_error_t error;
	zip_source_t*source;
	zip_t*archive;
	zip_error_init(&error);
	if(!(source=zip_source_buffer_create(b->data,b->size,0,&error))){
		if(report)fprintf(stderr,"zip_source: %s\n",zip_error_strerror(&error));
		zip_error_fini(&error);
		return NULL;
	}
	if(!(archive=zip_open_from_source(source,ZIP_RDONLY|ZIP_CHECKCONS,&error))){
		if(report)fprintf(stderr,"zip_open: %s (%d/%d)\n",zip_error_strerror(&error),
			zip_error_code_zip(&error),zip_error_code_system(&error));
		zip_source_free(source);
		zip_error_fini(&error);
		return NULL;
	}
	zip_error_fini(&error);
	return archive;
}

static void test_preflight(void){
	buffer b={0};
	zipfs_layout layout;
	zipfs_extent extents[]={{.start=10,.end=20},{.start=20,.end=30}};
	b.size=68;
	b.data[46]=0x50,b.data[47]=0x4b,b.data[48]=5,b.data[49]=6;
	set16(&b,54,1),set16(&b,56,1),set32(&b,58,46);
	check(zipfs_preflight(memory_read,&b,0,&layout)==EINVAL,"truncated EOCD rejected");
	check(zipfs_extents_check(extents,2,100)==0,"adjacent extents accepted");
	extents[1].start=19;
	check(zipfs_extents_check(extents,2,100)==EINVAL,"overlapping extents rejected");
	extents[1].start=19,extents[1].end=101;
	check(zipfs_extents_check(extents,2,100)==EINVAL,"extent beyond central directory rejected");
}

static int memory_read(void*context,uint64_t offset,void*output,size_t length){
	buffer*input=context;
	if(offset>input->size||length>input->size-(size_t)offset)return EIO;
	memcpy(output,input->data+(size_t)offset,length);
	return 0;
}

static void test_eocd(void){
	buffer b={0};
	zipfs_layout layout;
	b.size=68;
	b.data[46]=0x50,b.data[47]=0x4b,b.data[48]=5,b.data[49]=6;
	set16(&b,54,1),set16(&b,56,1),set32(&b,58,46);
	check(zipfs_preflight(memory_read,&b,b.size,&layout)==0,"single disk EOCD accepted");
	check(layout.central_offset==0&&layout.central_size==46&&layout.entries==1,"EOCD layout reported");
	set16(&b,66,1);
	check(zipfs_preflight(memory_read,&b,b.size,&layout)==EINVAL,"EOCD comment length must end file");
	set16(&b,66,0),set16(&b,52,1);
	check(zipfs_preflight(memory_read,&b,b.size,&layout)==EINVAL,"multi disk archive rejected");
}

static void test_zip64(void){
	buffer b={0};
	zipfs_layout layout;
	b.size=144;
	b.data[46]=0x50,b.data[47]=0x4b,b.data[48]=6,b.data[49]=6;
	set32(&b,50,44),set32(&b,54,0);
	set32(&b,62,0),set32(&b,66,0);
	set32(&b,70,1),set32(&b,76,0),set32(&b,78,1),set32(&b,84,0);
	set32(&b,86,46),set32(&b,92,0),set32(&b,94,0),set32(&b,100,0);
	b.data[102]=0x50,b.data[103]=0x4b,b.data[104]=6,b.data[105]=7;
	set32(&b,106,0),set32(&b,110,46),set32(&b,118,1);
	b.data[122]=0x50,b.data[123]=0x4b,b.data[124]=5,b.data[125]=6;
	set16(&b,130,0xffff),set16(&b,132,0xffff),set32(&b,134,0xffffffffU),set32(&b,138,0xffffffffU);
	check(zipfs_preflight(memory_read,&b,b.size,&layout)==0,"Zip64 locator accepted");
	check(layout.entries==1&&layout.central_size==46,"Zip64 EOCD fields reported");
	set32(&b,86,200);
	check(zipfs_preflight(memory_read,&b,b.size,&layout)==EINVAL,"Zip64 central directory bounds enforced");
}

typedef struct blob{
	uint8_t*data;
	size_t size;
}blob;

static int blob_read(void*context,uint64_t offset,void*output,size_t length){
	blob*input=context;
	if(offset>input->size||length>input->size-(size_t)offset)return EIO;
	memcpy(output,input->data+(size_t)offset,length);
	return 0;
}

// one local header and count central records naming it, with an end record claiming claimed of them
static int walk_records(size_t count,uint16_t claimed,uint64_t*walked){
	static const uint8_t local[31]={0x50,0x4b,3,4,[26]=1,[30]='f'},central[47]={0x50,0x4b,1,2,[28]=1,[46]='f'};
	zipfs_layout layout={.entries=claimed,.central_offset=sizeof(local),.central_size=count*sizeof(central)};
	blob input={.size=sizeof(local)+count*sizeof(central)};
	if(!(input.data=malloc(input.size)))return ENOMEM;
	memcpy(input.data,local,sizeof(local));
	for(size_t i=0;i<count;i++)memcpy(input.data+sizeof(local)+i*sizeof(central),central,sizeof(central));
	int r=zipfs_extra_fields(blob_read,&input,&layout);
	*walked=layout.entries;
	free(input.data);
	return r;
}

static void test_record_count(void){
	uint64_t walked=0;
	check(walk_records(2,2,&walked)==0&&walked==2,"records matching the end record accepted");
	check(walk_records(2,1,&walked)==EINVAL,"a record the end record does not claim rejected");
	check(walk_records(1,2,&walked)==EINVAL,"a missing record rejected");
	check(walk_records(65537,1,&walked)==0&&walked==65537,"a count kept modulo 65536 gives the records there are");
}

static void test_names(void){
	char path[512];
	bool directory=false;
	check(zipfs_name_normalize("a/b",3,path,sizeof(path),&directory)==0&&!directory,"normal name accepted");
	check(zipfs_name_normalize("dir/",4,path,sizeof(path),&directory)==0&&directory,"directory name accepted");
	check(zipfs_name_normalize("back\\slash",10,path,sizeof(path),&directory)==0,"backslash is a name character");
	check(zipfs_name_normalize("/abs",4,path,sizeof(path),&directory)==EINVAL,"absolute name rejected");
	check(zipfs_name_normalize("a//b",4,path,sizeof(path),&directory)==EINVAL,"empty component rejected");
	check(zipfs_name_normalize("a/./b",5,path,sizeof(path),&directory)==EINVAL,"dot component rejected");
	check(zipfs_name_normalize("a/../b",6,path,sizeof(path),&directory)==EINVAL,"dotdot component rejected");
	check(zipfs_name_normalize("bad\nname",8,path,sizeof(path),&directory)==EINVAL,"control byte rejected");
	check(zipfs_utf8_valid("caf\xc3\xa9",5),"valid UTF-8 accepted");
	check(!zipfs_utf8_valid("\xc0\x80",2),"overlong UTF-8 rejected");
}

static void test_times(void){
	struct tm value={0},result;
	time_t time;
	value.tm_year=124,value.tm_mon=2,value.tm_mday=1;
	value.tm_hour=12,value.tm_min=34,value.tm_sec=56;
	time=zipfs_mktime(&value);
	check(time!=(time_t)-1&&zipfs_localtime_r(&time,&result)==&result,
		"calendar conversion accepts a date");
	check(result.tm_year==124&&result.tm_mon==2&&result.tm_mday==1&&
		result.tm_hour==12&&result.tm_min==34&&result.tm_sec==56,
		"calendar conversion round trips the date");
	check(result.tm_yday==60&&result.tm_wday==5,
		"calendar conversion reports day of year and weekday");
}

static void test_libzip(void){
	fixture_entry entries[]={
		{"hello.txt","hello zip\n",S_IFREG|0644,0,0,0,0},
		{"dir/","",S_IFDIR|0755,0,0,0,0},
		{"dir/nested.bin","nested",S_IFREG|0751,0,0,0,0},
	};
	buffer b={0};
	zip_t*archive;
	zip_stat_t stat;
	zip_file_t*file;
	char data[32]={0};
	zip_uint8_t opsys=0;
	zip_uint32_t attributes=0;
	build_fixture(&b,entries,3);
	if(!(archive=open_fixture(&b,true))){
		check(false,"STORE fixture opens");
		return;
	}
	check(zip_stat_index(archive,0,0,&stat)==0&&stat.size==10,"STORE size reported");
	check(stat.mtime==TEST_TIME,"DOS time converted as UTC");
	check(zip_file_get_external_attributes(archive,0,0,&opsys,&attributes)==0&&
		opsys==ZIP_OPSYS_UNIX&&(attributes>>16)==(S_IFREG|0644),"Unix mode reported");
	check((file=zip_fopen_index(archive,0,0))!=NULL,"STORE entry opens");
	if(file){
		check(zip_fread(file,data,sizeof(data))==10&&!memcmp(data,"hello zip\n",10),"STORE entry reads");
		check(zip_fread(file,data,1)==0,"STORE EOF observed");
		zip_fclose(file);
	}
	zip_discard(archive);

	entries[0].central_method=ZIP_CM_DEFLATE;
	build_fixture(&b,entries,1);
	check(open_fixture(&b,false)==NULL,"central/local method mismatch rejected");
	entries[0].central_method=0,entries[0].crc_xor=1;
	build_fixture(&b,entries,1);
	if((archive=open_fixture(&b,true))){
		file=zip_fopen_index(archive,0,0);
		check(file!=NULL,"bad CRC entry opens");
		if(file){
			check(zip_fread(file,data,sizeof(data))==10,"bad CRC bytes are readable");
			check(zip_fread(file,data,1)<0,"bad CRC fails at EOF");
			zip_fclose(file);
		}
		zip_discard(archive);
	}else check(false,"bad CRC fixture passes consistency checks");
}

int main(void){
	setenv("TZ","UTC",1);
	tzset();
	test_preflight();
	test_eocd();
	test_zip64();
	test_record_count();
	test_names();
	test_times();
	test_libzip();
	printf("zipfs host tests: %s\n",failed?"FAIL":"pass");
	return failed?1:0;
}
