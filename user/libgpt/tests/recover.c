/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"../gpt.h"

#define DISK_BYTES (8U*1024U*1024U)
#define ENTRIES_BYTES (128U*128U)

typedef struct damage{
	const char*name;
	unsigned copy;
	int entries;
	size_t offset,size;
}damage;

static const damage damages[]={
	{"the primary header's signature",0,0,0,8},
	{"a field of the primary header",0,0,40,1},
	{"the primary header's checksum",0,0,16,1},
	{"the primary entries",0,1,56,1},
	{"the whole primary table",0,1,0,ENTRIES_BYTES},
	{"the backup header's signature",1,0,0,8},
	{"a field of the backup header",1,0,40,1},
	{"the backup entries",1,1,56,1},
};

static int failures;

static void check(int condition,const char*message,const char*what,unsigned sector){
	if(condition)return;
	fprintf(stderr,"FAIL: %s, %s, %u-byte sectors (errno=%d)\n",message,what,sector,errno);
	failures++;
}

static void read_disk(int fd,uint8_t*data){
	if(pread(fd,data,DISK_BYTES,0)!=DISK_BYTES){perror("read the disk");exit(1);}
}

static void write_disk(int fd,const uint8_t*data){
	if(pwrite(fd,data,DISK_BYTES,0)!=DISK_BYTES){perror("write the disk");exit(1);}
}

// a disk with two partitions and something in every sector that is not the table's
static void make_disk(int fd,unsigned sector,uint8_t*data,gpt_region regions[4]){
	const uint8_t guid[16]={1};
	gpt*table=NULL;
	memset(data,0,DISK_BYTES);
	for(size_t i=1024U*1024U;i<7U*1024U*1024U;i++)data[i]=(uint8_t)(i*7+i/sector);
	write_disk(fd,data);
	if(gpt_create(fd,sector,guid,&table)){perror("create a table");exit(1);}
	for(unsigned i=0;i<2;i++){
		gpt_entry entry={.type={2},.guid={(uint8_t)(3+i)}};
		entry.first_lba=(1U+3U*i)*1024U*1024U/sector;
		entry.last_lba=entry.first_lba+3U*1024U*1024U/sector-1;
		snprintf(entry.name,sizeof(entry.name),"part%u",i);
		if(gpt_set_entry(table,i,&entry)){perror("add a partition");exit(1);}
	}
	if(gpt_commit(table)||gpt_regions(table,0,&regions[0],&regions[1])||gpt_regions(table,1,&regions[2],&regions[3])){
		perror("write the table");
		exit(1);
	}
	gpt_free(table);
	read_disk(fd,data);
}

static void test_recover(int fd,unsigned sector){
	uint8_t*good=malloc(DISK_BYTES),*now=malloc(DISK_BYTES);
	gpt_region regions[4];
	if(!good||!now)exit(1);
	make_disk(fd,sector,good,regions);
	for(size_t i=0;i<sizeof(damages)/sizeof(*damages);i++){
		const damage*d=&damages[i];
		gpt*table=NULL;
		gpt_entry entry;
		memcpy(now,good,DISK_BYTES);
		for(size_t j=0;j<d->size;j++)now[regions[d->copy*2+d->entries].offset+d->offset+j]^=0x5a;
		write_disk(fd,now);
		errno=0;
		check(gpt_load(fd,sector,&table)<0&&errno&&!table,"notice damage",d->name,sector);
		errno=0;
		check(!gpt_load_recover(fd,sector,&table)&&table,"repair it",d->name,sector);
		if(table)for(unsigned j=0;j<2;j++)check(!gpt_get(table,j,&entry)&&
			entry.first_lba==(1U+3U*j)*1024U*1024U/sector,"keep the partitions",d->name,sector);
		gpt_free(table);
		read_disk(fd,now);
		check(!memcmp(now,good,DISK_BYTES),"leave both copies and all data as they were",d->name,sector);
	}
	free(good),free(now);
}

int main(int argc,char**argv){
	int fd;
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0||ftruncate(fd,DISK_BYTES))return 1;
	for(unsigned sector=512;sector<=4096;sector*=8)test_recover(fd,sector);
	close(fd);
	if(!failures)puts("GPT recovery tests passed");
	return failures!=0;
}
