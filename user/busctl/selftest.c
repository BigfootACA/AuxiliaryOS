/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"busctl.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static unsigned checks,failures;

static void check(bool condition,const char*what){
	checks++;
	if(condition)return;
	failures++;
	fprintf(stderr,"busctl selftest: %s\n",what);
}

static int open_fds(void){
	int count=0;
	for(int fd=0;fd<1024;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
	return count;
}

static void test_parser_fds(void){
	static const char*fd_json="{\"$fd\":\"/dev/zero\"}";
	static const char*fail_json=
		"{\"fd\":{\"$fd\":\"/dev/zero\"},\"bad\":{\"$int\":\"x\"}}";
	ipcbus_writer writer;
	char error[160];
	int before,r;
	before=open_fds();
	ipcbus_writer_init(&writer,NULL,0);
	r=value_parse(&writer,fd_json,false,error,sizeof(error));
	check(r==0&&writer.nfds==1,"parses an FD argument");
	value_fds_close(&writer);
	check(open_fds()==before,"closes a parsed FD after submission");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	r=value_parse(&writer,fail_json,false,error,sizeof(error));
	check(r!=0&&writer.nfds==0,"rejects a nested value after an FD");
	ipcbus_writer_fini(&writer);
	check(open_fds()==before,"closes FDs when a later value fails");
	for(unsigned i=0;i<32;i++){
		ipcbus_writer_init(&writer,NULL,0);
		r=value_parse(&writer,fail_json,false,error,sizeof(error));
		ipcbus_writer_fini(&writer);
		if(!r)break;
	}
	check(open_fds()==before,"keeps the descriptor count over repeated failures");
	ipcbus_writer_init(&writer,NULL,0);
	writer.error=E2BIG;
	r=value_parse(&writer,fd_json,false,error,sizeof(error));
	check(r!=0&&writer.nfds==0,"closes an FD the writer refuses");
	ipcbus_writer_fini(&writer);
	check(open_fds()==before,"keeps the descriptor count when insertion fails");
}

static void test_strict_json(void){
	static const char*invalid[]={"{","","true false","{\"a\":1}junk","  "};
	ipcbus_writer writer;
	const void*data=NULL;
	size_t length=0;
	ipcbus_view view;
	char error[160];
	bool rejected=true;
	for(size_t i=0;i<sizeof(invalid)/sizeof(*invalid);i++){
		ipcbus_writer_init(&writer,NULL,0);
		if(value_parse(&writer,invalid[i],true,error,sizeof(error))!=EINVAL)rejected=false;
		ipcbus_writer_fini(&writer);
	}
	check(rejected,"strict parsing rejects empty, incomplete and trailing JSON");
	ipcbus_writer_init(&writer,NULL,0);
	check(value_parse(&writer," \n{\"a\":1}\t ",true,error,sizeof(error))==0&&
		ipcbus_writer_finish(&writer,&data,&length)==0,
		"strict parsing accepts one JSON value within whitespace");
	view=ipcbus_view_root(data,length,NULL);
	check(ipcbus_view_count(view)==1,"strict parsing keeps the whole object");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	check(value_parse(&writer,"word",false,error,sizeof(error))==0,
		"the command keeps its bare word argument");
	ipcbus_writer_fini(&writer);
}

int busctl_selftest(void){
	ipcbus_writer writer;
	ipcbus_fdset fds;
	ipcbus_view view;
	const void*data;
	size_t length;
	char text[256];
	char path[64];
	char*heap=NULL;
	FILE*stream=NULL;
	int32_t numbers[1];
	int fd,file=-1;
	test_parser_fds();
	test_strict_json();
	if((fd=open("/dev/zero",O_RDONLY|O_CLOEXEC))<0){
		check(false,"opens a descriptor for the SHM formatter test");
		return 1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	check(ipcbus_write_shm(&writer,fd,1048575,1048576,false)==0,"encodes a large SHM value");
	check(ipcbus_writer_finish(&writer,&data,&length)==0,"finishes the large SHM value");
	numbers[0]=fd,fds=(ipcbus_fdset){.fds=numbers,.count=1};
	view=ipcbus_view_root(data,length,&fds);
	heap=value_string(view,-1);
	check(heap&&strlen(heap)>63&&strstr(heap,"\"writable\":false}}")!=NULL,
		"heap SHM output keeps its final brace");
	snprintf(path,sizeof(path),"/tmp/busctl-value-%d",(int)getpid());
	file=open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
	stream=file>=0?fdopen(file,"w+"):NULL;
	if(stream){
		value_print(stream,view,-1);
		check(fflush(stream)==0&&fseek(stream,0,SEEK_SET)==0,"rewinds formatter output");
		memset(text,0,sizeof(text));
		check(fread(text,1,sizeof(text)-1,stream)>0,"reads formatter output");
		check(heap&&!strcmp(text,heap),"CLI SHM output matches the complete heap output");
		fclose(stream);
	}else{
		if(file>=0)close(file);
		check(false,"opens a formatter output stream");
	}
	unlink(path);
	free(heap);
	ipcbus_writer_fini(&writer);
	close(fd);
	printf("busctl selftest: %u passed, %u failed\n",checks,failures);
	return failures?1:0;
}
