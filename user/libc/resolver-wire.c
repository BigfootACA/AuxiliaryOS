/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<limits.h>
#include<netdb.h>
#include<string.h>
#include<resolv.h>
#include"resolver-private.h"

int dn_expand(
	const unsigned char *message,const unsigned char *end,
	const unsigned char *compressed,char *expanded,int length
){
	const unsigned char *at=compressed;
	size_t consumed=0,output=0,steps=0,total;
	int jumped=0;
	if(!message||!end||!compressed||!expanded||length<=0||
	   end<message||compressed<message||compressed>=end)return -1;
	total=(size_t)(end-message);
	for(;;){
		unsigned value;
		if(at>=end||++steps>total)return -1;
		value=*at++;
		if(!jumped)consumed++;
		if(!value)break;
		if((value&0xc0)==0xc0){
			size_t offset;
			if(at>=end)return -1;
			offset=((size_t)(value&0x3f)<<8)|*at++;
			if(!jumped)consumed++;
			if(offset>=total)return -1;
			at=message+offset;
			jumped=1;
			continue;
		}
		if(value&0xc0||value>63||(size_t)(end-at)<value)return -1;
		if(output){if(output+1>=(size_t)length)return -1;expanded[output++]='.';}
		if(output+value>=(size_t)length)return -1;
		for(unsigned index=0;index<value;index++){
			unsigned character=at[index];
			if(character<=0x20||character>=0x7f||character=='.'||character=='\\')
				return -1;
			expanded[output++]=(char)character;
		}
		at+=value;
		if(!jumped)consumed+=value;
	}
	expanded[output]=0;
	if(consumed>INT_MAX)return -1;
	return (int)consumed;
}

int res_query_server(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_in *server
){
	struct sockaddr_storage storage;
	if(!server){
		errno=EINVAL;
		h_errno=NO_RECOVERY;
		return -1;
	}
	memzero(&storage,sizeof(storage));
	memcpy(&storage,server,sizeof(*server));
	return resolver_wire_query(name,class_,type,answer,answer_length,&storage,
		NULL);
}

int res_query_server_ex(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_storage *server
){
	return resolver_wire_query(name,class_,type,answer,answer_length,server,
		NULL);
}

int res_query(
	const char *name,int class_,int type,unsigned char *answer,int answer_length
){
	return resolver_bus_query(name,class_,type,answer,answer_length);
}
