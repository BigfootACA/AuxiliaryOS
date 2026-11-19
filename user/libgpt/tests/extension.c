#include<errno.h>
#include<fcntl.h>
#include<crc.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"../gpt.h"

static int failures;

static void check(int condition,const char*message){
	if(!condition){fprintf(stderr,"FAIL: %s (errno=%d)\n",message,errno);failures++;}
}

#ifndef GPT_NO_RECOVERY_TESTS
static uint32_t le32(const unsigned char*data){
	return (uint32_t)data[0]|(uint32_t)data[1]<<8|(uint32_t)data[2]<<16|(uint32_t)data[3]<<24;
}

static void store32(unsigned char*data,uint32_t value){
	for(unsigned i=0;i<4;i++)data[i]=(uint8_t)(value>>(i*8));
}

static int diverge(int fd,gpt_region header,gpt_region entries,int shrink){
	unsigned char block[512],*array;
	uint32_t size,header_size;
	int result=-1;
	if(!(array=malloc(entries.size)))return -1;
	if(pread(fd,block,sizeof(block),header.offset)!=(ssize_t)sizeof(block)||
	   pread(fd,array,entries.size,entries.offset)!=(ssize_t)entries.size)goto out;
	size=le32(block+80)*le32(block+84);
	header_size=le32(block+12);
	if(size>entries.size||header_size>sizeof(block)||header_size<92)goto out;
	if(shrink){
		size/=2;
		store32(block+80,le32(block+80)/2);
	}else array[48]^=1;
	store32(block+88,crc32(array,size));
	store32(block+16,0);
	store32(block+16,crc32(block,header_size));
	if(pwrite(fd,array,entries.size,entries.offset)!=(ssize_t)entries.size||
	   pwrite(fd,block,sizeof(block),header.offset)!=(ssize_t)sizeof(block)||fsync(fd))goto out;
	result=0;
out:
	free(array);
	return result;
}
#endif

int main(int argc,char**argv){
	gpt*table=NULL;
	gpt_entry first,second,actual;
#ifndef GPT_NO_RECOVERY_TESTS
	gpt_region header,entries;
	unsigned status=0;
#endif
	int fd;
#ifndef GPT_NO_RECOVERY_TESTS
	char damaged=0;
#endif
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0)return 1;
	if(gpt_load(fd,512,&table)<0){perror("gpt_load");close(fd);return 1;}
	check(!gpt_get(table,0,&first),"read original entry");
	actual=first;
	actual.guid[0]^=0x40;
	actual.first_lba=16384;
	actual.last_lba=18431;
	memset(actual.name,'x',36);
	actual.name[36]=0;
	check(!gpt_set_entry(table,2,&actual)&&!gpt_get(table,2,&actual)&&
	      strlen(actual.name)==36,"round-trip a full 36-unit name");
	memset(actual.name,'x',35);
	memcpy(actual.name+35,"\xf0\x9f\x92\xbe",5);
	errno=0;
	check(gpt_set_entry(table,2,&actual)<0&&errno==ENAMETOOLONG,
	      "reject a surrogate pair beyond the name limit");
	strcpy(actual.name,"\xc0\x80");
	errno=0;
	check(gpt_set_entry(table,2,&actual)<0&&errno==EILSEQ,"reject overlong UTF-8");
	check(!gpt_delete_entry(table,2),"discard the name boundary entry");
	second=first;
	second.guid[0]^=0x80;
	second.first_lba=8192;
	second.last_lba=12287;
	strcpy(second.name,"system-\xf0\x9f\x92\xbe");
	check(!gpt_set_entry(table,1,&second),"stage a new GPT entry");
	check(!gpt_get(table,1,&actual)&&actual.first_lba==8192&&
	      !strcmp(actual.name,second.name),"read staged geometry and UTF-16 name");
	actual=second;
	actual.guid[1]^=0x20;
	actual.first_lba=10240;
	actual.last_lba=14335;
	check(!gpt_set_entry(table,2,&actual),"stage an overlapping entry");
	check(gpt_validate(table)<0,"reject overlapping GPT partitions");
	check(!gpt_delete_entry(table,2)&&!gpt_validate(table),"delete overlap and validate");
	actual=second;
	actual.guid[1]^=0x10;
	actual.first_lba=14337;
	actual.last_lba=16383;
	check(!gpt_set_entry(table,2,&actual)&&gpt_validate(table)<0,
	      "default alignment rejects an unaligned entry");
	errno=0;
	check(gpt_set_alignment(table,0)<0&&errno==EINVAL&&
	      gpt_set_alignment(table,513)<0&&errno==EINVAL&&gpt_validate(table)<0,
	      "reject invalid alignments without changing the setting");
	check(!gpt_set_alignment(table,512)&&!gpt_validate(table),
	      "allow explicit sector alignment");
	check(!gpt_delete_entry(table,2)&&!gpt_set_alignment(table,1048576),
	      "restore default alignment after deleting the entry");
	check(!gpt_commit(table),"commit GPT edits");
#ifndef GPT_NO_RECOVERY_TESTS
	check(!gpt_regions(table,1,&header,&entries),"locate backup GPT header");
#endif
	gpt_free(table);table=NULL;
	check(!gpt_load(fd,512,&table),"strictly reload committed GPT");
	if(table){
		check(!gpt_get(table,1,&actual)&&actual.first_lba==8192&&
		      !strcmp(actual.name,second.name),"persist the new entry");
		actual.first_lba=14336;
		actual.last_lba=20479;
		actual.type[0]^=0x40;
		actual.guid[1]^=0x40;
		actual.attributes=0x1234;
		strcpy(actual.name,"moved");
		check(!gpt_set_entry(table,1,&actual)&&!gpt_validate(table),
		      "stage move, resize, GUID, attribute and name changes");
		check(!gpt_commit(table),"commit the changed entry");
		gpt_free(table);table=NULL;
	}
	check(!gpt_load(fd,512,&table),"load the changed entry");
	if(table){
		gpt_entry changed;
		check(!gpt_get(table,1,&changed)&&changed.first_lba==actual.first_lba&&
		      changed.last_lba==actual.last_lba&&changed.attributes==actual.attributes&&
		      !memcmp(changed.type,actual.type,16)&&!memcmp(changed.guid,actual.guid,16)&&
		      !strcmp(changed.name,"moved"),"persist every edited field");
		gpt_free(table);table=NULL;
	}
#ifndef GPT_NO_RECOVERY_TESTS
	check(pwrite(fd,&damaged,1,header.offset)==1&&!fsync(fd),"damage backup GPT header");
	errno=0;
	check(gpt_load(fd,512,&table)<0&&errno==EILSEQ&&!table,"strict loading rejects a damaged mirror");
	check(!gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status)&&
	      (status&GPT_STATUS_PRIMARY_VALID)&&!(status&GPT_STATUS_BACKUP_VALID),
	      "load and identify a damaged backup in recovery mode");
	if(table){
		unsigned char original=0,changed;
		check(pread(fd,&original,1,1023)==1,"read surviving header padding");
		changed=original^1;
		check(pwrite(fd,&changed,1,1023)==1,"change the surviving header after load");
		errno=0;
		check(gpt_repair(table,GPT_COPY_PRIMARY)<0&&errno==ESTALE,
		      "reject a stale repair snapshot");
		check(pwrite(fd,&original,1,1023)==1,"restore surviving header padding");
		check(!gpt_repair(table,GPT_COPY_PRIMARY),"stage repair from the primary");
		check(!gpt_commit(table),"commit the mirrored GPT repair");
		gpt_free(table);table=NULL;
	}
	check(!gpt_load(fd,512,&table),"strict loading accepts the repaired mirrors");
	if(table){
		check(!gpt_regions(table,1,&header,&entries),"locate the backup entry array");
		gpt_free(table);table=NULL;
	}
	check(!diverge(fd,header,entries,0),"create two individually valid divergent copies");
	check(gpt_load(fd,512,&table)<0&&errno==EILSEQ&&!table,"strict loading rejects divergence");
	status=0;
	check(!gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status)&&
	      status==(GPT_STATUS_PRIMARY_VALID|GPT_STATUS_BACKUP_VALID|GPT_STATUS_DIVERGED),
	      "report both valid copies and divergence");
	if(table){
		check(!gpt_repair(table,GPT_COPY_BACKUP)&&!gpt_commit(table),"repair using the selected backup");
		gpt_free(table);table=NULL;
	}
	check(!gpt_load(fd,512,&table),"strict loading accepts the selected backup");
	if(table){
		check(!gpt_get(table,0,&actual)&&actual.attributes==(first.attributes^1),
		      "preserve the selected copy's attributes");
		gpt_free(table);table=NULL;
	}
	check(pwrite(fd,&damaged,1,512)==1&&!fsync(fd),"damage the primary header");
	status=0;
	check(!gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status)&&
	      !(status&GPT_STATUS_PRIMARY_VALID)&&(status&GPT_STATUS_BACKUP_VALID),
	      "load the backup when the primary is damaged");
	if(table){
		check(!gpt_get(table,0,&actual)&&actual.attributes==(first.attributes^1),
		      "read entries from the surviving backup");
		check(!gpt_repair(table,GPT_COPY_BACKUP)&&!gpt_commit(table),"repair the primary");
		gpt_free(table);table=NULL;
	}
	check(!gpt_load(fd,512,&table),"strict loading accepts the repaired primary");
	if(table){
		check(!gpt_regions(table,1,&header,&entries),"locate repaired backup");
		gpt_free(table);table=NULL;
	}
	check(!diverge(fd,header,entries,1),"create divergent entry array sizes");
	check(!gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status),"load different entry array sizes");
	if(table){
		unsigned char original=0,changed;
		check(pread(fd,&original,1,entries.offset)==1,"read backup entry byte");
		changed=original^1;
		check(pwrite(fd,&changed,1,entries.offset)==1,"change the shorter backup after load");
		errno=0;
		check(gpt_repair(table,GPT_COPY_PRIMARY)<0&&errno==ESTALE,
		      "reject stale entries with different array sizes");
		check(pwrite(fd,&original,1,entries.offset)==1,"restore backup entry byte");
		check(!gpt_repair(table,GPT_COPY_PRIMARY)&&!gpt_commit(table),"repair different array sizes");
		gpt_free(table);table=NULL;
	}
	check(!gpt_load(fd,512,&table),"strict loading accepts repaired array sizes");
	if(table){
		check(!gpt_regions(table,1,&header,&entries),"locate backup for smaller-source repair");
		gpt_free(table);table=NULL;
	}
	check(!diverge(fd,header,entries,1),"create a shorter backup again");
	check(!gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status),"load shorter backup");
	if(table){
		check(!gpt_repair(table,GPT_COPY_BACKUP)&&!gpt_commit(table),"repair from the shorter backup");
		gpt_free(table);table=NULL;
	}
	check(!gpt_load(fd,512,&table)&&gpt_count(table)==64,"strictly load the shorter repaired table");
	gpt_free(table);
#endif
	close(fd);
	if(!failures)puts("GPT extension fixture tests passed");
	return failures!=0;
}
