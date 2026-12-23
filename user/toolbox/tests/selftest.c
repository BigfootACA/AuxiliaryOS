/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../toolbox.h"
#include<stdbool.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

const char*applet_name="toolbox-selftest";

int toolbox_print_help(const char*help){(void)help;return 0;}
int printf_main(int argc,char**argv);

static unsigned failed;

extern void toolbox_write_wrap_start(int fd);
extern unsigned toolbox_write_wrap_calls(void);

static void check(bool ok,const char*message){
	if(!ok){
		failed++;
		fprintf(stderr,"toolbox selftest: FAIL: %s\n",message);
	}
}

static int child_partial_write(void){
	static const char prefix[]="prefix";
	static const char suffix[]="suffix";
	char received[sizeof(prefix)+sizeof(suffix)-1];
	int ends[2];
	size_t written=0,expected;
	int r;
	if(pipe(ends)!=0)return 2;
	if(write(ends[1],prefix,sizeof(prefix)-1)!=(ssize_t)(sizeof(prefix)-1))return 3;
	toolbox_write_wrap_start(ends[1]);
	r=full_write_with_progress(ends[1],suffix,sizeof(suffix)-1,&written);
	if(r>=0||errno!=EAGAIN||!written)return 5;
	expected=sizeof(prefix)-1+written;
	if(read(ends[0],received,expected)!=(ssize_t)expected)return 6;
	if(memcmp(received,prefix,sizeof(prefix)-1)||
	   memcmp(received+sizeof(prefix)-1,suffix,written))return 7;
	close(ends[1]);
	close(ends[0]);
	return 0;
}

static int child_combined_order(void){
	int output[2];
	pid_t child;
	if(pipe(output)!=0)return 2;
	child=fork();
	if(child<0)return 3;
	if(!child){
		char*args[]={"printf","prefix%Z",NULL};
		close(output[0]);
		if(dup2(output[1],STDOUT_FILENO)<0||dup2(output[1],STDERR_FILENO)<0)_exit(4);
		close(output[1]);
		_exit(printf_main(2,args));
	}
	close(output[1]);
	char text[256];
	ssize_t got=read(output[0],text,sizeof(text)-1);
	close(output[0]);
	if(got<0)return 5;
	text[got]=0;
	if(strstr(text,"prefix")>strstr(text,"invalid conversion"))return 6;
	return strstr(text,"prefix")&&strstr(text,"invalid conversion")?0:7;
}

static int child_format_replay(void){
	char*format=malloc(4101);
	char*args[]={"printf",format,NULL};
	int pipefd[2];
	int errpipe[2];
	pid_t reader;
	int saved_error;
	char diagnostic[256];
	ssize_t diagnostic_len;
	if(!format)return 2;
	if(pipe(pipefd)!=0)return 3;
	if(pipe(errpipe)!=0)return 3;
	memset(format,'a',4096);
	format[4096]=0;
	reader=fork();
	if(reader<0)return 4;
	if(!reader){
		/* All of the text once: neither lost nor written again after the error. */
		static char received[4096];
		size_t total=0;
		ssize_t got;
		close(pipefd[1]);
		while((got=read(pipefd[0],received,sizeof(received)))>0){
			for(ssize_t i=0;i<got;i++)
				if(received[i]!='a')_exit(6);
			total+=(size_t)got;
		}
		_exit(!got&&total==4096?0:5);
	}
	close(pipefd[0]);
	if(dup2(pipefd[1],STDOUT_FILENO)<0)return 6;
	close(pipefd[1]);
	if(dup2(errpipe[1],STDERR_FILENO)<0)return 6;
	close(errpipe[1]);
	toolbox_write_wrap_start(STDOUT_FILENO);
	int status;
	if(printf_main(2,args)!=1||toolbox_write_wrap_calls()<2)return 7;
	saved_error=error_output_last_error();
	close(STDOUT_FILENO);
	free(format);
	if(waitpid(reader,&status,0)!=reader||!WIFEXITED(status)||WEXITSTATUS(status))
		return 8;
	diagnostic_len=read(errpipe[0],diagnostic,sizeof(diagnostic));
	close(errpipe[0]);
	if(saved_error!=EAGAIN||diagnostic_len<0||
	   !memmem(diagnostic,(size_t)diagnostic_len,
	    "Resource temporarily unavailable",32))return 9;
	return 0;
}

int toolbox_selftest_main(int argc,char**argv){
	(void)argc;(void)argv;
	int fd=open("/tmp/toolbox-partial",O_RDWR|O_CREAT|O_TRUNC,0600);
	size_t written=0;
	char output[64];
	ssize_t got;
	int r;
	check(fd>=0,"partial-write fixture opens");
	if(fd<0)return 1;
	r=full_write_with_progress(fd,"abcdef",6,&written);
	check(r==0&&written==6,"full_write reports all progress");
	close(fd);
	fd=open("/tmp/toolbox-partial",O_RDONLY);
	check(fd>=0,"partial-write fixture reopens");
	if(fd>=0){
		got=read(fd,output,sizeof(output));
		check(got==6&&!memcmp(output,"abcdef",6),"successful write is not replayed");
		close(fd);
	}
	unlink("/tmp/toolbox-partial");
	fd=fork();
	check(fd>=0,"partial-write child starts");
	if(fd==0)_exit(child_partial_write());
	if(fd>0){
		int status;
		check(waitpid(fd,&status,0)==fd&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		      "short write reports its committed prefix");
	}
	fd=fork();
	check(fd>=0,"combined-order child starts");
	if(fd==0)_exit(child_combined_order());
	if(fd>0){
		int status;
		check(waitpid(fd,&status,0)==fd&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		      "stdout prefix precedes its formatter diagnostic");
	}
	fd=fork();
	check(fd>=0,"partial-flush child starts");
	if(fd==0)_exit(child_format_replay());
	if(fd>0){
		int status;
		check(waitpid(fd,&status,0)==fd&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		      "failed partial flush reports its normal error");
	}
	if(failed){
		fprintf(stderr,"toolbox selftest: %u failure(s)\n",failed);
		return 1;
	}
	puts("toolbox selftest: all checks passed");
	return 0;
}
