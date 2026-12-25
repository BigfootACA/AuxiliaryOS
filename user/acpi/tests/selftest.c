/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../acpi-table.h"
#include"../../atomic-write.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<unistd.h>

#define TEST_DIR "/tmp/acpi-selftest"
#define TEST_SAVED "/tmp/acpi-selftest-saved.aml"

extern bool acpi_replace_fault_test(int fd,const void*old,const void*data,size_t size,unsigned call);

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void put_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value,data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16),data[3]=(uint8_t)(value>>24);
}

static size_t table_bytes(
	uint8_t*data,const char signature[4],uint32_t length,uint8_t revision,
	const char*oem_id,const char*oem_table_id
){
	memset(data,0,length);
	memcpy(data,signature,4);
	put_le32(data+4,length);
	data[8]=revision;
	memcpy(data+10,oem_id,strlen(oem_id));
	memcpy(data+16,oem_table_id,strlen(oem_table_id));
	return length;
}

static bool write_file(const char*path,const void*data,size_t size){
	FILE*file=fopen(path,"wb");
	bool ok;
	if(!file)return false;
	ok=!size||fwrite(data,1,size,file)==size;
	if(fclose(file)<0)ok=false;
	return ok;
}

static size_t read_file(const char*path,void*data,size_t capacity){
	FILE*file=fopen(path,"rb");
	size_t count;
	if(!file)return 0;
	count=fread(data,1,capacity,file);
	fclose(file);
	return count;
}

static void write_fixtures(void){
	uint8_t table[128];
	mkdir(TEST_DIR,0755);
	write_file(TEST_DIR "/DSDT",table,
		table_bytes(table,"DSDT",64,2,"AUXOS ","AOSDSDT "));
	write_file(TEST_DIR "/SSDT1",table,
		table_bytes(table,"SSDT",48,2,"AUXOS ","AOSSSDT "));
	write_file(TEST_DIR "/FACS",table,
		table_bytes(table,"FACS",64,0,"",""));
	write_file(TEST_DIR "/TPM2",table,
		table_bytes(table,"TPM2",64,2,"AUXOS ","AOSTPM2 "));
	mkdir(TEST_DIR "/dynamic",0755);
}

static const acpi_table_entry*find(
	const acpi_table_entry*entries,size_t count,const char*signature
){
	for(size_t index=0;index<count;index++)
		if(!strcmp(entries[index].signature,signature))return &entries[index];
	return NULL;
}

static void test_scan(void){
	static acpi_table_entry entries[8];
	const acpi_table_entry*entry;
	size_t count=0,rejected=0;
	write_fixtures();
	check(acpi_tables_scan(TEST_DIR,entries,8,&count,&rejected)==0,
		"the table directory scans");
	check(count==4&&rejected==0,
		"every fixture table is found and none is rejected");
	check((entry=find(entries,count,"DSDT"))!=NULL&&entry->length==64&&
		entry->revision==2&&!strcmp(entry->oem_id,"AUXOS ")&&
		!strcmp(entry->oem_table_id,"AOSDSDT "),
		"the DSDT keeps its length, revision and OEM identifiers");
	check(find(entries,count,"SSDT")&&find(entries,count,"FACS"),
		"SSDT and FACS are listed beside the DSDT");
	check(find(entries,count,"TPM2"),
		"a signature with a digit is a table, not a rejection");
	check(acpi_tables_scan(TEST_DIR,entries,2,&count,&rejected)==0&&
		count==2&&rejected==2,
		"a small result array reports the tables it could not keep");
}

static void test_append(void){
	static acpi_table_entry entries[2];
	uint8_t table[128];
	size_t count=0;
	write_fixtures();
	check(acpi_table_append(TEST_DIR "/DSDT",entries,2,&count)==0&&count==1&&
		!strcmp(entries[0].signature,"DSDT")&&
		!strcmp(entries[0].path,TEST_DIR "/DSDT"),
		"a table file is read into an empty list");
	check(acpi_table_append(TEST_DIR "/TPM2",entries,2,&count)==0&&count==2,
		"a second table file is appended to the list");
	check(acpi_table_append(TEST_DIR "/SSDT1",entries,2,&count)<0&&errno==ENOSPC,
		"a full list refuses another table");
	count=0;
	errno=0;
	write_file(TEST_DIR "/BROKEN",table,table_bytes(table,"BAD!",64,1,"X","Y"));
	check(acpi_table_append(TEST_DIR "/BROKEN",entries,2,&count)<0&&
		errno==EINVAL,
		"a file that is not a table is refused");
	count=0;
	errno=0;
	check(acpi_table_append("/nonexistent/table",entries,2,&count)<0&&
		errno==ENOENT,
		"a missing table file is refused");
	unlink(TEST_DIR "/BROKEN");
}

static void test_rejects(void){
	static acpi_table_entry entries[8];
	uint8_t table[128];
	size_t count=0,rejected=0;
	write_fixtures();
	write_file(TEST_DIR "/BROKEN",table,table_bytes(table,"BAD!",64,1,"X","Y"));
	table_bytes(table,"SSDT",64,1,"X","Y");
	check(write_file(TEST_DIR "/SHORT",table,16),"the short fixture is written");
	check(acpi_tables_scan(TEST_DIR,entries,8,&count,&rejected)==0&&
		count==4&&rejected==2,
		"a bad signature and a short header are rejected");
	unlink(TEST_DIR "/BROKEN"),unlink(TEST_DIR "/SHORT");
}

static void test_parse(void){
	uint8_t table[128];
	acpi_table_entry entry;
	check(acpi_table_parse(table,table_bytes(table,"DSDT",64,2,"OEMID ","TBLID   "),
		"x",&entry)&&entry.length==64&&!strcmp(entry.signature,"DSDT"),
		"a table header parses on its own");
	check(!acpi_table_parse(table,36,"x",&entry),
		"a length larger than the bytes is refused");
	put_le32(table+4,32);
	check(!acpi_table_parse(table,128,"x",&entry),
		"a length below the header is refused");
}

static void test_save(void){
	static acpi_table_entry entries[8];
	const acpi_table_entry*entry;
	uint8_t original[128],saved[128];
	size_t count=0,rejected=0,got;
	char error[128]="";
	write_fixtures();
	check(acpi_tables_scan(TEST_DIR,entries,8,&count,&rejected)==0,
		"the fixture tables scan for the save test");
	check((entry=find(entries,count,"DSDT"))!=NULL,
		"the DSDT is there to save");
	check(acpi_table_save(entry->path,TEST_SAVED,error,sizeof(error))==0,
		"a table saves to a file");
	got=read_file(TEST_SAVED,saved,sizeof(saved));
	check(got==64&&read_file(entry->path,original,sizeof(original))==64&&
		!memcmp(original,saved,64),
		"the saved table is the table's own bytes");
	check(acpi_table_save(entry->path,"",error,sizeof(error))<0&&errno==EINVAL,
		"a save without a destination is refused");
	check(acpi_table_save("/nonexistent/table",TEST_SAVED,error,
		sizeof(error))<0,
		"a save from a missing table is refused");
	memset(original,0,sizeof(original));
	table_bytes(original,"DSDT",64,2,"AUXOS ","AOSDSDT ");
	memset(original+64,0xa5,64);
	check(write_file(TEST_DIR "/EXTRA",original,sizeof(original))&&
		acpi_table_save(TEST_DIR "/EXTRA",TEST_SAVED,error,sizeof(error))==0&&
		read_file(TEST_SAVED,saved,sizeof(saved))==64&&
		!memcmp(original,saved,64),
		"saving a table excludes bytes beyond its declared length");
	{
		void*data=NULL;
		size_t size=0;
		int fd=open(TEST_DIR "/LARGE",O_CREAT|O_RDWR|O_TRUNC,0600);
		bool created=fd>=0&&!ftruncate(fd,ACPI_TABLE_FILE_MAX+1U);
		if(fd>=0)close(fd);
		check(created&&acpi_table_read(TEST_DIR "/LARGE",&data,&size,
			error,sizeof(error))<0&&errno==EFBIG,
			"oversized tables are refused before allocation");
		free(data);
	}
	unlink(TEST_DIR "/EXTRA"),unlink(TEST_DIR "/LARGE");
	unlink(TEST_SAVED);
}

static void test_replace(void){
	static uint8_t old[4096],table[16384],saved[16384];
	const char*full=TEST_DIR "/full",*path=TEST_DIR "/full/table.aml",*filler=TEST_DIR "/full/filler";
	int fd,fill;
	(void)mkdir(TEST_DIR,0700);
	check(!mkdir(full,0700)&&!mount("tmpfs",full,"tmpfs",0,"size=16k"),"mount a small filesystem");
	memset(old,0x11,sizeof(old)),memset(table,0x22,sizeof(table));
	check(write_file(path,old,sizeof(old)),"the file to replace is written");
	check((fd=open(path,O_RDWR|O_CLOEXEC))>=0,"the file to replace opens");
	check((fill=open(filler,O_CREAT|O_WRONLY|O_CLOEXEC,0600))>=0,"the filler opens");
	while(write(fill,table,4096)>0);
	close(fill);
	errno=0;
	check(user_replace_contents(fd,table,sizeof(table))<0&&errno==ENOSPC,"a table that does not fit is reported");
	check(read_file(path,saved,sizeof(saved))==sizeof(old)&&!memcmp(saved,old,sizeof(old)),
		"and the file keeps its old contents");
	check(!user_replace_contents(fd,table,64)&&read_file(path,saved,sizeof(saved))==64&&
		!memcmp(saved,table,64),"a shorter table leaves nothing of the old file");
	check(!unlink(filler)&&!user_replace_contents(fd,table,8192)&&
		read_file(path,saved,sizeof(saved))==8192&&!memcmp(saved,table,8192),"a longer table is written whole");
	check(acpi_replace_fault_test(fd,old,table,64,1)&&acpi_replace_fault_test(fd,old,table,64,2),
		"a shorter table whose write fails leaves the old file whole");
	check(!ftruncate(fd,0)&&!ftruncate(fd,USER_REPLACE_OLD_MAX+1L)&&
		user_replace_contents(fd,table,64)<0&&errno==EFBIG,"a file too large to put back is not touched");
	close(fd);
	check(!umount(full)&&!rmdir(full),"the small filesystem goes away");
}

int main(void){
	test_replace();
	test_scan();
	test_append();
	test_rejects();
	test_parse();
	test_save();
	unlink(TEST_DIR "/DSDT"),unlink(TEST_DIR "/SSDT1"),unlink(TEST_DIR "/FACS");
	unlink(TEST_DIR "/TPM2"),unlink(TEST_DIR "/BROKEN"),unlink(TEST_DIR "/SHORT");
	rmdir(TEST_DIR "/dynamic");
	rmdir(TEST_DIR);
	unlink(TEST_SAVED);
	if(failures){
		printf("acpi selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("acpi selftest: all checks passed\n");
	return 0;
}
