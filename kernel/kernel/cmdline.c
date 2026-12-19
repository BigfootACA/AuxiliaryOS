/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel command line process
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<limits.h>
#include<ctype.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<value.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/board-name.h>

static char cmdline_buffer[8192]={0};
static bool cmdline_truncated=false;

static size_t cmdline_copy_segment(size_t offset,const char*cmdline,size_t len){
	const size_t capacity=sizeof(cmdline_buffer)-1U;
	unsigned char value;
	size_t index;
	for(index=0;index<len&&offset<capacity;index++){
		value=(unsigned char)cmdline[index];
		if(!value)break;
		if(value=='\r'||value=='\n'||value=='\t'||value=='\v'||value=='\f'){
			value=' ';
			if(!offset||cmdline_buffer[offset-1U]==' ')continue;
		}
		cmdline_buffer[offset++]=(char)value;
	}
	for(;index<len&&cmdline[index];index++)if(!isspace((unsigned char)cmdline[index])){
		cmdline_truncated=true;
		break;
	}
	cmdline_buffer[offset]=0;
	return offset;
}

void cmdline_set(const char*cmdline,size_t len){
	memzero(cmdline_buffer,sizeof(cmdline_buffer));
	cmdline_truncated=false;
	if(unlikely(!cmdline||!*cmdline))return;
	if(len==0)len=strlen(cmdline);
	(void)cmdline_copy_segment(0,cmdline,len);
}

void cmdline_append(const char*cmdline,size_t len){
	size_t offset;
	if(unlikely(!cmdline||!*cmdline))return;
	if(len==0)len=strlen(cmdline);
	offset=strnlen(cmdline_buffer,sizeof(cmdline_buffer));
	if(offset&&offset<sizeof(cmdline_buffer)-1U)cmdline_buffer[offset++]=' ';
	(void)cmdline_copy_segment(offset,cmdline,len);
}

const char*cmdline_get(void){
	return cmdline_buffer;
}

bool cmdline_charger_mode(void)
{
	char value[sizeof("charger") + 1];

	return cmdline_get_value(value, sizeof(value), "androidboot.mode") &&
		!strcmp(value, "charger");
}

size_t cmdline_get_length(void){
	return strnlen(cmdline_buffer,sizeof(cmdline_buffer));
}

const char*cmdline_copy(char*buffer,size_t len){
	if(unlikely(!buffer||len<=0))return NULL;
	memzero(buffer,len);
	strncpy(buffer,cmdline_buffer,len-1);
	return buffer;
}

static ssize_t cmdline_lookup_from(const char*key,size_t from){
	size_t len;
	char*r;
	char*end=cmdline_buffer+sizeof(cmdline_buffer);
	if(unlikely(!key||!*key||from>=sizeof(cmdline_buffer)))return -1;
	len=strlen(key);
	if(unlikely(len<=0||len>=sizeof(cmdline_buffer)))return -1;
	r=cmdline_buffer+from-1;
	while((r=strstr(r+1,key))){
		if(unlikely(r+len>=end))return -1;
		/*
		 * The match has to end the key, not just start it: "foo" must
		 * not match "foobar". A key at the very end of the command
		 * line is followed by the terminator rather than by a space,
		 * which used to make a trailing bare key impossible to find.
		 */
		if(key[len-1]!='='&&r[len]&&!isspace(r[len])&&r[len]!='=')continue;
		if(r==cmdline_buffer)return 0;
		if(!isspace(r[-1]))continue;
		return r-cmdline_buffer;
	}
	return -1;
}

ssize_t cmdline_lookup(const char*key){
	return cmdline_lookup_from(key,0);
}

static const char*cmdline_value_at(const char*key,size_t offset,size_t*length){
	const char*end=cmdline_buffer+sizeof(cmdline_buffer);
	const char*value=cmdline_buffer+offset+strlen(key);
	size_t count=0;
	*length=0;
	if(value<end&&value[0]=='=')value++;
	if(value[-1]!='=')return NULL;
	while(value+count<end&&value[count]&&!isspace((unsigned char)value[count]))count++;
	*length=count;
	return value;
}

const char*cmdline_get_value(char*buff,size_t len,const char*key){
	const char*value;
	size_t count;
	if(unlikely(!key||!buff||len<=0))return NULL;
	memzero(buff,len);
	ssize_t ret=cmdline_lookup(key);
	if(unlikely(ret<0))return NULL;
	value=cmdline_value_at(key,(size_t)ret,&count);
	if(value)memcpy(buff,value,count<len-1?count:len-1);
	return buff;
}

int cmdline_get_board(char*buff,size_t len,size_t*length){
	const char*value;
	size_t count=0;
	ssize_t at;
	int r;
	if(length)*length=0;
	if(unlikely(!buff||!len))return EFAULT;
	memzero(buff,len);
	if(cmdline_truncated)return EOVERFLOW;
	at=cmdline_lookup("board");
	if(at<0)return ENOENT;
	value=cmdline_value_at("board",(size_t)at,&count);
	if(length)*length=count;
	if(!value||!count)return ENODATA;
	if(cmdline_lookup_from("board",(size_t)(value-cmdline_buffer)+count)>=0)return EEXIST;
	if((r=board_name_check(value,count,len)))return r;
	memcpy(buff,value,count);
	return 0;
}

static bool cmdline_proc_call_handler(
	initdata_type type,
	const char*key,size_t kl,
	const char*val,size_t vl
){
	size_t len;
	char*end=NULL;
	cmdline_handler*hand;
	bool matched=false;
	if(unlikely(!key||strlen(key)!=kl))return false;
	if(unlikely(val&&strlen(val)!=vl))return false;
	FOREACH_INITDATA(type,i){
		cmdline_argument arg;
		memzero(&arg,sizeof(arg));
		if(unlikely(!(hand=i.data->value)||!hand->key[0]))continue;
		if(unlikely((len=strlen(hand->key))<=0))continue;
		if(hand->key[len-1]=='=')len--;
		if(len!=kl||strncmp(key,hand->key,len)!=0)continue;
		matched=true;
		arg.handler=hand;
		switch(hand->type){
			case cmd_cb_str:
				arg.value.str=(char*)val;
				if(hand->target.ptr){
					if(hand->val_len<=1)continue;
					memzero(hand->target.ptr,hand->val_len);
					strncpy(hand->target.ptr,val,hand->val_len-1);
				}
			break;
			#define CASE_TYPE(_type)\
				case sizeof(_type##_t):\
					v=MIN(v,hand->max._type);\
					v=MAX(v,hand->min._type);\
					arg.value._type=v;\
					if(hand->target.ptr)\
						*hand->target._type=v;\
				break
			case cmd_cb_signed:{
				errno=0,end=NULL;
				int64_t v=strtoll(val,&end,0);
				if(unlikely(errno!=0||end==val||*end))continue;
				if(hand->max.int64==hand->min.int64)
					log_warn("cmdline handler %s have no range",hand->key);
				switch(hand->val_len){
					CASE_TYPE(int8);
					CASE_TYPE(int16);
					CASE_TYPE(int32);
					CASE_TYPE(int64);
					default:continue;
				}
			}break;
			case cmd_cb_unsigned:{
				errno=0,end=NULL;
				uint64_t v=strtoull(val,&end,0);
				if(unlikely(errno!=0||end==val||*end))continue;
				if(hand->max.int64==hand->min.int64)
					log_warn("cmdline handler %s have no range",hand->key);
				switch(hand->val_len){
					CASE_TYPE(uint8);
					CASE_TYPE(uint16);
					CASE_TYPE(uint32);
					CASE_TYPE(uint64);
					default:continue;
				}
			}break;
			#undef CASE_TYPE
			case cmd_cb_bool:{
				bool v;
				if(string_is_false(val))v=false;
				else if(string_is_true(val))v=true;
				else continue;
				value_collection*val=NULL;
				if(hand->have_real_true_value&&v)
					val=&hand->real_true_value;
				if(hand->have_real_false_value&&!v)
					val=&hand->real_false_value;
				if(val){
					memcpy(&arg.value,val,hand->val_len);
					if(hand->target.ptr)
						memcpy(hand->target.ptr,val,hand->val_len);
				}else{

					arg.value.boolean=v;
					if(hand->target.ptr){
						if(hand->val_len<sizeof(bool))continue;
						*hand->target.boolean=v;
					}
				}

			}break;
			default:continue;
		}
		if(hand->callback.ptr)
			hand->callback.func(&arg);
	}
	return matched;
}

static void cmdline_proc_single(char*start,char*end,initdata_type type){
	size_t kl,vl;
	bool have_val=false;
	char key[128],val[CMDLINE_VALUE_MAX],*x;
	if(unlikely(!start||!end||end==start))return;
	while(isspace(*start)&&start<end)start++;
	if(unlikely(start>=end))return;
	memzero(key,sizeof(key));
	memzero(val,sizeof(val));
	if((x=memchr(start,'=',end-start))){
		kl=MIN(sizeof(key)-1,x-start);
		vl=MIN(sizeof(val),end-x)-1;
		strncpy(key,start,kl);
		strncpy(val,x+1,vl);
		have_val=true;
	}else{
		kl=MIN(sizeof(key)-1,end-start);
		strcpy(val,"yes");
		have_val=true,vl=3;
		strncpy(key,start,kl);
	}
	bool matched=cmdline_proc_call_handler(
		type,key,kl,
		have_val?val:NULL,
		have_val?vl:0
	);
	if(!matched&&!x&&kl>2&&strncasecmp(key,"no",2)==0)
		cmdline_proc_call_handler(type,key+2,kl-2,"no",2);
}

/* Hands newline-separated key=value lines, such as a bootconfig, to the handlers. */
void cmdline_apply_lines(const char*text,size_t len,const char*prefix,initdata_type type){
	const char*end=text+len;
	size_t prefix_len=strlen(prefix);
	while(text<end){
		const char*eol=memchr(text,'\n',(size_t)(end-text));
		if(!eol)
			eol=end;
		if((size_t)(eol-text)>=prefix_len&&!strncmp(text,prefix,prefix_len))
			cmdline_proc_single((char*)text,(char*)eol,type);
		text=eol+1;
	}
}

void cmdline_call_setup(initdata_type type){
	char*r,*n=cmdline_buffer;
	size_t len=cmdline_get_length();
	if(unlikely(len<=0))return;
	while(n<cmdline_buffer+len){
		if(!(r=strpbrk(n," \n\t")))
			r=cmdline_buffer+len;
		cmdline_proc_single(n,r,type);
		n=r+1;
	}
}
