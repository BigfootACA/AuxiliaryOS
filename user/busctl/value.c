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
#include<stdarg.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<cJSON.h>
#include"busctl.h"

typedef struct value_sink{
	FILE*f;
	char*buf;
	size_t len,cap;
	bool grow,failed;
}value_sink;

static char*sink_room(value_sink*s,size_t len){
	if(s->len+len+1U>s->cap){
		size_t cap=s->cap?s->cap:128U;
		char*grown;
		if(!s->grow){
			s->failed=true;
			return NULL;
		}
		while(cap<s->len+len+1U){
			if(cap>(size_t)-1/2U){s->failed=true;return NULL;}
			cap*=2U;
		}
		if(!(grown=realloc(s->buf,cap))){s->failed=true;return NULL;}
		s->buf=grown,s->cap=cap;
	}
	return s->buf+s->len;
}

static void sink_add(value_sink*s,const char*text,size_t len){
	char*at;
	if(!len)return;
	if(s->f){
		(void)fwrite(text,1,len,s->f);
		return;
	}
	if(!(at=sink_room(s,len)))return;
	memcpy(at,text,len);
	s->len+=len;
}

static void out(int c,value_sink*s){
	char ch=(char)c;
	sink_add(s,&ch,1);
}

static void outs(const char*text,value_sink*s){
	sink_add(s,text,strlen(text));
}

static void outf(value_sink*s,const char*format,...){
	va_list args,copy;
	char*at;
	int len;
	va_start(args,format);
	va_copy(copy,args);
	len=vsnprintf(NULL,0,format,copy);
	va_end(copy);
	if(len<0){va_end(args);s->failed=true;return;}
	if(s->f){
		if(vfprintf(s->f,format,args)<0)s->failed=true;
		va_end(args);
		return;
	}
	if(!(at=sink_room(s,(size_t)len))){va_end(args);return;}
	(void)vsnprintf(at,(size_t)len+1U,format,args);
	va_end(args);
	s->len+=(size_t)len;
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

static void b64_print(value_sink*s,const uint8_t*data,size_t len){
	for(size_t i=0;i<len;i+=3){
		uint32_t v=(uint32_t)data[i]<<16|(i+1<len?(uint32_t)data[i+1]<<8:0)|(i+2<len?data[i+2]:0);
		out(b64[v>>18&63],s);
		out(b64[v>>12&63],s);
		out(i+1<len?b64[v>>6&63]:'=',s);
		out(i+2<len?b64[v&63]:'=',s);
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
		unsigned before;
		int fd;
		int r;
		if(!cJSON_IsString(t)){
			snprintf(error,len,"$fd is a path to open");
			return EINVAL;
		}
		if((fd=open(t->valuestring,O_RDONLY|O_CLOEXEC))<0){
			snprintf(error,len,"%s: %s",t->valuestring,strerror(errno));
			return errno;
		}
		before=w->nfds;
		r=ipcbus_write_fd(w,fd);
		if(r&&w->nfds==before)close(fd);
		return r;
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

int value_parse(ipcbus_writer*w,const char*text,bool strict,char*error,size_t len){
	const char*end;
	cJSON*j;
	int r;
	if(!text)text="";
	error[0]=0;
	j=cJSON_ParseWithOpts(text,&end,strict);
	if(strict){
		// one value and nothing else: no word, no truncated nor trailing text
		if(!j||*end){
			cJSON_Delete(j);
			snprintf(error,len,"not one complete JSON value");
			return EINVAL;
		}
	}else if(!j){
		// not JSON: a word as it is
		return ipcbus_write_string(w,text);
	}
	r=from_json(w,j,0,error,len);
	cJSON_Delete(j);
	if(r)value_fds_close(w);
	if(r&&!error[0])snprintf(error,len,"%s",strerror(r));
	return r;
}

void value_fds_close(ipcbus_writer*w){
	for(unsigned i=0;i<w->nfds;i++)(void)close(w->fds[i]);
	w->nfds=0;
}

/* -------------------------------------------------------------- printing */

static void print_string(value_sink*sink,const char*s,size_t len){
	out('"',sink);
	for(size_t i=0;i<len;i++){
		unsigned char c=(unsigned char)s[i];
		switch(c){
			case '"':outs("\\\"",sink);break;
			case '\\':outs("\\\\",sink);break;
			case '\n':outs("\\n",sink);break;
			case '\r':outs("\\r",sink);break;
			case '\t':outs("\\t",sink);break;
			default:
				if(c<0x20||c==0x7f)outf(sink,"\\u%04x",c);
				// U+0080 to U+009F, C1 controls a terminal acts on as on C0 ones
				else if(c==0xc2&&i+1<len&&(unsigned char)s[i+1]>=0x80&&(unsigned char)s[i+1]<=0x9f)
					outf(sink,"\\u%04x",(unsigned char)s[++i]);
				else out(c,sink);
		}
	}
	out('"',sink);
}

void text_print(FILE*f,const char*s){
	value_sink sink={.f=f};
	for(size_t i=0;s&&s[i];i++){
		unsigned char c=(unsigned char)s[i];
		if(c<0x20||c==0x7f)outf(&sink,"\\x%02x",c);
		else if(c==0xc2&&(unsigned char)s[i+1]>=0x80&&
			(unsigned char)s[i+1]<=0x9f)outf(&sink,"\\x%02x",(unsigned char)s[++i]);
		else out(c,&sink);
	}
}

static void newline(value_sink*s,int indent,unsigned depth){
	if(indent<0)return;
	out('\n',s);
	for(unsigned i=0;i<(unsigned)indent+depth*2;i++)out(' ',s);
}

const char*value_shm_out;

// SHM values printed since the last value_shm_finish, and the first failure saving one
static unsigned shm_seen;
static int shm_error;

static int write_all(const char*path,const uint8_t*data,size_t size){
	size_t done=0;
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	if(fd<0)return -1;
	while(done<size){
		ssize_t n=write(fd,data+done,size-done);
		if(n<0&&errno==EINTR)continue;
		if(n<=0){
			int saved=n<0?errno:EIO;
			close(fd);
			unlink(path);
			errno=saved;
			return -1;
		}
		done+=(size_t)n;
	}
	if(close(fd)<0){
		int saved=errno;
		unlink(path);
		errno=saved;
		return -1;
	}
	return 0;
}

// the window's bytes into value_shm_out, as a reply's table or image; only one per reply
static void save_shm(const ipcbus_shm_ref*shm){
	void*at=NULL;
	if(!value_shm_out||shm_error)return;
	if(++shm_seen>1){
		shm_error=E2BIG;
		fprintf(stderr,"busctl: the reply has more than one SHM value for %s\n",value_shm_out);
		return;
	}
	if(ipcbus_shm_map(shm,false,&at)){
		shm_error=errno?errno:EIO;
		fprintf(stderr,"busctl: cannot map the SHM value: %s\n",strerror(shm_error));
		return;
	}
	if(write_all(value_shm_out,at,(size_t)shm->size)<0){
		shm_error=errno?errno:EIO;
		fprintf(stderr,"busctl: cannot write %s: %s\n",value_shm_out,strerror(shm_error));
	}
	(void)ipcbus_shm_unmap(shm,at);
}

int value_shm_finish(void){
	int error=shm_error;
	unsigned seen=shm_seen;
	shm_seen=0;
	shm_error=0;
	if(!value_shm_out)return 0;
	if(!error&&!seen){
		error=ENOENT;
		fprintf(stderr,"busctl: the reply has no SHM value for %s\n",value_shm_out);
	}
	if(!error)return 0;
	errno=error;
	return -1;
}

static void print_view(value_sink*sink,ipcbus_view v,int indent,unsigned depth){
	const char*s;
	const void*blob;
	ipcbus_shm_ref shm;
	size_t len,n;
	int64_t i;
	double d;
	bool b;
	switch(ipcbus_view_type(v)){
		case IPCBUS_TYPE_NULL:outs("null",sink);break;
		case IPCBUS_TYPE_BOOL:outs(ipcbus_view_bool(v,&b)&&b?"true":"false",sink);break;
		case IPCBUS_TYPE_INTEGER:
			(void)ipcbus_view_int(v,&i);
			// past what a double holds exactly, tagged, so reading it back loses nothing
			if(i<=-9007199254740992LL||i>=9007199254740992LL)
				outf(sink,"{\"$int\":\"%lld\"}",(long long)i);
			else outf(sink,"%lld",(long long)i);
			break;
		case IPCBUS_TYPE_NUMBER:
			(void)ipcbus_view_number(v,&d);
			// JSON has no NaN nor infinity: null, so what is printed stays JSON
			if(d!=d||d>1.7976931348623157e308||
				d<-1.7976931348623157e308)outs("null",sink);
			// with a point or exponent, so it reads back as a number
			else if(d>-1e15&&d<1e15&&d==(double)(long long)d)outf(sink,"%.1f",d);
			else outf(sink,"%.17g",d);
			break;
		case IPCBUS_TYPE_STRING:
			s=ipcbus_view_string(v,&len);
			print_string(sink,s?s:"",s?len:0);
			break;
		case IPCBUS_TYPE_BLOB:
			blob=ipcbus_view_blob(v,&len);
			outs("{\"$blob\":\"",sink);
			b64_print(sink,blob,blob?len:0);
			outs("\"}",sink);
			break;
		case IPCBUS_TYPE_FD:outf(sink,"{\"$fd\":%d}",ipcbus_view_fd(v));break;
		case IPCBUS_TYPE_SHM:
			if(ipcbus_view_shm(v,&shm)){
				outf(sink,
					"{\"$shm\":{\"fd\":%d,\"offset\":%llu,"
					"\"size\":%llu,\"writable\":%s}}",shm.fd,
					(unsigned long long)shm.offset,(unsigned long long)shm.size,shm.writable?"true":"false");
				save_shm(&shm);
			}else outs("{\"$shm\":null}",sink);
			break;
		case IPCBUS_TYPE_ARRAY:
			n=ipcbus_view_count(v);
			out('[',sink);
			for(size_t k=0;k<n;k++){
				if(k)out(',',sink);
				newline(sink,indent,depth+1);
				print_view(sink,ipcbus_view_at(v,k),indent,depth+1);
			}
			if(n)newline(sink,indent,depth);
			out(']',sink);
			break;
		case IPCBUS_TYPE_MAP:
			if(looks_tagged(v)){
				outs("{\"$map\":",sink);
				newline(sink,indent,depth+1);
			}
			n=ipcbus_view_count(v);
			out('{',sink);
			for(size_t k=0;k<n;k++){
				const char*key=ipcbus_view_key_at(v,k,&len);
				if(k)out(',',sink);
				newline(sink,indent,depth+1);
				print_string(sink,key?key:"",key?len:0);
				outs(indent<0?":":": ",sink);
				print_view(sink,ipcbus_view_at(v,k),indent,depth+1);
			}
			if(n)newline(sink,indent,depth);
			out('}',sink);
			if(looks_tagged(v)){
				newline(sink,indent,depth);
				out('}',sink);
			}
			break;
		default:outs("null",sink);
	}
}

void value_print(FILE*f,ipcbus_view v,int indent){
	value_sink sink={.f=f};
	print_view(&sink,v,indent,0);
}

char*value_string(ipcbus_view v,int indent){
	value_sink sink={.grow=true};
	print_view(&sink,v,indent,0);
	if(sink.failed){
		free(sink.buf);
		errno=ENOMEM;
		return NULL;
	}
	if(!sink.buf&&!(sink.buf=malloc(1)))return NULL;
	sink.buf[sink.len]=0;
	return sink.buf;
}
