/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static int match_id(char**field,uint32_t uid){
	char*p=*field;
	uint32_t id=0;
	if(*p<'0'||*p>'9')return -EIO;
	do{
		unsigned digit=*p++-'0';
		if(id>(UINT32_MAX-digit)/10)return -EIO;
		id=id*10+digit;
	}while(*p>='0'&&*p<='9');
	if(*p!=':')return -EIO;
	*field=p+1;
	return id==uid?-EEXIST:0;
}

static int check_file(const char*path,uint32_t uid,int passwd){
	FILE*f=fopen(path,"r");
	char line[1024];
	int r=0;
	if(!f)return -errno;
	while(fgets(line,sizeof(line),f)){
		if(!strchr(line,'\n')&&!feof(f)){r=-EIO;break;}
		if(*line=='#'||*line=='\n')continue;
		char*p=strchr(line,':');
		if(!p||!(p=strchr(p+1,':'))){r=-EIO;break;}
		p++;
		if((r=match_id(&p,uid))||(passwd&&(r=match_id(&p,uid))))break;
	}
	if(ferror(f))r=-EIO;
	fclose(f);
	return r;
}

int user_uid_available(uint32_t uid){
	int r=check_file("/etc/passwd",uid,1);
	return r?r:check_file("/etc/group",uid,0);
}
