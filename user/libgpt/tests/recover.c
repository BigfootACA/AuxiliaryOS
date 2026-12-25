/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<crc.h>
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

static void seal(uint8_t*header){
	memset(header+16,0,4);
	uint32_t crc=crc32(header,92);
	for(unsigned i=0;i<4;i++)header[16+i]=(uint8_t)(crc>>8*i);
}

// disks that a repair would not make good: they are to stay as they are
static void test_refuse(int fd,unsigned sector){
	uint8_t*good=malloc(DISK_BYTES),*bad=malloc(DISK_BYTES),*now=malloc(DISK_BYTES);
	gpt_region regions[4];
	if(!good||!bad||!now)exit(1);
	make_disk(fd,sector,good,regions);
	for(unsigned i=0;i<4;i++){
		static const char*const names[]={"first usable sector within the primary table",
			"last usable sector within the backup table","no protective MBR","both copies damaged"};
		gpt*table=NULL;
		memcpy(bad,good,DISK_BYTES);
		uint8_t*primary=bad+regions[0].offset,*backup=bad+regions[2].offset;
		primary[i==1?56:0]^=1;
		if(i==0){
			uint64_t entries=(regions[3].offset/sector)-8;
			memmove(bad+entries*sector,bad+regions[3].offset,ENTRIES_BYTES);
			memset(backup+40,0,8),backup[40]=3;
			for(unsigned j=0;j<8;j++)backup[72+j]=(uint8_t)(entries>>8*j),backup[48+j]=(uint8_t)((entries-1)>>8*j);
			seal(backup);
		}
		if(i==1){
			uint64_t last=DISK_BYTES/sector-3;
			for(unsigned j=0;j<8;j++)primary[48+j]=(uint8_t)(last>>8*j);
			primary[56]^=1;
			seal(primary);
			backup[0]^=1;
		}
		if(i==2)bad[450]=0;
		if(i==3)backup[0]^=1;
		write_disk(fd,bad);
		errno=0;
		check(gpt_load_recover(fd,sector,&table)<0&&errno==EILSEQ&&!table,
			"refuse",names[i],sector);
		gpt_free(table);
		read_disk(fd,now);
		check(!memcmp(now,bad,DISK_BYTES),"write nothing",names[i],sector);
	}
	free(good),free(bad),free(now);
}

static void put(uint8_t*at,uint64_t value,unsigned size){
	for(unsigned i=0;i<size;i++)at[i]=(uint8_t)(value>>8*i);
}

// change both copies alike: they stay valid, whatever they say
static void reseal(uint8_t*disk,const gpt_region regions[4],unsigned count,unsigned stride){
	for(unsigned i=0;i<2;i++){
		uint8_t*header=disk+regions[i*2].offset;
		put(header+80,count,4),put(header+84,stride,4);
		put(header+88,crc32(disk+regions[i*2+1].offset,(size_t)count*stride),4);
		seal(header);
	}
}

static void put_mbr(uint8_t*disk,uint8_t type,uint64_t first,uint64_t size){
	disk[466]=type;
	put(disk+470,first,4),put(disk+474,size,4);
}

static void try_recover(int fd,unsigned sector,const uint8_t*disk,const uint8_t*want,uint8_t*now,const char*what){
	gpt*table=NULL;
	write_disk(fd,disk);
	errno=0;
	int r=gpt_load_recover(fd,sector,&table);
	if(want)check(!r&&table,"repair it",what,sector);
	else check(r<0&&errno==EILSEQ&&!table,"refuse",what,sector);
	gpt_free(table);
	read_disk(fd,now);
	check(!memcmp(now,want?want:disk,DISK_BYTES),want?"restore the disk":"write nothing",what,sector);
}

// a table which does not look like the usual one, and still can be repaired
static void test_layout(int fd,unsigned sector){
	uint8_t*good=malloc(DISK_BYTES),*disk=malloc(DISK_BYTES),*now=malloc(DISK_BYTES);
	gpt_region regions[4];
	if(!good||!disk||!now)exit(1);
	for(unsigned i=0;i<4;i++){
		static const char*const names[]={"64 entries of 256 bytes","100 entries",
			"primary entries behind sector 2","a hybrid MBR beside the table"};
		make_disk(fd,sector,good,regions);
		if(i==0){
			for(unsigned j=1;j<4;j+=2)memmove(good+regions[j].offset+256,good+regions[j].offset+128,128),
				memset(good+regions[j].offset+128,0,128);
			reseal(good,regions,64,256);
		}
		if(i==1){
			size_t from=regions[3].offset,to=DISK_BYTES-sector-(100U*128U+sector-1)/sector*sector;
			memmove(good+to,good+from,100U*128U);
			regions[3].offset=to;
			put(good+regions[2].offset+72,to/sector,8);
			reseal(good,regions,100,128);
		}
		if(i==2){
			memmove(good+8U*sector,good+regions[1].offset,ENTRIES_BYTES);
			regions[1].offset=8U*sector;
			for(unsigned j=0;j<4;j+=2)put(good+regions[j].offset+40,1024U*1024U/sector,8);
			put(good+regions[0].offset+72,8,8);
			reseal(good,regions,128,128);
		}
		if(i==3)put_mbr(good,0x83,1024U*1024U/sector,3U*1024U*1024U/sector);
		for(unsigned copy=i==2;copy<2;copy++){
			memcpy(disk,good,DISK_BYTES);
			disk[regions[copy*2].offset]^=1;
			try_recover(fd,sector,disk,good,now,names[i]);
		}
	}
	free(good),free(disk),free(now);
}

// partitions which lie where a repair would write
static void test_overlap(int fd,unsigned sector){
	uint8_t*good=malloc(DISK_BYTES),*disk=malloc(DISK_BYTES),*now=malloc(DISK_BYTES);
	gpt_region regions[4];
	if(!good||!disk||!now)exit(1);
	make_disk(fd,sector,good,regions);
	for(unsigned i=0;i<7;i++){
		static const char*const names[]={"a partition from sector 2","a partition up to the last sector",
			"partitions over each other","an MBR partition on the primary header",
			"an MBR partition on the primary entries","an MBR partition on the backup entries",
			"an MBR partition on the backup header"};
		memcpy(disk,good,DISK_BYTES);
		for(unsigned j=1;j<4;j+=2){
			uint8_t*entries=disk+regions[j].offset;
			if(i==0)put(entries+32,2,8);
			if(i==1)put(entries+128+40,DISK_BYTES/sector-1,8);
			if(i==2)put(entries+128+32,2U*1024U*1024U/sector,8);
		}
		if(i<3)reseal(disk,regions,128,128);
		else put_mbr(disk,0x83,regions[i-3].offset/sector,1);
		for(unsigned copy=0;copy<2;copy++){
			disk[regions[copy*2].offset]^=1;
			try_recover(fd,sector,disk,NULL,now,names[i]);
			disk[regions[copy*2].offset]^=1;
		}
	}
	free(good),free(disk),free(now);
}

int main(int argc,char**argv){
	int fd;
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0||ftruncate(fd,DISK_BYTES))return 1;
	for(unsigned sector=512;sector<=4096;sector*=8){
		test_recover(fd,sector),test_refuse(fd,sector);
		test_layout(fd,sector),test_overlap(fd,sector);
	}
	close(fd);
	if(!failures)puts("GPT recovery tests passed");
	return failures!=0;
}
