#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include"../gpt.h"

static int failures;

static void check(int condition,const char*message){
	if(!condition){fprintf(stderr,"FAIL: %s (errno=%d)\n",message,errno);failures++;}
}

int main(int argc,char**argv){
	uint8_t disk_guid[16]={1};
	uint8_t mbr[512]={0};
	gpt_entry entry={0},actual;
	gpt*table=NULL,*loaded=NULL;
	int fd;
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0)return 1;
	mbr[450]=0x83;
	mbr[510]=0x55;
	mbr[511]=0xaa;
	check(pwrite(fd,mbr,sizeof(mbr),0)==sizeof(mbr),"prepare an existing MBR");
	errno=0;
	check(gpt_create(fd,512,disk_guid,&table)<0&&errno==EEXIST&&!table,
	      "refuse to replace an existing MBR without explicit consent");
	gpt_free(table);table=NULL;
	check(!gpt_create_ex(fd,512,disk_guid,GPT_CREATE_REPLACE_MBR,&table),
	      "allow explicit replacement of an existing MBR");
	gpt_free(table);table=NULL;
	mbr[450]=0xee;
	check(pwrite(fd,mbr,sizeof(mbr),0)==sizeof(mbr),"prepare a protective MBR");
	errno=0;
	check(gpt_create(fd,512,disk_guid,&table)<0&&errno==EEXIST&&!table,
	      "refuse to replace a protective MBR without explicit consent");
	gpt_free(table);table=NULL;
	mbr[466]=0x83;
	check(pwrite(fd,mbr,sizeof(mbr),0)==sizeof(mbr),"prepare a hybrid MBR");
	errno=0;
	check(gpt_create_ex(fd,512,disk_guid,GPT_CREATE_REPLACE_MBR,&table)<0&&
	      errno==EROFS&&!table,"refuse hybrid MBR replacement");
	gpt_free(table);table=NULL;
	memset(mbr,0,sizeof(mbr));
	check(pwrite(fd,mbr,sizeof(mbr),0)==sizeof(mbr),"restore a blank disk");
	check(!gpt_create(fd,512,disk_guid,&table),"create a staged GPT");
	if(!table){close(fd);return 1;}
	entry.type[0]=0x11;
	entry.guid[0]=0x22;
	entry.first_lba=2048;
	entry.last_lba=6143;
	strcpy(entry.name,"new table");
	check(!gpt_set_entry(table,0,&entry),"stage an entry in the new table");
	errno=0;
	check(gpt_load(fd,512,&loaded)<0&&errno==ENODATA&&!loaded,"leave the disk unchanged before commit");
	check(!gpt_commit(table),"commit the new table");
	check(!gpt_load(fd,512,&loaded),"strictly load the new table");
	if(loaded){
		check(!gpt_get(loaded,0,&actual)&&actual.first_lba==2048&&
		      !strcmp(actual.name,"new table"),"read the new entry");
		gpt_free(loaded);loaded=NULL;
	}
	check(!gpt_revert(table),"restore the disk before creation");
	errno=0;
	check(gpt_load(fd,512,&loaded)<0&&errno==ENODATA&&!loaded,"verify creation rollback");
	check(!gpt_commit(table),"commit the table again after revert");
	gpt_free(table);
	close(fd);
	if(!failures)puts("GPT creation fixture tests passed");
	return failures!=0;
}
