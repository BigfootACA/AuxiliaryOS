#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include"../gpt.h"

static unsigned writes,fail_at,fail_persistently,corrupt_read;

ssize_t __real_pwrite(int fd,const void*buffer,size_t size,off_t offset);
ssize_t __real_pread(int fd,void*buffer,size_t size,off_t offset);

ssize_t __wrap_pread(int fd,void*buffer,size_t size,off_t offset){
	ssize_t result=__real_pread(fd,buffer,size,offset);
	if(result>0&&corrupt_read&&writes>=2){
		((uint8_t*)buffer)[0]^=1;
		corrupt_read=0;
	}
	return result;
}

ssize_t __wrap_pwrite(int fd,const void*buffer,size_t size,off_t offset){
	if((fail_at||corrupt_read)&&++writes>=fail_at&&fail_at&&
	   (writes==fail_at||fail_persistently)){
		if(size>1&&__real_pwrite(fd,buffer,size/2,offset)!=(ssize_t)(size/2))return -1;
		errno=EIO;
		return -1;
	}
	return __real_pwrite(fd,buffer,size,offset);
}

static int check(int condition,const char*message,unsigned position){
	if(!condition)fprintf(stderr,"FAIL: %s at write %u (errno=%d)\n",message,position,errno);
	return !condition;
}

int main(int argc,char**argv){
	struct stat statbuf;
	uint8_t *before,*after;
	int fd,failed=0,creating;
	gpt*probe=NULL;
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0||fstat(fd,&statbuf)||statbuf.st_size<=0)return 1;
	before=malloc(statbuf.st_size);
	after=malloc(statbuf.st_size);
	if(!before||!after||pread(fd,before,statbuf.st_size,0)!=statbuf.st_size)return 1;
	creating=gpt_load(fd,512,&probe)<0&&errno==ENODATA;
	gpt_free(probe);
	for(unsigned position=1;position<=(creating?5U:4U);position++){
		gpt*table=NULL;
		gpt_entry entry;
		if(creating){
			uint8_t guid[16]={1};
			if(gpt_create(fd,512,guid,&table))return 1;
			memset(&entry,0,sizeof(entry));
			entry.type[0]=2,entry.guid[0]=3;
			entry.first_lba=2048,entry.last_lba=4095;
			if(gpt_set_entry(table,0,&entry))return 1;
		}else{
			if(gpt_load(fd,512,&table)||gpt_get(table,0,&entry))return 1;
			entry.attributes^=1;
			if(gpt_set_attributes(table,0,entry.attributes))return 1;
		}
		writes=0,fail_at=position;
		errno=0;
		failed+=check(gpt_commit(table)<0&&errno==EIO,"report partial write",position);
		fail_at=0;
		failed+=check(pread(fd,after,statbuf.st_size,0)==statbuf.st_size&&
			!memcmp(before,after,statbuf.st_size),"restore entire image",position);
		gpt_free(table);
	}
	if(!creating){
		gpt*table=NULL;
		gpt_entry entry;
		if(gpt_load(fd,512,&table)||gpt_get(table,0,&entry)||
		   gpt_set_attributes(table,0,entry.attributes^1))return 1;
		writes=0,corrupt_read=1;
		errno=0;
		failed+=check(gpt_commit(table)<0&&!corrupt_read,"reject corrupted readback",2);
		failed+=check(pread(fd,after,statbuf.st_size,0)==statbuf.st_size&&
			!memcmp(before,after,statbuf.st_size),"restore after verification failure",2);
		gpt_free(table);
	}
	if(!creating){
		gpt*table=NULL;
		gpt_entry entry;
		if(gpt_load(fd,512,&table)||gpt_get(table,0,&entry)||
		   gpt_set_attributes(table,0,entry.attributes^1))return 1;
		writes=0,fail_at=2,fail_persistently=1;
		errno=0;
		failed+=check(gpt_commit(table)<0&&errno==EUCLEAN,"report failed restoration",2);
		fail_at=0,fail_persistently=0;
		gpt_free(table);
		if(__real_pwrite(fd,before,statbuf.st_size,0)!=statbuf.st_size||fsync(fd))return 1;
	}
	if(!creating)for(unsigned damaged_copy=0;damaged_copy<2;damaged_copy++){
		off_t offset=damaged_copy?statbuf.st_size-512:512;
		uint8_t saved=before[offset],damaged=0;
		if(__real_pwrite(fd,&damaged,1,offset)!=1||fsync(fd))return 1;
		before[offset]=damaged;
		for(unsigned position=1;position<=4;position++){
			gpt*table=NULL;
			unsigned status;
			if(gpt_load_ex(fd,512,GPT_LOAD_DEGRADED,&table,&status)||
			   gpt_repair(table,damaged_copy?GPT_COPY_PRIMARY:GPT_COPY_BACKUP))return 1;
			writes=0,fail_at=position;
			errno=0;
			failed+=check(gpt_commit(table)<0&&errno==EIO,"report partial repair",position);
			fail_at=0;
			failed+=check(pread(fd,after,statbuf.st_size,0)==statbuf.st_size&&
				!memcmp(before,after,statbuf.st_size),"restore damaged original",position);
			gpt_free(table);
		}
		if(__real_pwrite(fd,&saved,1,offset)!=1||fsync(fd))return 1;
		before[offset]=saved;
	}
	free(before),free(after);
	close(fd);
	if(!failed)puts("GPT injected-write rollback tests passed");
	return failed!=0;
}
