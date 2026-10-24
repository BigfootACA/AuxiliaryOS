/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"logcat.h"
#include<stdio.h>
#include<string.h>
#include<time.h>

int logcat_priority(char letter){
	switch(letter){
	case 'V':return AUX_LOG_VERBOSE;
	case 'D':return AUX_LOG_DEBUG;
	case 'I':return AUX_LOG_INFO;
	case 'W':return AUX_LOG_WARN;
	case 'E':return AUX_LOG_ERR;
	case 'F':return AUX_LOG_CRIT;
	case 'S':return -1;
	default:return -2;
	}
}

int logcat_format(const aux_log_record*r,const char*format,char*text,size_t size){
	char stamp[32],date[24];
	time_t seconds=r->realtime/1000000;
	struct tm tm;
	localtime_r(&seconds,&tm);
	strftime(date,sizeof(date),"%m-%d %H:%M:%S",&tm);
	snprintf(stamp,sizeof(stamp),"%s.%03u",date,(unsigned)(r->realtime%1000000/1000));
	char p=r->level<=2?'F':r->level==3?'E':r->level==4?'W':r->level<=6?'I':r->level==7?'D':'V';
	if(!strcmp(format,"raw"))return snprintf(text,size,"%s\n",r->message);
	if(!strcmp(format,"brief"))return snprintf(text,size,"%c/%-8s(%5d): %s\n",p,r->tag,r->pid,r->message);
	if(!strcmp(format,"process"))return snprintf(text,size,"%c(%5d) %s  (%s)\n",p,r->pid,r->message,r->tag);
	if(!strcmp(format,"tag"))return snprintf(text,size,"%c/%-8s: %s\n",p,r->tag,r->message);
	if(!strcmp(format,"time"))return snprintf(text,size,"%s %c/%-8s(%5d): %s\n",stamp,p,r->tag,r->pid,r->message);
	if(!strcmp(format,"threadtime"))return snprintf(text,size,"%s %5d %5d %c %-8s: %s\n",stamp,r->pid,r->tid,p,r->tag,r->message);
	if(!strcmp(format,"long"))return snprintf(text,size,"[ %s %5d:%5d %c/%s ]\n%s\n\n",stamp,r->pid,r->tid,p,r->tag,r->message);
	if(!strcmp(format,"json"))return aux_log_json(r,text,size);
	return -1;
}
