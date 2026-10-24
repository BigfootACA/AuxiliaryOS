/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"logd.h"
#include<ctype.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<cJSON.h>

static char*word(char**text){
	char*s=*text,*end=strchr(s,' ');
	if(!end||end==s)return NULL;
	*end=0,*text=end+1;
	return s;
}

static bool timestamp(const char*s,uint64_t*out){
	struct tm tm={0};
	int year,month,used=0;
	if(sscanf(s,"%4d-%2d-%2dT%2d:%2d:%2d%n",&year,&month,&tm.tm_mday,
		&tm.tm_hour,&tm.tm_min,&tm.tm_sec,&used)!=6||used!=19||month<1||month>12||
		tm.tm_mday<1||tm.tm_mday>31||tm.tm_hour<0||tm.tm_hour>23||
		tm.tm_min<0||tm.tm_min>59||tm.tm_sec<0||tm.tm_sec>59)return false;
	tm.tm_year=year-1900,tm.tm_mon=month-1;
	const char*end=s+used;
	unsigned micros=0,scale=100000;
	if(*end=='.'){
		end++;
		if(!isdigit((unsigned char)*end))return false;
		while(isdigit((unsigned char)*end)){
			micros+=(*end++-'0')*scale;
			scale/=10;
		}
	}
	int offset=0;
	if(*end=='Z')end++;
	else if(*end=='+'||*end=='-'){
		int sign=*end++=='+'?1:-1,h,m,n=0;
		if(sscanf(end,"%2d:%2d%n",&h,&m,&n)!=2||n!=5||h<0||h>23||m<0||m>59)return false;
		offset=sign*(h*3600+m*60),end+=n;
	}else return false;
	if(*end)return false;
	time_t seconds=timegm(&tm)-offset;
	if(seconds<0)return false;
	*out=(uint64_t)seconds*1000000+micros;
	return true;
}

int logd_syslog(logd*d,const char*line,const struct ucred*who){
	aux_log_record*r=calloc(1,sizeof(*r));
	char*copy=NULL,*p,*tag,*pid=NULL,*host=NULL,*msgid=NULL,*data=NULL;
	cJSON*fields=NULL;
	int result=-EINVAL;
	if(!r)return -ENOMEM;
	if(!(copy=strdup(line))){result=-ENOMEM;goto out;}
	p=copy;
	if(*p++!='<')goto out;
	char*end;
	unsigned long pri=strtoul(p,&end,10);
	if(end==p||*end!='>'||pri>191)goto out;
	p=end+1;
	r->level=pri&7,r->facility=pri>>3;
	logd_identity(r,who->pid,who->pid,who->uid,who->gid);
	strcpy(r->source,"syslog");
	if(!strncmp(p,"1 ",2)){
		p+=2;
		char*stamp=word(&p);
		if(!stamp||(strcmp(stamp,"-")&&!timestamp(stamp,&r->realtime)))goto out;
		if(!(host=word(&p))||!(tag=word(&p))||!(pid=word(&p))||!(msgid=word(&p)))goto out;
		if(*p=='-')p++;
		else{
			data=p;
			if(*p!='[')goto out;
			do{
				bool quoted=false,closed=false;
				for(p++;*p;p++){
					if(*p=='\\'&&quoted){if(!*++p)goto out;continue;}
					if(*p=='"')quoted=!quoted;
					if(*p==']'&&!quoted){p++;closed=true;break;}
				}
				if(!closed||quoted)goto out;
			}while(*p=='[');
		}
		if(*p&&*p!=' ')goto out;
		if(*p)*p++=0;
	}else{
		if(strlen(p)>=16&&p[3]==' '&&p[6]==' '&&p[9]==':'&&p[12]==':'&&p[15]==' '){
			char stamp[16];
			memcpy(stamp,p,15),stamp[15]=0;
			time_t now=time(NULL);
			struct tm tm;
			localtime_r(&now,&tm);
			char month[4];
			if(sscanf(stamp,"%3s %d %d:%d:%d",month,&tm.tm_mday,&tm.tm_hour,&tm.tm_min,&tm.tm_sec)!=5)goto out;
			const char*months="JanFebMarAprMayJunJulAugSepOctNovDec",*at=strstr(months,month);
			if(!at||(at-months)%3||tm.tm_mday<1||tm.tm_mday>31||tm.tm_hour<0||tm.tm_hour>23||
				tm.tm_min<0||tm.tm_min>59||tm.tm_sec<0||tm.tm_sec>59)goto out;
			tm.tm_mon=(at-months)/3;
			tm.tm_isdst=-1;
			time_t seconds=mktime(&tm);
			if(seconds>now+86400){tm.tm_year--;tm.tm_isdst=-1;seconds=mktime(&tm);}
			if(seconds>=0)r->realtime=(uint64_t)seconds*1000000;
			p+=16;
			char*space=strchr(p,' '),*colon=strchr(p,':');
			if(space&&(!colon||space<colon))host=word(&p);
		}
		tag=p;
		if(!(end=strchr(p,':')))goto out;
		*end=0,p=end+1;
		if(*p==' ')p++;
		if((end=strchr(tag,'['))){
			*end=0,pid=end+1;
			if(!(end=strchr(pid,']'))||end[1])goto out;
			*end=0;
		}
	}
	if(!*tag||strlen(tag)>=sizeof(r->tag))goto out;
	snprintf(r->tag,sizeof(r->tag),"%s",strcmp(tag,"-")?tag:r->comm);
	snprintf(r->message,sizeof(r->message),"%s",p);
	size_t len=strlen(r->message);
	while(len&&(r->message[len-1]=='\n'||r->message[len-1]=='\r'))r->message[--len]=0;
	if(!(fields=cJSON_CreateObject())){result=-ENOMEM;goto out;}
	if(pid)cJSON_AddStringToObject(fields,"syslog_pid",pid);
	if(host)cJSON_AddStringToObject(fields,"hostname",host);
	if(msgid)cJSON_AddStringToObject(fields,"msgid",msgid);
	if(data)cJSON_AddStringToObject(fields,"data",data);
	if(!cJSON_PrintPreallocated(fields,r->fields,sizeof(r->fields),false)){result=-EMSGSIZE;goto out;}
	result=logd_push(d,r);
out:
	cJSON_Delete(fields);
	free(copy);
	free(r);
	return result;
}
