/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

typedef struct range_options{
	bool bytes;
	bool from_start;
	bool all_but_last;
	bool follow;
	int headers;
	char delimiter;
	unsigned long long count;
	double sleep_seconds;
	pid_t*pids;
	size_t pid_count;
}range_options;

typedef struct tail_follower{
	const char*path;
	int fd;
}tail_follower;

typedef struct tail_task{
	int64_t pid,ppid,pgid,sid;
	int32_t state,reserved;
	char name[32];
}tail_task;

static bool range_quantity(const char*text,unsigned long long*out){
	static const char prefixes[]="KMGTPEZYRQ";
	const unsigned long long maximum=~0ULL;
	char*end;
	unsigned long long value,factor=1;
	const char*prefix;
	unsigned power=0;
	if(!text||!isdigit((unsigned char)*text))return false;
	errno=0;
	value=strtoull(text,&end,10);
	if(errno)return false;
	if(!*end){*out=value;return true;}
	if(!strcmp(end,"b"))factor=512;
	else if(!strcmp(end,"kB"))factor=1000;
	else{
		prefix=strchr(prefixes,*end);
		if(!prefix)return false;
		power=(unsigned)(prefix-prefixes)+1;
		if(!end[1])factor=1024;
		else if(!strcmp(end+1,"B"))factor=1000;
		else if(!strcmp(end+1,"iB"))factor=1024;
		else return false;
		for(unsigned at=1;at<power;at++){
			if(factor>maximum/(end[1]=='B'?1000:1024))return false;
			factor*=end[1]=='B'?1000:1024;
		}
	}
	if(value>maximum/factor)return false;
	*out=value*factor;
	return true;
}

static int parse_range_value(const char*arg,range_options*options,bool head){
	const char*p=arg;
	if(*p=='+'){options->from_start=true;p++;}
	else if(*p=='-'){
		if(head)options->all_but_last=true;
		p++;
	}
	if(!range_quantity(p,&options->count)){
		error_msg("invalid number of %s: '%s'",options->bytes?"bytes":"lines",arg);
		return -1;
	}
	return 0;
}

static bool range_decimal(const char*text,double*out){
	const char*p=text;
	double value=0.0,scale=0.1;
	bool digit=false;
	if(!text||!*text)return false;
	while(isdigit((unsigned char)*p)){
		value=value*10.0+(double)(*p++-'0');digit=true;
	}
	if(*p=='.'){
		p++;
		while(isdigit((unsigned char)*p)){
			value+=(double)(*p++-'0')*scale;scale/=10.0;digit=true;
		}
	}
	if(!digit||*p)return false;
	*out=value;
	return true;
}

static int parse_range(
	int argc,char**argv,range_options*options,bool head,char**files,size_t*file_count
){
	bool parsing=true;
	int i;
	options->count=10;
	options->delimiter='\n';
	options->sleep_seconds=1.0;
	for(i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){files[(*file_count)++]=arg;continue;}
		if(isdigit((unsigned char)arg[1])){
			options->bytes=false;
			options->from_start=options->all_but_last=false;
			if(parse_range_value(arg+1,options,head)<0)return -1;
			continue;
		}
		for(int at=1;arg[at];at++){
			const char*value;
			if(!head&&arg[at]=='f'){options->follow=true;continue;}
			if(arg[at]=='q'){options->headers=-1;continue;}
			if(arg[at]=='v'){options->headers=1;continue;}
			if(arg[at]=='z'){options->delimiter='\0';continue;}
			if(!head&&(arg[at]=='P'||arg[at]=='s')){
				long long pid;
				if(arg[at+1])value=arg+at+1;
				else if(++i<argc)value=argv[i];
				else{
					error_msg("option requires an argument -- '%c'",arg[at]);
					return -1;
				}
				if(arg[at]=='P'){
					if(!parse_ll(value,&pid)||pid<=0){
						error_msg("invalid PID '%s'",value);return -1;
					}
					options->pids[options->pid_count++]=(pid_t)pid;
				}else if(!range_decimal(value,&options->sleep_seconds)){
					error_msg("invalid number of seconds: '%s'",value);return -1;
				}
				break;
			}
			if(arg[at]!='n'&&arg[at]!='c'){
				error_msg("invalid option -- '%c'",arg[at]);return -1;
			}
			options->bytes=arg[at]=='c';
			options->from_start=options->all_but_last=false;
			if(arg[at+1])value=arg+at+1;
			else if(++i<argc)value=argv[i];
			else{error_msg("option requires an argument -- '%c'",arg[at]);return -1;}
			if(parse_range_value(value,options,head)<0)return -1;
			break;
		}
	}
	return 0;
}

static size_t line_offset(
	const char*buf,size_t len,unsigned long long line,char delimiter
){
	size_t i=0;
	if(line<=1)return 0;
	while(i<len){
		if(buf[i++]==delimiter&&--line==1)return i;
	}
	return len;
}

static size_t tail_offset(
	const char*buf,size_t len,unsigned long long lines,char delimiter
){
	size_t i=len;
	if(lines==0)return len;
	if(i&&buf[i-1]==delimiter)i--;
	while(i>0){
		i--;
		if(buf[i]==delimiter&&--lines==0)return i+1;
	}
	return 0;
}

static int head_range(const char*buf,size_t len,const range_options*options){
	size_t start=0,end=len,i;
	if(options->bytes){
		if(options->from_start)start=MIN(len,options->count?options->count-1:0);
		else if(options->all_but_last)end=options->count>len?0:len-(size_t)options->count;
		else end=MIN(len,(size_t)options->count);
	}else if(options->from_start)
		start=line_offset(buf,len,options->count,options->delimiter);
	else if(options->all_but_last){
		end=tail_offset(buf,len,options->count,options->delimiter);
	}else{
		unsigned long long left=options->count;
		end=0;
		for(i=0;i<len&&left;i++)if(buf[i]==options->delimiter)left--,end=i+1;
		if(left)end=len;
	}
	return end>start?full_write(1,buf+start,end-start):0;
}

/*
 * The common head forms have a finite prefix (or a simple prefix to skip),
 * so they must not use read_all(): character devices such as /dev/zero and
 * pipes need to produce their first N bytes without waiting for end of file.
 * Keep the whole-file path only for the "all but the last N" forms, which
 * inherently need a trailing window.
 */
static int head_stream(const char*path,const range_options*options){
	unsigned long long left=options->count;
	unsigned long long skip=options->from_start?(left?left-1:0):0;
	char buffer[2048];
	int fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);
	int result=0;
	bool done=!options->from_start&&left==0;
	if(fd<0)return -1;
	while(!done){
		char*output=buffer;
		size_t length,start=0;
		ssize_t got=read(fd,buffer,sizeof(buffer));
		if(got<0&&errno==EINTR)continue;
		if(got<0){result=-1;break;}
		if(got==0)break;
		length=(size_t)got;
		if(options->bytes){
			if(options->from_start){
				start=(size_t)MIN((unsigned long long)length,skip);
				skip-=start;
				output+=start,length-=start;
			}else{
				length=(size_t)MIN((unsigned long long)length,left);
				left-=length;
				done=left==0;
			}
		}else if(options->from_start){
			while(start<length&&skip){
				if(buffer[start++]==options->delimiter)skip--;
			}
			output+=start,length-=start;
		}else{
			for(size_t at=0;at<length;at++)if(buffer[at]==options->delimiter&&!--left){
				length=at+1,done=true;
				break;
			}
		}
		if(length&&full_write(1,output,length)<0){result=-2;break;}
	}
	if(fd!=0&&close(fd)<0&&result==0)result=-1;
	return result;
}

static int tail_range(const char*buf,size_t len,const range_options*options){
	size_t start;
	if(options->bytes){
		if(options->from_start)start=MIN(len,options->count?options->count-1:0);
		else start=options->count>len?0:len-(size_t)options->count;
	}else if(options->from_start)
		start=line_offset(buf,len,options->count,options->delimiter);
	else start=tail_offset(buf,len,options->count,options->delimiter);
	return start<len?full_write(1,buf+start,len-start):0;
}

static int tail_header(const char*path,bool leading_newline){
	return printf("%s==> %s <==\n",leading_newline?"\n":"",
		!path||!strcmp(path,"-")?"standard input":path)<0?-1:0;
}

static bool tail_watched_processes_alive(const range_options*options){
	static tail_task tasks[128];
	intn_t count;
	if(!options->pid_count)return true;
	count=syscall(65537,(uintn_t)tasks,ARRAY_SIZE(tasks));
	if(count>=0){
		for(size_t watched=0;watched<options->pid_count;watched++)
			for(intn_t at=0;at<count;at++)
				if(tasks[at].pid==options->pids[watched]&&tasks[at].state<6)return true;
		return false;
	}
	for(size_t at=0;at<options->pid_count;at++){
		if(kill(options->pids[at],0)==0||errno!=ESRCH)return true;
	}
	return false;
}

static int tail_sleep(double seconds){
	while(seconds>0.0){
		double part=MIN(seconds,3600.0);
		unsigned usec=(unsigned)(part*1000000.0);
		if(!usec)usec=1;
		if(usleep(usec)<0&&errno!=EINTR)return -1;
		seconds-=part;
	}
	return 0;
}

static int follow_tail(
	tail_follower*followers,size_t count,const range_options*options,int status
){
	char buffer[2048];
	size_t active=0,last=count;
	for(size_t at=0;at<count;at++)if(followers[at].fd>=0)active++;
	while(active){
		for(size_t at=0;at<count;at++)if(followers[at].fd>=0){
			for(;;){
				ssize_t length;
				length=read(followers[at].fd,buffer,sizeof(buffer));
				if(length<0&&errno==EINTR)continue;
				if(length<0){
					perror_msg(followers[at].path);status=1;
					if(followers[at].fd)close(followers[at].fd);
					followers[at].fd=-1;active--;break;
				}
				if(!length)break;
				if(options->headers>=0&&count>1&&last!=at&&
				   tail_header(followers[at].path,true)<0){
					perror_msg("standard output");return 1;
				}
				if(full_write(1,buffer,(size_t)length)<0){
					perror_msg("standard output");return 1;
				}
				last=at;
			}
		}
		if(!tail_watched_processes_alive(options))break;
		if(tail_sleep(options->sleep_seconds)<0){perror_msg(NULL);return 1;}
	}
	for(size_t at=0;at<count;at++)
		if(followers[at].fd>0)close(followers[at].fd);
	return status;
}

static int range_main(int argc,char**argv,bool head){
	range_options options={0};
	tail_follower*followers=NULL;
	char**files;
	size_t count=0;
	int status=0;
	if(!(files=calloc((size_t)argc+1,sizeof(*files)))||
	   !(options.pids=calloc((size_t)argc+1,sizeof(*options.pids)))){
		perror_msg(NULL);free(files);free(options.pids);return 1;
	}
	if(parse_range(argc,argv,&options,head,files,&count)<0){
		free(files);free(options.pids);return 1;
	}
	if(!count)files[count++]=NULL;
	if(options.follow&&!(followers=calloc(count,sizeof(*followers)))){
		perror_msg(NULL);free(files);free(options.pids);return 1;
	}
	for(size_t at=0;at<count;at++)if(followers)followers[at].fd=-1;
	for(size_t at=0;at<count;at++){
		char*buf;
		size_t len;
		const char*path=files[at];
		if(options.headers>0||(options.headers==0&&count>1))
			if(tail_header(path,at!=0)<0){status=1;break;}
		if(head&&!options.all_but_last){
			int result=head_stream(path,&options);
			if(result<0){
				perror_msg(result==-2?"standard output":path);status=1;
				if(result==-2)break;
			}
			continue;
		}
		buf=read_all(path,&len);
		if(!buf){perror_msg(path);status=1;continue;}
		if((head?head_range(buf,len,&options):tail_range(buf,len,&options))<0){
			perror_msg(path);status=1;
		}
		free(buf);
		if(followers){
			followers[at].path=path;
			followers[at].fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);
			if(followers[at].fd<0){perror_msg(path);status=1;continue;}
			if(followers[at].fd>0&&lseek(followers[at].fd,0,SEEK_END)<0){
				perror_msg(path);close(followers[at].fd);followers[at].fd=-1;status=1;
			}
		}
	}
	if(options.pid_count&&!options.follow)
		error_msg("warning: PID ignored; --pid is useful only when following");
	if(followers)status=follow_tail(followers,count,&options,status);
	free(followers);
	free(files);
	free(options.pids);
	return status;
}

int head_main(int argc,char**argv){
	return range_main(argc,argv,true);
}

int tail_main(int argc,char**argv){
	return range_main(argc,argv,false);
}
