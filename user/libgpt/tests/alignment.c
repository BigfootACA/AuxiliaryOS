#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include"../gpt.h"

int main(int argc,char**argv){
	uint8_t disk_guid[16]={1};
	gpt_entry entry={0},loaded;
	gpt*table=NULL,*verify=NULL;
	int fd,failed=0;
	if(argc!=2||(fd=open(argv[1],O_RDWR))<0)return 1;
	if(gpt_create(fd,4096,disk_guid,&table))goto error;
	entry.type[0]=1,entry.guid[0]=2;
	entry.first_lba=16,entry.last_lba=31;
	if(gpt_set_entry(table,0,&entry)||gpt_validate(table)==0)goto error;
	errno=0;
	if(gpt_set_alignment(table,512)==0||errno!=EINVAL||gpt_validate(table)==0)goto error;
	if(gpt_set_alignment(table,4096)||gpt_validate(table)||gpt_commit(table))goto error;
	if(gpt_load(fd,4096,&verify)||gpt_get(verify,0,&loaded)||
	   loaded.first_lba!=entry.first_lba||loaded.last_lba!=entry.last_lba)goto error;
	strcpy(loaded.name,"renamed existing entry");
	if(gpt_set_entry(verify,0,&loaded)||gpt_validate(verify)||gpt_commit(verify))goto error;
	if(gpt_set_alignment(table,4096)==0||errno!=EBUSY)goto error;
	puts("GPT 4096-byte alignment fixture passed");
	goto out;
error:
	fprintf(stderr,"FAIL: GPT 4096-byte alignment (errno=%d)\n",errno);
	failed=1;
out:
	gpt_free(verify);
	gpt_free(table);
	close(fd);
	return failed;
}
