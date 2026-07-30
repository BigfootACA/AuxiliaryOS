/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

int tee_main(int argc,char**argv){
	bool append=false,ignore_interrupt=false;
	int i=1,status=0,*fds,outputs,j;
	char buf[2048];
	ssize_t got;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int n;
		if(option_end(argv[i])){i++;break;}
		for(n=1;argv[i][n];n++){
			if(argv[i][n]=='a')append=true;
			else if(argv[i][n]=='i')ignore_interrupt=true;
			else{error_msg("invalid option -- '%c'",argv[i][n]);return 1;}
		}
		i++;
	}
	if(ignore_interrupt)signal(SIGINT,SIG_IGN);
	outputs=argc-i;
	if(!(fds=malloc((size_t)(outputs+1)*sizeof(*fds)))){
		perror_msg(NULL);return 1;
	}
	fds[0]=1;
	for(j=0;j<outputs;j++){
		fds[j+1]=open(
			argv[i+j],O_WRONLY|O_CREAT|(append?O_APPEND:O_TRUNC),0666
		);
		if(fds[j+1]<0){perror_msg(argv[i+j]);status=1;}
	}
	for(;;){
		got=read(0,buf,sizeof(buf));
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		for(j=0;j<=outputs;j++)if(fds[j]>=0&&full_write(fds[j],buf,(size_t)got)<0){
			perror_msg(j?argv[i+j-1]:"standard output");
			status=1;
			if(j)close(fds[j]);
			fds[j]=-1;
		}
	}
	if(got<0){perror_msg(NULL);status=1;}
	for(j=1;j<=outputs;j++)if(fds[j]>=0&&close(fds[j])<0){
		perror_msg(argv[i+j-1]);status=1;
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

static int reverse_file(const char*path){
	char*buf;
	size_t len,start=0,i;
	buf=read_all(path,&len);
	if(!buf)return -1;
	for(i=0;i<len;i++)if(buf[i]=='\n'){
		if(reverse_line((unsigned char*)buf+start,i-start)<0)goto output_fail;
		if(full_write(1,"\n",1)<0)goto output_fail;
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
	int i=1,status=0;
	if(i<argc&&option_end(argv[i]))i++;
	else if(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		error_msg("invalid option -- '%s'",argv[i]);return 1;
	}
	if(i==argc){
		int result=reverse_file(NULL);
		if(result<0){perror_msg(result==-2?"standard output":NULL);return 1;}
		return 0;
	}
	for(;i<argc;i++){
		int result=reverse_file(argv[i]);
		if(result<0){
			perror_msg(result==-2?"standard output":argv[i]);status=1;
			if(result==-2)break;
		}
	}
	return status;
}
