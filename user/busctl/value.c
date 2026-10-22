/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS values as JSON, both ways
 *
 * JSON has no BLOB, FD or SHM, and does not tell an integer from a number,
 * so those go as an object of one key:
 *
 *   {"$blob": "base64"}        bytes
 *   {"$fd": "/a/path"}         a descriptor of the file, opened to read;
 *                              written back as {"$fd": number}
 *   {"$int": "123"}            an integer past what a double holds exactly
 *   {"$shm": {...}}            written back only, what an SHM value says
 *
 * A number with no fraction or exponent is an INTEGER, any other a
 * NUMBER. An argument that is not JSON at all is taken as a string, so a
 * word needs no quotes.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<cJSON.h>
#include"busctl.h"

// one character to f, which stdio here writes as one long
static void out(int c,FILE*f){
	char ch=(char)c;
	(void)fwrite(&ch,1,1,f);
}

static const char b64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_value(char c){
	const char*p=c?strchr(b64,c):NULL;
	return p?(int)(p-b64):-1;
}

// base64 text as bytes in out, which takes len*3/4 at least; how many, or -1 when it is not base64
static ssize_t b64_decode(const char*text,uint8_t*out){
	size_t n=0,len=strlen(text);
	uint32_t acc=0;
	int bits=0;
	for(size_t i=0;i<len;i++){
		int v;
		if(text[i]=='='){
			// what follows padding is padding
			for(;i<len;i++)if(text[i]!='=')return -1;
			break;
		}
		if((v=b64_value(text[i]))<0)return -1;
		acc=acc<<6|(uint32_t)v;
		if((bits+=6)>=8){
			bits-=8;
			out[n++]=(uint8_t)(acc>>bits);
		}
	}
	return (ssize_t)n;
}

static void b64_print(FILE*f,const uint8_t*data,size_t len){
	for(size_t i=0;i<len;i+=3){
		uint32_t v=(uint32_t)data[i]<<16|(i+1<len?(uint32_t)data[i+1]<<8:0)|(i+2<len?data[i+2]:0);
		out(b64[v>>18&63],f);
		out(b64[v>>12&63],f);
		out(i+1<len?b64[v>>6&63]:'=',f);
		out(i+2<len?b64[v&63]:'=',f);
	}
}

// an object of one key that stands for a type JSON lacks, NULL for any other
static const cJSON*tagged(const cJSON*j,const char*tag){
	const cJSON*c=j->child;
	return c&&!c->next&&c->string&&!strcmp(c->string,tag)?c:NULL;
}

static int from_json(ipcbus_writer*w,const cJSON*j,unsigned depth,char*error,size_t len){
	const cJSON*t;
	int r=0;
	if(depth>=IPCBUS_VALUE_DEPTH){
		snprintf(error,len,"nested deeper than a value may be");
		return EINVAL;
	}
	if(cJSON_IsNull(j))return ipcbus_write_null(w);
	if(cJSON_IsBool(j))return ipcbus_write_bool(w,cJSON_IsTrue(j));
	if(cJSON_IsString(j))return ipcbus_write_string(w,j->valuestring);
	if(cJSON_IsNumber(j)){
		double v=j->valuedouble;
		// whole and exactly so: an integer; in range first, as one out of it has no integer to compare
		if(v>-9007199254740992.0&&v<9007199254740992.0&&v==(double)(int64_t)v)return ipcbus_write_int(w,(int64_t)v);
		return ipcbus_write_number(w,v);
	}
	if(cJSON_IsArray(j)){
		r=ipcbus_write_array_begin(w);
		for(const cJSON*c=j->child;c&&!r;c=c->next)r=from_json(w,c,depth+1,error,len);
		return r?r:ipcbus_write_array_end(w);
	}
	if(!cJSON_IsObject(j)){
		snprintf(error,len,"a JSON value of no kind a value has");
		return EINVAL;
	}
	if((t=tagged(j,"$blob"))){
		uint8_t*bytes;
		ssize_t n;
		if(!cJSON_IsString(t)||!(bytes=malloc(strlen(t->valuestring)*3/4+3))){
			snprintf(error,len,"$blob is base64 text");
			return EINVAL;
		}
		if((n=b64_decode(t->valuestring,bytes))<0){
			free(bytes);
			snprintf(error,len,"$blob is base64 text");
			return EINVAL;
		}
		r=ipcbus_write_blob(w,bytes,(size_t)n);
		free(bytes);
		return r;
	}
	if((t=tagged(j,"$fd"))){
		int fd;
		if(!cJSON_IsString(t)){
			snprintf(error,len,"$fd is a path to open");
			return EINVAL;
		}
		// open while the value goes, closed when the program ends
		if((fd=open(t->valuestring,O_RDONLY|O_CLOEXEC))<0){
			snprintf(error,len,"%s: %s",t->valuestring,strerror(errno));
			return errno;
		}
		return ipcbus_write_fd(w,fd);
	}
	if((t=tagged(j,"$int"))){
		char*end;
		long long v;
		errno=0;
		v=cJSON_IsString(t)?strtoll(t->valuestring,&end,0):0;
		if(!cJSON_IsString(t)||errno||!*t->valuestring||*end){
			snprintf(error,len,"$int is an integer as text");
			return EINVAL;
		}
		return ipcbus_write_int(w,v);
	}
	// a map whose one key is a tag's name, as it is written back so it is not taken for the tag
	if((t=tagged(j,"$map"))){
		if(!cJSON_IsObject(t)){
			snprintf(error,len,"$map is an object");
			return EINVAL;
		}
		j=t;
	}
	r=ipcbus_write_map_begin(w);
	for(const cJSON*c=j->child;c&&!r;c=c->next)
		if(!(r=ipcbus_write_key(w,c->string)))r=from_json(w,c,depth+1,error,len);
	if(r==EEXIST)snprintf(error,len,"a key given twice");
	return r?r:ipcbus_write_map_end(w);
}

// a map of one key named as a tag is, which would read back as that tag
static bool looks_tagged(ipcbus_view v){
	static const char*const tags[]={"$blob","$fd","$int","$shm","$map"};
	const char*key;
	size_t len;
	if(ipcbus_view_count(v)!=1||!(key=ipcbus_view_key_at(v,0,&len)))return false;
	for(size_t i=0;i<sizeof(tags)/sizeof(*tags);i++)if(len==strlen(tags[i])&&!memcmp(key,tags[i],len))return true;
	return false;
}

int value_parse(ipcbus_writer*w,const char*text,char*error,size_t len){
	cJSON*j=cJSON_Parse(text);
	int r;
	error[0]=0;
	// not JSON: a word as it is
	if(!j)return ipcbus_write_string(w,text);
	r=from_json(w,j,0,error,len);
	cJSON_Delete(j);
	if(r&&!error[0])snprintf(error,len,"%s",strerror(r));
	return r;
}

/* -------------------------------------------------------------- printing */

static void print_string(FILE*f,const char*s,size_t len){
	out('"',f);
	for(size_t i=0;i<len;i++){
		unsigned char c=(unsigned char)s[i];
		switch(c){
			case '"':fputs("\\\"",f);break;
			case '\\':fputs("\\\\",f);break;
			case '\n':fputs("\\n",f);break;
			case '\r':fputs("\\r",f);break;
			case '\t':fputs("\\t",f);break;
			default:
				if(c<0x20||c==0x7f)fprintf(f,"\\u%04x",c);
				// U+0080 to U+009F, C1 controls a terminal acts on as on C0 ones
				else if(c==0xc2&&i+1<len&&(unsigned char)s[i+1]>=0x80&&(unsigned char)s[i+1]<=0x9f)
					fprintf(f,"\\u%04x",(unsigned char)s[++i]);
				else out(c,f);
		}
	}
	out('"',f);
}

void text_print(FILE*f,const char*s){
	for(size_t i=0;s&&s[i];i++){
		unsigned char c=(unsigned char)s[i];
		if(c<0x20||c==0x7f)fprintf(f,"\\x%02x",c);
		else if(c==0xc2&&(unsigned char)s[i+1]>=0x80&&(unsigned char)s[i+1]<=0x9f)fprintf(f,"\\x%02x",(unsigned char)s[++i]);
		else out(c,f);
	}
}

static void newline(FILE*f,int indent,unsigned depth){
	if(indent<0)return;
	out('\n',f);
	for(unsigned i=0;i<(unsigned)indent+depth*2;i++)out(' ',f);
}

static void print_view(FILE*f,ipcbus_view v,int indent,unsigned depth){
	const char*s;
	const void*blob;
	ipcbus_shm_ref shm;
	size_t len,n;
	int64_t i;
	double d;
	bool b;
	switch(ipcbus_view_type(v)){
		case IPCBUS_TYPE_NULL:fputs("null",f);break;
		case IPCBUS_TYPE_BOOL:fputs(ipcbus_view_bool(v,&b)&&b?"true":"false",f);break;
		case IPCBUS_TYPE_INTEGER:
			(void)ipcbus_view_int(v,&i);
			// past what a double holds exactly, tagged, so reading it back loses nothing
			if(i<=-9007199254740992LL||i>=9007199254740992LL)fprintf(f,"{\"$int\":\"%lld\"}",(long long)i);
			else fprintf(f,"%lld",(long long)i);
			break;
		case IPCBUS_TYPE_NUMBER:
			(void)ipcbus_view_number(v,&d);
			// JSON has no NaN nor infinity: null, so what is printed stays JSON
			if(d!=d||d>1.7976931348623157e308||d<-1.7976931348623157e308)fputs("null",f);
			// with a point or exponent, so it reads back as a number
			else if(d>-1e15&&d<1e15&&d==(double)(long long)d)fprintf(f,"%.1f",d);
			else fprintf(f,"%.17g",d);
			break;
		case IPCBUS_TYPE_STRING:
			s=ipcbus_view_string(v,&len);
			print_string(f,s?s:"",s?len:0);
			break;
		case IPCBUS_TYPE_BLOB:
			blob=ipcbus_view_blob(v,&len);
			fputs("{\"$blob\":\"",f);
			b64_print(f,blob,blob?len:0);
			fputs("\"}",f);
			break;
		case IPCBUS_TYPE_FD:fprintf(f,"{\"$fd\":%d}",ipcbus_view_fd(v));break;
		case IPCBUS_TYPE_SHM:
			if(ipcbus_view_shm(v,&shm))fprintf(f,"{\"$shm\":{\"fd\":%d,\"offset\":%llu,\"size\":%llu,\"writable\":%s}}",shm.fd,
				(unsigned long long)shm.offset,(unsigned long long)shm.size,shm.writable?"true":"false");
			else fputs("{\"$shm\":null}",f);
			break;
		case IPCBUS_TYPE_ARRAY:
			n=ipcbus_view_count(v);
			out('[',f);
			for(size_t k=0;k<n;k++){
				if(k)out(',',f);
				newline(f,indent,depth+1);
				print_view(f,ipcbus_view_at(v,k),indent,depth+1);
			}
			if(n)newline(f,indent,depth);
			out(']',f);
			break;
		case IPCBUS_TYPE_MAP:
			if(looks_tagged(v)){
				fputs("{\"$map\":",f);
				newline(f,indent,depth+1);
			}
			n=ipcbus_view_count(v);
			out('{',f);
			for(size_t k=0;k<n;k++){
				const char*key=ipcbus_view_key_at(v,k,&len);
				if(k)out(',',f);
				newline(f,indent,depth+1);
				print_string(f,key?key:"",key?len:0);
				fputs(indent<0?":":": ",f);
				print_view(f,ipcbus_view_at(v,k),indent,depth+1);
			}
			if(n)newline(f,indent,depth);
			out('}',f);
			if(looks_tagged(v)){
				newline(f,indent,depth);
				out('}',f);
			}
			break;
		default:fputs("null",f);
	}
}

void value_print(FILE*f,ipcbus_view v,int indent){
	print_view(f,v,indent,0);
}
