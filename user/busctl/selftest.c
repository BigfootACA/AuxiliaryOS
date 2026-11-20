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

// value_string with fd as the view's descriptors 0 and 1, its SHM values saved as busctl does
static void print_with_fd(const void*data,size_t length,int fd){
	int32_t numbers[2]={fd,fd};
	ipcbus_fdset fds={.fds=numbers,.count=2};
	free(value_string(ipcbus_view_root(data,length,&fds),-1));
}

static bool file_is(const char*path,const char*text){
	char buffer[64]={0};
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t n=fd>=0?read(fd,buffer,sizeof(buffer)-1):-1;
	if(fd>=0)close(fd);
	return n==(ssize_t)strlen(text)&&!memcmp(buffer,text,(size_t)n);
}

static void test_shm_out(void){
	static const char bytes[]="DSDT table bytes";
	char source[64],output[64];
	/* Off the stack: three writers push the inlined self test past the stack limit. */
	static ipcbus_writer one,two,none;
	const void*data=NULL,*single=NULL;
	size_t length=0,single_length=0;
	int fd,old;
	snprintf(source,sizeof(source),"/tmp/busctl-shm-source-%d",(int)getpid());
	snprintf(output,sizeof(output),"/tmp/busctl-shm-output-%d",(int)getpid());
	fd=open(source,O_CREAT|O_RDWR|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0||write(fd,bytes,sizeof(bytes)-1)!=(ssize_t)sizeof(bytes)-1){
		check(false,"creates the SHM source file");
		if(fd>=0)close(fd);
		unlink(source);
		return;
	}
	ipcbus_writer_init(&one,NULL,0);
	ipcbus_writer_init(&two,NULL,0);
	ipcbus_writer_init(&none,NULL,0);
	value_shm_out=output;
	unlink(output);
	check(!ipcbus_write_shm(&one,0,0,sizeof(bytes)-1,false)&&
		!ipcbus_writer_finish(&one,&single,&single_length),"encodes one SHM value");
	print_with_fd(single,single_length,fd);
	check(!value_shm_finish()&&file_is(output,bytes),"--shm-out writes the SHM value's bytes");
	old=open(output,O_WRONLY|O_TRUNC|O_CLOEXEC);
	check(old>=0&&write(old,"an older and longer file",24)==24,"leaves an older file in place");
	if(old>=0)close(old);
	print_with_fd(single,single_length,fd);
	check(!value_shm_finish()&&file_is(output,bytes),"--shm-out replaces an existing file whole");
	check(!ipcbus_write_array_begin(&two)&&!ipcbus_write_shm(&two,0,0,4,false)&&
		!ipcbus_write_shm(&two,0,4,4,false)&&!ipcbus_write_array_end(&two)&&
		!ipcbus_writer_finish(&two,&data,&length),"encodes two SHM values");
	print_with_fd(data,length,fd);
	check(value_shm_finish()<0&&errno==E2BIG,"a reply with two SHM values fails --shm-out");
	check(!ipcbus_write_int(&none,1)&&!ipcbus_writer_finish(&none,&data,&length),
		"encodes a reply without SHM");
	print_with_fd(data,length,fd);
	check(value_shm_finish()<0&&errno==ENOENT,"a reply without an SHM value fails --shm-out");
	value_shm_out="/nonexistent-busctl-directory/table";
	print_with_fd(single,single_length,fd);
	check(value_shm_finish()<0&&errno==ENOENT,"an unwritable --shm-out destination fails the command");
	value_shm_out=NULL;
	ipcbus_writer_fini(&none);
	ipcbus_writer_fini(&two);
	ipcbus_writer_fini(&one);
	close(fd);
	unlink(source);
	unlink(output);
}

static void test_json_record(void){
	int saved=dup(STDOUT_FILENO);
	char output[256]={0};
	int pipefd[2]={-1,-1};
	ssize_t length;
	unsigned writes;
	check(saved>=0&&pipe(pipefd)==0,"opens output capture for JSON record");
	if(saved<0||pipefd[1]<0)return;
	fflush(stdout);
	check(dup2(pipefd[1],STDOUT_FILENO)>=0,"captures JSON record output");
	fflush(stdout);
	busctl_test_record_writes_reset();
	check(busctl_test_json_answer()==0,"formats one JSON answer record");
	writes=busctl_test_record_writes();
	fflush(stdout);
	check(dup2(saved,STDOUT_FILENO)>=0,"restores selftest output");
	close(saved);
	close(pipefd[1]);
	length=read(pipefd[0],output,sizeof(output)-1);
	close(pipefd[0]);
	check(length>0,"reads the JSON record");
	check(!strcmp(output,"{\"value\":{\"record\":\"kept beside logs\"}}\n"),
		"JSON envelope and value remain one record");
	check(writes==1,"JSON record does not fragment around console records");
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
	test_shm_out();
	test_json_record();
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
