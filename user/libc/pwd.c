/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<pwd.h>
#include<errno.h>
#include<stdio.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>

static int copy_field(
	char**cursor,size_t*remaining,const char*value,char**output
){
	size_t length=strlen(value)+1U;
	if(length>*remaining)return ERANGE;
	memcpy(*cursor,value,length);
	*output=*cursor;
	*cursor+=length,*remaining-=length;
	return 0;
}

int getpwuid_r(
	uid_t uid,struct passwd*pwd,char*buf,size_t buflen,
	struct passwd**result
){
	char*line=NULL;
	size_t capacity=0;
	ssize_t length;
	FILE*file;
	int error=0;
	if(!pwd||!result||!buf)return EINVAL;
	memset(pwd,0,sizeof(*pwd));
	*result=NULL;
	if(!(file=fopen("/etc/passwd","r")))return errno?errno:EIO;
	while((length=getline(&line,&capacity,file))>=0){
		char*field[7],*at=line,*colon;
		char*end;
		unsigned long parsed_uid,parsed_gid;
		bool valid=true;
		(void)length;
		for(size_t index=0;index<6;index++){
			colon=strchr(at,':');
			if(!colon){valid=false;break;}
			*colon=0,field[index]=at,at=colon+1;
		}
		if(!valid)continue;
		field[6]=at;
		if((at=strchr(field[6],'\n'))) *at=0;
		errno=0;
		parsed_uid=strtoul(field[2],&end,10);
		if(errno||end==field[2]||*end||parsed_uid!=uid)continue;
		errno=0;
		parsed_gid=strtoul(field[3],&end,10);
		if(errno||end==field[3]||*end)continue;
		{
			char*cursor=buf;
			size_t remaining=buflen;
			error=copy_field(&cursor,&remaining,field[0],&pwd->pw_name);
			if(!error)error=copy_field(
				&cursor,&remaining,field[1],&pwd->pw_passwd
			);
			if(!error)error=copy_field(
				&cursor,&remaining,field[4],&pwd->pw_gecos
			);
			if(!error)error=copy_field(
				&cursor,&remaining,field[5],&pwd->pw_dir
			);
			if(!error)error=copy_field(
				&cursor,&remaining,field[6],&pwd->pw_shell
			);
		}
		if(error)break;
		pwd->pw_uid=uid,pwd->pw_gid=(gid_t)parsed_gid;
		*result=pwd;
		break;
	}
	free(line);
	fclose(file);
	return error;
}
