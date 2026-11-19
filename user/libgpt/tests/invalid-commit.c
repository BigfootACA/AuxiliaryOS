#include<crc.h>
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"../gpt.h"

static void store32(uint8_t*data,uint32_t value){
	for(unsigned index=0;index<4;index++)data[index]=(uint8_t)(value>>(index*8));
}

int main(int argc,char**argv){
	uint8_t guid[16]={1},header_data[512],*array=NULL,damage=0;
	gpt_entry entry={0};
	gpt_region header[2],entries[2];
	gpt*table=NULL;
	unsigned status;
	int fd,failed=0;
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0)return 1;
	entry.type[0]=2;entry.guid[0]=3;entry.first_lba=2048;entry.last_lba=4095;
	if(gpt_create(fd,512,guid,&table)||gpt_set_entry(table,0,&entry)||
	   gpt_commit(table)||gpt_regions(table,0,&header[0],&entries[0])||
	   gpt_regions(table,1,&header[1],&entries[1]))return 1;
	gpt_free(table);table=NULL;
	if(!(array=malloc(entries[0].size)))return 1;
	for(unsigned index=0;index<2;index++){
		if(pread(fd,header_data,sizeof(header_data),header[index].offset)!=sizeof(header_data)||
		   pread(fd,array,entries[index].size,entries[index].offset)!=(ssize_t)entries[index].size)return 1;
		memcpy(array+128,array,128);
		array[128+16]^=1;
		store32(header_data+88,crc32(array,entries[index].size));
		store32(header_data+16,0);
		store32(header_data+16,crc32(header_data,92));
		if(pwrite(fd,array,entries[index].size,entries[index].offset)!=(ssize_t)entries[index].size||
		   pwrite(fd,header_data,sizeof(header_data),header[index].offset)!=sizeof(header_data))return 1;
	}
	if(gpt_load(fd,512,&table)||gpt_set_attributes(table,0,1))return 1;
	if(gpt_commit(table)==0){fputs("FAIL: attributes commit accepted overlap\n",stderr);failed++;}
	gpt_free(table);table=NULL;
	if(pwrite(fd,&damage,1,header[1].offset)!=1||
	   gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status))return 1;
	if(gpt_repair(table,GPT_COPY_PRIMARY)==0){fputs("FAIL: repair accepted overlap\n",stderr);failed++;}
	gpt_free(table);
	free(array);
	close(fd);
	if(!failed)puts("GPT invalid entry rejection passed");
	return failed!=0;
}
