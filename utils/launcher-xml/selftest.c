/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"launcher-apps.h"
#include<mxml.h>
#include<errno.h>
#include<fcntl.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<unistd.h>

extern ssize_t __real_read(int fd,void*buf,size_t size);
extern int __real_open(const char*path,int flags,...);
extern int __real_close(int fd);
extern void*__real_malloc(size_t size);
extern void*__real_realloc(void*ptr,size_t size);

static int feed=-1,watched=-1,opens,closes,read_error,close_error,callback_errno,eof_errno;
static size_t chunk,position,cut=SIZE_MAX,allocation_limit=SIZE_MAX;
static unsigned failures,interrupts,reads;
static unsigned allocation_failures,error_callbacks;

static void clobber_errno(const char*message){
	(void)message;
	error_callbacks++;
	errno=callback_errno;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	fprintf(stderr,"FAIL: %s\n",message);
}

int __wrap_open(const char*path,int flags,...){
	mode_t mode=0;
	if(!strcmp(path,"/test/entry.xml")){
		watched=dup(feed);
		if(watched>=0)opens++;
		return watched;
	}
	if(flags&O_CREAT){
		va_list args;
		va_start(args,flags);
		mode=(mode_t)va_arg(args,int);
		va_end(args);
	}
	return __real_open(path,flags,mode);
}

int __wrap_close(int fd){
	int result=__real_close(fd);
	if(fd==watched){
		closes++;
		watched=-1;
		if(close_error){errno=close_error;return -1;}
	}
	return result;
}

ssize_t __wrap_read(int fd,void*buf,size_t size){
	ssize_t result;
	if(fd!=watched)return __real_read(fd,buf,size);
	reads++;
	if(interrupts){interrupts--;errno=EINTR;return -1;}
	if(position>=cut){errno=read_error;return read_error?-1:0;}
	if(size>cut-position)size=cut-position;
	if(chunk&&size>chunk)size=chunk;
	result=__real_read(fd,buf,size);
	if(result>0)position+=(size_t)result;
	if(!result)errno=eof_errno;
	return result;
}

void*__wrap_malloc(size_t size){
	if(size>=allocation_limit){allocation_failures++;errno=ENOMEM;return NULL;}
	return __real_malloc(size);
}

void*__wrap_realloc(void*ptr,size_t size){
	if(size>=allocation_limit){allocation_failures++;errno=ENOMEM;return NULL;}
	return __real_realloc(ptr,size);
}

static void prepare(const char*text,bool pipe_input){
	int fds[2];
	if(pipe_input){
		if(pipe(fds)||write(fds[1],text,strlen(text))!=(ssize_t)strlen(text))exit(2);
		close(fds[1]);
		feed=fds[0];
	}else{
		feed=memfd_create("launcher-xml",MFD_CLOEXEC);
		if(feed<0||write(feed,text,strlen(text))!=(ssize_t)strlen(text)||
			lseek(feed,0,SEEK_SET))exit(2);
	}
	chunk=position=reads=interrupts=allocation_failures=0;
	cut=allocation_limit=SIZE_MAX;
	read_error=close_error=eof_errno=0;
}

static void finish(desktop_shell_launcher_apps*apps){
	allocation_limit=SIZE_MAX;
	close(feed);
	feed=-1;
	desktop_shell_launcher_apps_clear(apps);
	check(watched==-1&&opens==closes,"every parser outcome closes its input descriptor");
}

int main(void){
	static const char entry[]=
		"<application><name>文件</name><exec>/bin/true</exec></application>";
	desktop_shell_launcher_apps apps={0};
	for(unsigned pipe_input=0;pipe_input<2;pipe_input++)
	for(unsigned amount=1;amount<=3;amount+=2){
		prepare(entry,pipe_input);
		chunk=amount;
		interrupts=1;
		check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")==0&&
			apps.count==1&&!strcmp(apps.items[0].name,"文件")&&reads>10,
			"one/three-byte pipe and memfd reads retry EINTR and retain UTF-8");
		finish(&apps);
	}
	for(unsigned error=0;error<2;error++){
		prepare(entry,false);
		cut=24;
		read_error=error?EIO:0;
		check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")<0&&
			errno==EINVAL&&!apps.count,
			"early EOF and read errors reject a truncated manifest as EINVAL");
		finish(&apps);
	}
	for(unsigned complete=0;complete<2;complete++){
		prepare(entry,false);
		cut=complete?strlen(entry):0;
		read_error=EIO;
		check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")<0&&
			errno==EINVAL&&!apps.count,
			"fatal read errors reject even a complete parsed tree");
		finish(&apps);
	}
	for(unsigned i=0;i<3;i++){
		static const int errors[]={0,EINTR,EAGAIN};
		prepare(entry,false);
		cut=strlen(entry);
		read_error=EIO;
		callback_errno=errors[i];
		error_callbacks=0;
		mxmlSetErrorCallback(clobber_errno);
		check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")<0&&
			errno==EINVAL&&!apps.count&&error_callbacks>0,
			"an error callback cannot turn a fatal read into clean EOF");
		mxmlSetErrorCallback(NULL);
		finish(&apps);
	}
	prepare(entry,false);
	eof_errno=EIO;
	check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")==0&&apps.count==1,
		"clean EOF succeeds even when the reader leaves an unrelated errno");
	finish(&apps);
	prepare(entry,false);
	close_error=EIO;
	check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")==0&&apps.count==1,
		"a read-only close failure preserves the existing successful-parse policy");
	finish(&apps);
	prepare("",false);
	check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")<0&&
		errno==EINVAL&&!apps.count,"an empty read does not add an application");
	finish(&apps);
	prepare("<application><name></application>",false);
	close_error=EIO;
	check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")<0&&
		errno==EINVAL&&!apps.count,"close errors do not hide a malformed XML result");
	finish(&apps);
	{
		static const char prefix[]="<application><name>";
		static const char suffix[]="</name><exec>/bin/large</exec></application>";
		size_t size=262144;
		char*large=malloc(size);
		if(!large)exit(2);
		memset(large,'x',size);
		memcpy(large,prefix,sizeof(prefix)-1);
		memcpy(large+size-sizeof(suffix),suffix,sizeof(suffix));
		prepare(large,false);
		check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")==0&&apps.count==1,
			"the oversized manifest is valid without allocation injection");
		finish(&apps);
		prepare(large,false);
		free(large);
		allocation_limit=4096;
		check(desktop_shell_launcher_apps_load(&apps,"/test/entry.xml")<0&&
			errno==EINVAL&&!apps.count&&allocation_failures>0,
			"oversized XML allocation failure adds no partial entry");
		finish(&apps);
	}
	check(desktop_shell_launcher_apps_load(&apps,"/no-such-launcher-entry")<0&&
		errno==ENOENT&&!apps.count,"open errors retain their errno");
	printf("launcher XML: %u failed\n",failures);
	return failures?1:0;
}
