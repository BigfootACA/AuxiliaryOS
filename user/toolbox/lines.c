/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

typedef enum tee_error_mode{
	TEE_ERROR_DEFAULT,
	TEE_ERROR_WARN,
	TEE_ERROR_WARN_NOPIPE,
	TEE_ERROR_EXIT,
	TEE_ERROR_EXIT_NOPIPE,
}tee_error_mode;

static int tee_error_mode_parse(const char*value,tee_error_mode*mode){
	if(!value||!strcmp(value,"warn-nopipe"))*mode=TEE_ERROR_WARN_NOPIPE;
	else if(!strcmp(value,"warn"))*mode=TEE_ERROR_WARN;
	else if(!strcmp(value,"exit"))*mode=TEE_ERROR_EXIT;
	else if(!strcmp(value,"exit-nopipe"))*mode=TEE_ERROR_EXIT_NOPIPE;
	else{error_msg("invalid output error mode '%s'",value);return -1;}
	return 0;
}

int tee_main(int argc,char**argv){
	static const struct option long_options[]={
		{"output-error",optional_argument,NULL,1},
		{NULL,0,NULL,0},
	};
	bool append=false,ignore_interrupt=false;
	tee_error_mode error_mode=TEE_ERROR_DEFAULT;
	int option,status=0,*fds,outputs,j;
	char buf[2048];
	ssize_t got;
	optind=0;
	while((option=getopt_long(argc,argv,"aip",long_options,NULL))!=-1)switch(option){
		case 'a':append=true;break;
		case 'i':ignore_interrupt=true;break;
		case 'p':error_mode=TEE_ERROR_WARN_NOPIPE;break;
		case 1:
			if(tee_error_mode_parse(optarg,&error_mode)<0)return 1;
			break;
		default:return 1;
	}
	if(ignore_interrupt&&signal(SIGINT,SIG_IGN)==SIG_ERR){perror_msg(NULL);return 1;}
	if(error_mode!=TEE_ERROR_DEFAULT&&signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		perror_msg(NULL);return 1;
	}
	outputs=argc-optind;
	if(!(fds=malloc((size_t)(outputs+1)*sizeof(*fds)))){
		perror_msg(NULL);return 1;
	}
	fds[0]=1;
	for(j=0;j<outputs;j++){
		fds[j+1]=open(
			argv[optind+j],O_WRONLY|O_CREAT|(append?O_APPEND:O_TRUNC),0666
		);
		if(fds[j+1]<0){perror_msg(argv[optind+j]);status=1;}
	}
	for(;;){
		got=read(0,buf,sizeof(buf));
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		for(j=0;j<=outputs;j++)if(fds[j]>=0&&full_write(fds[j],buf,(size_t)got)<0){
			bool pipe=errno==EPIPE;
			bool diagnose=error_mode==TEE_ERROR_WARN||error_mode==TEE_ERROR_EXIT||
				!pipe;
			bool quit=error_mode==TEE_ERROR_EXIT||
				(error_mode==TEE_ERROR_EXIT_NOPIPE&&!pipe);
			if(diagnose){
				perror_msg(j?argv[optind+j-1]:"standard output");
				status=1;
			}
			if(j)close(fds[j]);
			fds[j]=-1;
			if(quit)goto done;
		}
		if(error_mode==TEE_ERROR_WARN_NOPIPE||error_mode==TEE_ERROR_EXIT_NOPIPE){
			for(j=0;j<=outputs&&fds[j]<0;j++);
			if(j>outputs)goto done;
		}
	}
	if(got<0){perror_msg(NULL);status=1;}
	done:
	for(j=1;j<=outputs;j++)if(fds[j]>=0&&close(fds[j])<0){
		perror_msg(argv[optind+j-1]);status=1;
	}
	free(fds);
	return status;
}

static size_t utf8_start(const unsigned char*line,size_t end){
	size_t start=end-1,need;
	unsigned char lead;
	if((line[start]&0xc0)!=0x80)return start;
	while(start>0&&(line[start]&0xc0)==0x80&&end-start<=4)start--;
	lead=line[start];
	if((lead&0xe0)==0xc0)need=2;
	else if((lead&0xf0)==0xe0)need=3;
	else if((lead&0xf8)==0xf0)need=4;
	else return end-1;
	return end-start==need?start:end-1;
}

static int reverse_line(const unsigned char*line,size_t len){
	unsigned char*out;
	size_t at=0,end=len;
	if(!len)return 0;
	if(!(out=malloc(len))){errno=ENOMEM;return -1;}
	while(end){
		size_t start=utf8_start(line,end);
		memcpy(out+at,line+start,end-start);
		at+=end-start;
		end=start;
	}
	if(full_write(1,out,len)<0){free(out);return -1;}
	free(out);
	return 0;
}

static int reverse_file(const char*path,unsigned char delimiter){
	char*buf;
	size_t len,start=0,i;
	buf=read_all(path,&len);
	if(!buf)return -1;
	for(i=0;i<len;i++)if((unsigned char)buf[i]==delimiter){
		if(reverse_line((unsigned char*)buf+start,i-start)<0)goto output_fail;
		if(full_write(1,&delimiter,1)<0)goto output_fail;
		start=i+1;
	}
	if(start<len&&reverse_line((unsigned char*)buf+start,len-start)<0)goto output_fail;
	free(buf);
	return 0;
output_fail:
	free(buf);
	return -2;
}

int rev_main(int argc,char**argv){
	bool parsing=true,help=false;
	unsigned char delimiter='\n';
	char**files;
	size_t file_count=0;
	int status=0;
	if(!(files=calloc((size_t)argc,sizeof(*files)))){perror_msg(NULL);return 1;}
	for(int i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){files[file_count++]=arg;continue;}
		for(int at=1;arg[at];at++){
			if(arg[at]=='0')delimiter='\0';
			else if(arg[at]=='h')help=true;
			else{
				error_msg("invalid option -- '%c'",arg[at]);
				free(files);
				return 1;
			}
		}
	}
	if(help){free(files);return toolbox_print_help("rev")<0?1:0;}
	if(!file_count){
		int result=reverse_file(NULL,delimiter);
		if(result<0){perror_msg(result==-2?"standard output":NULL);free(files);return 1;}
		free(files);
		return 0;
	}
	for(size_t i=0;i<file_count;i++){
		int result=reverse_file(files[i],delimiter);
		if(result<0){
			perror_msg(result==-2?"standard output":files[i]);status=1;
			if(result==-2)break;
		}
	}
	free(files);
	return status;
}
