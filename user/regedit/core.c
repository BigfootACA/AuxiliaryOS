/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"regedit.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdarg.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

struct text_buffer{
	char*data;
	size_t length;
	size_t capacity;
};

struct seen_nodes{
	hive_node_h*slots;
	size_t capacity;
	size_t count;
};

static int seen_reserve(struct seen_nodes*seen){
	hive_node_h*slots;
	size_t capacity;
	if(seen->count<seen->capacity/2)return 0;
	capacity=seen->capacity?seen->capacity*2:64;
	if(capacity<seen->capacity)return -(errno=EOVERFLOW);
	if(!(slots=calloc(capacity,sizeof(*slots))))return -1;
	for(size_t index=0;index<seen->capacity;index++)if(seen->slots[index]){
		size_t slot=(size_t)((uint64_t)seen->slots[index]*UINT64_C(11400714819323198485))
			&(capacity-1);
		while(slots[slot])slot=(slot+1)&(capacity-1);
		slots[slot]=seen->slots[index];
	}
	free(seen->slots),seen->slots=slots,seen->capacity=capacity;
	return 0;
}

static int seen_node(struct seen_nodes*seen,hive_node_h node,size_t depth){
	size_t slot;
	if(depth>=512)return -(errno=ELOOP);
	if(seen_reserve(seen)<0)return -1;
	slot=(size_t)((uint64_t)node*UINT64_C(11400714819323198485))&(seen->capacity-1);
	while(seen->slots[slot]){
		if(seen->slots[slot]==node)return -(errno=ELOOP);
		slot=(slot+1)&(seen->capacity-1);
	}
	seen->slots[slot]=node,seen->count++;
	return 0;
}

static int text_reserve(struct text_buffer*buffer,size_t extra){
	size_t needed=buffer->length+extra+1,capacity;
	char*data;
	if(needed<=buffer->capacity)return 0;
	capacity=buffer->capacity?buffer->capacity*2:4096;
	while(capacity<needed)capacity*=2;
	if(!(data=realloc(buffer->data,capacity)))return -1;
	buffer->data=data,buffer->capacity=capacity;
	return 0;
}

static int text_append(struct text_buffer*buffer,const char*text,size_t length){
	if(text_reserve(buffer,length)<0)return -1;
	memcpy(buffer->data+buffer->length,text,length);
	buffer->length+=length,buffer->data[buffer->length]=0;
	return 0;
}

static int utf8_next(const char**text,uint32_t*codepoint){
	unsigned char c=(unsigned char)*(*text)++,a,b,d;
	if(c<0x80){*codepoint=c;return 0;}
	if(c>=0xc2&&c<=0xdf){
		if(!(a=(unsigned char)*(*text)++)||(a&0xc0)!=0x80)return -1;
		*codepoint=((c&0x1f)<<6)|(a&0x3f);return 0;
	}
	if(c>=0xe0&&c<=0xef){
		if(!(a=(unsigned char)*(*text)++)||(a&0xc0)!=0x80)return -1;
		if(!(b=(unsigned char)*(*text)++)||(b&0xc0)!=0x80)return -1;
		if(
			(c==0xe0&&a<0xa0)||(c==0xed&&a>=0xa0))return -1;
		*codepoint=((c&0x0f)<<12)|((a&0x3f)<<6)|(b&0x3f);return 0;
	}
	if(c>=0xf0&&c<=0xf4){
		if(!(a=(unsigned char)*(*text)++)||(a&0xc0)!=0x80)return -1;
		if(!(b=(unsigned char)*(*text)++)||(b&0xc0)!=0x80)return -1;
		if(!(d=(unsigned char)*(*text)++)||(d&0xc0)!=0x80)return -1;
		if(
			(c==0xf0&&a<0x90)||(c==0xf4&&a>=0x90))return -1;
		*codepoint=((c&7)<<18)|((a&0x3f)<<12)|((b&0x3f)<<6)|(d&0x3f);return 0;
	}
	return -1;
}

static int utf8_valid(const char*text){
	uint32_t codepoint;
	while(*text)if(utf8_next(&text,&codepoint)<0)return 0;
	return 1;
}

static int ascii_valid(const char*text){
	for(const unsigned char*byte=(const unsigned char*)text;*byte;byte++)
		if(*byte>=0x80)return 0;
	return 1;
}

static char*resolve_path(const char*path){
	char*link=malloc(4096),*result=strdup(path);
	if(!link||!result){free(link),free(result);return NULL;}
	for(unsigned depth=0;result&&depth<40;depth++){
		struct stat status;
		ssize_t length;
		char*slash,*next;
		if(lstat(result,&status)<0||!S_ISLNK(status.st_mode)){
			free(link);return result;
		}
		length=readlink(result,link,4095);
		if(length<0||length>=4095){
			free(link),free(result);return errno=EINVAL,NULL;
		}
		link[length]=0;
		if(link[0]=='/')next=strdup(link);
		else if((slash=strrchr(result,'/'))){
			if(slash==result)next=asprintf(&next,"/%s",link)<0?NULL:next;
			else if(asprintf(&next,"%.*s/%s",(int)(slash-result),result,link)<0)next=NULL;
		}else if(asprintf(&next,"%s",link)<0)next=NULL;
		free(result),result=next;
	}
	free(link),free(result),errno=ELOOP;
	return NULL;
}

static int text_printf(struct text_buffer*buffer,const char*format,...){
	va_list arguments;
	char*text;
	int length;
	va_start(arguments,format);
	length=vasprintf(&text,format,arguments);
	va_end(arguments);
	if(length<0)return -1;
	if(text_append(buffer,text,length)<0){free(text);return -1;}
	free(text);
	return 0;
}

const char*regedit_type_name(hive_type type){
	switch(type){
	case hive_t_REG_NONE:return "REG_NONE";
	case hive_t_REG_SZ:return "REG_SZ";
	case hive_t_REG_EXPAND_SZ:return "REG_EXPAND_SZ";
	case hive_t_REG_BINARY:return "REG_BINARY";
	case hive_t_REG_DWORD:return "REG_DWORD";
	case hive_t_REG_DWORD_BIG_ENDIAN:return "REG_DWORD_BIG_ENDIAN";
	case hive_t_REG_LINK:return "REG_LINK";
	case hive_t_REG_MULTI_SZ:return "REG_MULTI_SZ";
	case hive_t_REG_RESOURCE_LIST:return "REG_RESOURCE_LIST";
	case hive_t_REG_FULL_RESOURCE_DESCRIPTOR:return "REG_FULL_RESOURCE_DESCRIPTOR";
	case hive_t_REG_RESOURCE_REQUIREMENTS_LIST:return "REG_RESOURCE_REQUIREMENTS_LIST";
	case hive_t_REG_QWORD:return "REG_QWORD";
	default:return "REG_UNKNOWN";
	}
}

int regedit_type_parse(const char*name,hive_type*type){
	static const struct{
		const char*name;
		hive_type type;
	}types[]={
		{"REG_NONE",hive_t_REG_NONE},{"REG_SZ",hive_t_REG_SZ},
		{"REG_EXPAND_SZ",hive_t_REG_EXPAND_SZ},{"REG_BINARY",hive_t_REG_BINARY},
		{"REG_DWORD",hive_t_REG_DWORD},{"REG_DWORD_BIG_ENDIAN",hive_t_REG_DWORD_BIG_ENDIAN},
		{"REG_LINK",hive_t_REG_LINK},{"REG_MULTI_SZ",hive_t_REG_MULTI_SZ},
		{"REG_RESOURCE_LIST",hive_t_REG_RESOURCE_LIST},
		{"REG_FULL_RESOURCE_DESCRIPTOR",hive_t_REG_FULL_RESOURCE_DESCRIPTOR},
		{"REG_RESOURCE_REQUIREMENTS_LIST",hive_t_REG_RESOURCE_REQUIREMENTS_LIST},
		{"REG_QWORD",hive_t_REG_QWORD},
	};
	char*end;
	unsigned long value;
	if(!name||!type)return -(errno=EINVAL);
	for(size_t index=0;index<sizeof(types)/sizeof(types[0]);index++)
		if(!strcasecmp(name,types[index].name)){*type=types[index].type;return 0;}
	errno=0,value=strtoul(name,&end,0);
	if(errno||end==name||*end||value>0xffffffffUL)return -(errno=EINVAL);
	*type=(hive_type)value;
	return 0;
}

static char*path_normalize(const char*path){
	char*result;
	size_t length;
	if(!path)path="";
	while(*path=='\\')path++;
	length=strlen(path);
	while(length&&path[length-1]=='\\')length--;
	if(!(result=strndup(path,length)))return NULL;
	if(strstr(result,"\\\\")){free(result);return errno=EINVAL,NULL;}
	return result;
}

static uint32_t header_u32(const uint8_t*data,size_t offset){
	return (uint32_t)data[offset]|((uint32_t)data[offset+1]<<8)|
		((uint32_t)data[offset+2]<<16)|((uint32_t)data[offset+3]<<24);
}

static bool sequence_after(uint32_t first,uint32_t second){
	uint32_t distance=first-second;
	return distance&&distance<UINT32_C(0x80000000);
}

static void log_hash_word(uint32_t*low,uint32_t*high,uint32_t word){
	*low+=word,*high^=*low;
	*low=(*low<<20|*low>>12)+*high;
	*high=(*high<<9|*high>>23)^*low;
	*low=(*low<<27|*low>>5)+*high;
	*high=*high<<19|*high>>13;
}

static bool log_hash(FILE*file,const uint8_t*data,size_t length,const uint8_t*expected){
	uint32_t low=UINT32_C(0x7a4e55c5),high=UINT32_C(0x82ef4d88);
	uint8_t buffer[512];
	while(length){
		size_t chunk=length<sizeof(buffer)?length:sizeof(buffer);
		if(file){
			if(fread(buffer,1,chunk,file)!=chunk)return false;
			data=buffer;
		}
		for(size_t offset=0;offset<chunk;offset+=4)
			log_hash_word(&low,&high,header_u32(data,offset));
		length-=chunk;
		if(!file)data+=chunk;
	}
	log_hash_word(&low,&high,0x80),log_hash_word(&low,&high,0);
	return low==header_u32(expected,0)&&high==header_u32(expected,4);
}

static int log_needs_replay(const char*path,uint32_t sequence,bool*present){
	uint8_t base[512],entry[40];
	uint32_t checksum=0,type,start;
	struct stat status;
	FILE*file=fopen(path,"rb");
	int result=0;
	if(!file)return errno==ENOENT?0:-1;
	if(fstat(fileno(file),&status)<0){fclose(file);return -1;}
	if(status.st_size>0)*present=true;
	if(fread(base,1,sizeof(base),file)!=sizeof(base))goto done;
	if(memcmp(base,"regf",4))goto done;
	for(size_t offset=0;offset<508;offset+=4)checksum^=header_u32(base,offset);
	if(checksum==UINT32_MAX)checksum--;
	else if(!checksum)checksum=1;
	start=header_u32(base,4),type=header_u32(base,28);
	if(checksum!=header_u32(base,508)||start!=header_u32(base,8)||
		header_u32(base,20)!=1||header_u32(base,32)!=1)goto done;
	if(type==1||type==2){
		if(status.st_size>=1536&&fread(entry,1,4,file)==4&&
			!memcmp(entry,"DIRT",4)&&sequence_after(start,sequence))result=1;
	}else if(type==6){
		off_t offset=512;
		while(status.st_size-offset>=40&&fread(entry,1,40,file)==40){
			uint32_t size=header_u32(entry,4),pages=header_u32(entry,20);
			if(memcmp(entry,"HvLE",4)||size<512||size%512||
				size>status.st_size-offset||header_u32(entry,12)!=start||
				!header_u32(entry,16)||header_u32(entry,16)%4096||
				!pages||pages>(size-40)/8||
				!log_hash(NULL,entry,32,entry+32)||
				!log_hash(file,NULL,size-40,entry+24))break;
			/* Newer log records require recovery before we may edit. */
			if(sequence_after(start,sequence)){result=1;break;}
			offset+=size,start++;
			if(fseek(file,offset,SEEK_SET)<0){result=-1;break;}
		}
	}
done:
	if(ferror(file))result=-1;
	fclose(file);
	return result;
}

int regedit_open(regedit_hive*hive,const char*path,bool dry_run){
	FILE*header;
	uint8_t base[36];
	uint32_t sequence1,sequence2,file_type,format;
	char*log;
	if(!hive||!path||!path[0])return -(errno=EINVAL);
	memset(hive,0,sizeof(*hive));
	if(!(hive->path=strdup(path)))return -1;
	hive->dry_run=dry_run;
	if(!(header=fopen(path,"rb")))goto fail;
	if(fread(base,1,sizeof(base),header)!=sizeof(base)){
		fclose(header);goto fail;
	}
	fclose(header);
	sequence1=header_u32(base,4),sequence2=header_u32(base,8);
	file_type=header_u32(base,28),format=header_u32(base,32);
	hive->recovery=sequence1!=sequence2||file_type!=0||format!=1;
	if(!(log=malloc(strlen(path)+6)))goto fail;
	for(unsigned index=1;index<=2;index++){
		int replay;
		sprintf(log,"%s.LOG%u",path,index);
		replay=log_needs_replay(log,sequence2,&hive->logs);
		if(replay<0){free(log);goto fail;}
		if(replay)hive->recovery=true;
	}
	free(log);
	if(hive->recovery)hive->dry_run=true;
	if(!(hive->hive=hivex_open(path,HIVEX_OPEN_WRITE))){
		goto fail;
	}
	return 0;
fail:
	free(hive->path),hive->path=NULL;
	return -1;
}

void regedit_close(regedit_hive*hive){
	if(!hive)return;
	if(hive->hive)hivex_close(hive->hive);
	free(hive->path),free(hive->prefix);
	memset(hive,0,sizeof(*hive));
}

int regedit_set_prefix(regedit_hive*hive,const char*prefix){
	static const char*const roots[]={
		"HKEY_LOCAL_MACHINE","HKEY_CURRENT_USER","HKEY_USERS",
		"HKEY_CLASSES_ROOT","HKEY_CURRENT_CONFIG",
	};
	char*copy=NULL;
	bool valid=!prefix||!*prefix;
	if(!hive)return -(errno=EINVAL);
	for(size_t index=0;prefix&&index<sizeof(roots)/sizeof(roots[0]);index++){
		size_t length=strlen(roots[index]);
		if(!strncasecmp(prefix,roots[index],length)&&
			(!prefix[length]||prefix[length]=='\\'))valid=true;
	}
	if(!valid)return -(errno=EINVAL);
	if(prefix&&*prefix){
		size_t length=strlen(prefix);
		while(length&&prefix[length-1]=='\\')length--;
		if(!(copy=strndup(prefix,length)))return -1;
	}
	free(hive->prefix),hive->prefix=copy;
	return 0;
}

int regedit_commit(regedit_hive*hive){
	char*temp,*resolved,*slash,*directory;
	struct stat status;
	int descriptor,sync,result=-1,saved;
	if(!hive||!hive->hive)return -(errno=EINVAL);
	if(!hive->dirty||hive->dry_run)return 0;
	if(hive->recovery)return -(errno=EROFS);
	if(hive->failed)return -(errno=EIO);
	if(!(resolved=resolve_path(hive->path)))return -1;
	if(stat(resolved,&status)<0){free(resolved);return -1;}
	if(!(temp=malloc(strlen(resolved)+16))){free(resolved);return -1;}
	sprintf(temp,"%s.tmp.XXXXXX",resolved);
	if((descriptor=mkstemp(temp))<0)goto done;
	close(descriptor);
	if(hivex_commit(hive->hive,temp,0)<0)goto fail;
	if((descriptor=open(temp,O_RDONLY))<0)goto fail;
	if(fsync(descriptor)<0){close(descriptor);goto fail;}
	if(close(descriptor)<0)goto fail;
	(void)chmod(temp,status.st_mode&0777);
	if(rename(temp,resolved)<0)goto fail;
	slash=strrchr(resolved,'/');
	if(!slash)directory=strdup(".");
	else if(slash==resolved)directory=strdup("/");
	else directory=strndup(resolved,(size_t)(slash-resolved));
	if(!directory)goto fail;
	sync=open(directory,O_RDONLY|O_DIRECTORY),free(directory);
	if(sync<0||fsync(sync)<0){if(sync>=0)close(sync);goto fail;}
	close(sync);
	hive->dirty=false,result=0;
	goto done;
	fail:
	saved=errno,unlink(temp),errno=saved;
	done:
	free(temp),free(resolved);
	return result;
}

hive_node_h regedit_node(regedit_hive*hive,const char*path,bool create){
	hive_node_h node;
	char*normalized,*component,*next;
	if(!hive||!hive->hive)return 0;
	if(create&&hive->recovery)return errno=EROFS,0;
	if(!(normalized=path_normalize(path)))return 0;
	node=hivex_root(hive->hive);
	for(component=normalized;*component;component=next){
		hive_node_h child;
		if((next=strchr(component,'\\'))){*next=0;next++;}
		else next=component+strlen(component);
		errno=0;
		child=hivex_node_get_child(hive->hive,node,component);
		if(!child&&errno){free(normalized);return 0;}
		if(!child)errno=ENOENT;
		if(!child&&create){
			if(!ascii_valid(component)||!ascii_valid(next)){
				free(normalized);errno=ENOTSUP;return 0;
			}
			child=hivex_node_add_child(hive->hive,node,component);
			if(!child)hive->failed=true;
			if(child)hive->dirty=true;
		}
		if(!child){free(normalized);return 0;}
		node=child;
	}
	free(normalized);
	return node;
}

char*regedit_key_path(regedit_hive*hive,hive_node_h node){
	hive_node_h root,parent;
	hive_node_h*seen;
	struct text_buffer buffer={0};
	size_t count=0;
	char**parts=NULL;
	if(!hive||!hive->hive||!node)return NULL;
	if(!(seen=malloc(512*sizeof(*seen))))return NULL;
	root=hivex_root(hive->hive);
	while(node&&node!=root){
		char*name=hivex_node_name(hive->hive,node);
		char**next;
		if(count==512){errno=ELOOP;goto fail;}
		for(size_t index=0;index<count;index++)if(seen[index]==node){errno=ELOOP;goto fail;}
		seen[count]=node;
		if(!name)goto fail;
		if(!(next=realloc(parts,sizeof(*parts)*(count+1)))){free(name);goto fail;}
		parts=next,parts[count++]=name;
		parent=hivex_node_parent(hive->hive,node);
		if(!parent||parent==node)goto fail;
		node=parent;
	}
	if(text_append(&buffer,"\\",1)<0)goto fail;
	for(size_t index=count;index>0;index--){
		if(buffer.length>1&&text_append(&buffer,"\\",1)<0)goto fail;
		if(text_append(&buffer,parts[index-1],strlen(parts[index-1]))<0)goto fail;
	}
	for(size_t index=0;index<count;index++)free(parts[index]);
	free(parts),free(seen);
	return buffer.data?buffer.data:strdup("");
	fail:
	for(size_t index=0;index<count;index++)free(parts[index]);
	free(parts),free(seen),free(buffer.data);
	return NULL;
}

int regedit_mkdir(regedit_hive*hive,const char*path){
	return regedit_node(hive,path,true)?0:-1;
}

static bool preflight_error(int error){
	return error==EROFS||error==EFBIG||error==EINVAL||error==ERANGE||
		error==ENOENT||error==EFAULT||error==ELOOP||error==ENOTSUP;
}

int regedit_delete_key(regedit_hive*hive,const char*path){
	int error;
	if(hive&&hive->recovery)return -(errno=EROFS);
	hive_node_h node=regedit_node(hive,path,false);
	if(!node)return -1;
	if(node==hivex_root(hive->hive))return -(errno=EINVAL);
	if(hivex_node_delete_child(hive->hive,node)<0){
		error=errno;
		if(!preflight_error(error))hive->failed=true;
		return -(errno=error);
	}
	hive->dirty=true;
	return 0;
}

int regedit_delete_value(regedit_hive*hive,const char*path,const char*name){
	hive_node_h node;
	if(hive&&hive->recovery)return -(errno=EROFS);
	if(!(node=regedit_node(hive,path,false)))return -1;
	if(hivex_node_delete_value(hive->hive,node,name?name:"")<0)return -1;
	hive->dirty=true;
	return 0;
}

int regedit_set_value(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,const void*data,size_t length
){
	hive_node_h node;
	hive_set_value value;
	int error;
	if(hive&&hive->recovery)return -(errno=EROFS);
	if((length&&!data)||!utf8_valid(name?name:""))return -(errno=EINVAL);
	if(length>16344)return -(errno=EFBIG);
	if((node=regedit_node(hive,path,false))){
		hive_value_h*values=hivex_node_values(hive->hive,node);
		if(!values)return -1;
		for(size_t index=0;values[index];index++){
			size_t existing;
			if(hivex_value_type(hive->hive,values[index],NULL,&existing)<0){
				free(values);return -1;
			}
			if(existing>16344){free(values);return -(errno=EFBIG);}
		}
		free(values);
	}else if(errno!=ENOENT)return -1;
	if(!(node=regedit_node(hive,path,true)))return -1;
	value.key=(char*)(name?name:""),value.t=type,value.len=length;
	value.value=(char*)(data?data:"");
	if(hivex_node_set_value(hive->hive,node,&value,0)<0){
		error=errno;
		if(!preflight_error(error))hive->failed=true;
		return -(errno=error);
	}
	hive->dirty=true;
	return 0;
}

static int utf8_to_utf16le(const char*text,void**result,size_t*length){
	size_t used=0,allocated=strlen(text)*2+2;
	unsigned char*output;
	if(!(output=malloc(allocated)))return -1;
	while(*text){
		uint32_t codepoint;
		if(utf8_next(&text,&codepoint)<0){free(output);errno=EILSEQ;return -1;}
		if(codepoint>=0x10000){
			uint32_t high=0xd800|((codepoint-0x10000)>>10);
			uint32_t low=0xdc00|((codepoint-0x10000)&0x3ff);
			output[used++]=high&0xff,output[used++]=high>>8;
			output[used++]=low&0xff,output[used++]=low>>8;
		}else output[used++]=codepoint&0xff,output[used++]=codepoint>>8;
	}
	output[used++]=0,output[used++]=0;
	*result=output,*length=used;
	return 0;
}

static int utf16le_to_utf8(const void*data,size_t length,char**result,size_t*result_length){
	const unsigned char*input=data;
	char*output;
	size_t used=0;
	if(!(output=malloc(length*2+1)))return -1;
	for(size_t index=0;index+1<length;){
		uint32_t codepoint=input[index]|((uint32_t)input[index+1]<<8);
		index+=2;
		if(!codepoint)break;
		if(codepoint>=0xd800&&codepoint<=0xdbff){
			uint32_t low;
			if(index+1>=length)goto invalid;
			low=input[index]|((uint32_t)input[index+1]<<8),index+=2;
			if(low<0xdc00||low>0xdfff)goto invalid;
			codepoint=0x10000+((codepoint-0xd800)<<10)+(low-0xdc00);
		}else if(codepoint>=0xdc00&&codepoint<=0xdfff)goto invalid;
		if(codepoint<0x80)output[used++]=codepoint;
		else if(codepoint<0x800){
			output[used++]=0xc0|(codepoint>>6);
			output[used++]=0x80|(codepoint&0x3f);
		}else if(codepoint<0x10000){
			output[used++]=0xe0|(codepoint>>12);
			output[used++]=0x80|((codepoint>>6)&0x3f);
			output[used++]=0x80|(codepoint&0x3f);
		}else{
			output[used++]=0xf0|(codepoint>>18);
			output[used++]=0x80|((codepoint>>12)&0x3f);
			output[used++]=0x80|((codepoint>>6)&0x3f);
			output[used++]=0x80|(codepoint&0x3f);
		}
	}
	output[used]=0;
	*result=output,*result_length=used;
	return 0;
	invalid:
	free(output),errno=EILSEQ;
	return -1;
}

static int parse_binary(const char*text,void**result,size_t*length){
	unsigned char*data=NULL;
	size_t used=0,capacity=0;
	while(*text){
		unsigned value=0;int digits=0;
		while(*text==' '||*text==','||*text=='\\'||*text=='\t'||*text=='\r')text++;
		if(!*text)break;
		if(text[0]=='0'&&(text[1]=='x'||text[1]=='X'))text+=2;
		while(digits<2&&isxdigit((unsigned char)*text)){
			value=(value<<4)|(isdigit((unsigned char)*text)?
				*text-'0':tolower((unsigned char)*text)-'a'+10);
			text++,digits++;
		}
		if(!digits){free(data);return -(errno=EINVAL);}
		if(used==capacity){
			unsigned char*next;
			capacity=capacity?capacity*2:128;
			if(!(next=realloc(data,capacity))){free(data);return -1;}
			data=next;
		}
		data[used++]=value;
	}
	*result=data,*length=used;
	return 0;
}

static int parse_quoted(const char*input,char**result,const char**end);

char*regedit_multi_text(const void*data,size_t length){
	const unsigned char*bytes=data;
	struct text_buffer buffer={0};
	size_t offset=0;
	if(length<2||length%2||bytes[length-1]||bytes[length-2])return errno=EINVAL,NULL;
	while(offset<length-2){
		size_t end=offset,text_length;
		char*text;
		while(end+1<length&&(bytes[end]||bytes[end+1]))end+=2;
		if(end>=length-2){errno=EINVAL;goto fail;}
		if(utf16le_to_utf8(bytes+offset,end-offset,&text,&text_length)<0)goto fail;
		if(text_append(&buffer,"\"",1)<0){free(text);goto fail;}
		for(size_t index=0;index<text_length;index++){
			const char*escape=NULL;
			switch(text[index]){
			case '\\':escape="\\\\";break;
			case '"':escape="\\\"";break;
			case '\n':escape="\\n";break;
			case '\r':escape="\\r";break;
			case '\t':escape="\\t";break;
			}
			if(text_append(&buffer,escape?escape:text+index,escape?2:1)<0){
				free(text);goto fail;
			}
		}
		free(text);
		if(text_append(&buffer,"\"\n",2)<0)goto fail;
		offset=end+2;
	}
	return buffer.data?buffer.data:strdup("");
	fail:
	free(buffer.data);
	return NULL;
}

static int parse_multi(const char*text,void**data,size_t*length){
	struct text_buffer buffer={0};
	const char*cursor=text;
	while(*cursor==' '||*cursor=='\t'||*cursor=='\n'||*cursor=='\r')cursor++;
	if(*cursor&&*cursor!='"')return -(errno=EINVAL);
	while(*cursor){
		struct text_buffer part={0};
		void*entry=NULL;
		size_t entry_length;
		if(*cursor++!='"'){errno=EINVAL;goto fail;}
		while(*cursor&&*cursor!='"'){
			char character=*cursor++;
			if(character=='\\')switch(*cursor++){
			case 'n':character='\n';break;
			case 'r':character='\r';break;
			case 't':character='\t';break;
			case '\\':character='\\';break;
			case '"':character='"';break;
			default:free(part.data);errno=EINVAL;goto fail;
			}
			if(text_append(&part,&character,1)<0){free(part.data);goto fail;}
		}
		if(*cursor++!='"'){free(part.data);errno=EINVAL;goto fail;}
		if(utf8_to_utf16le(part.data?part.data:"",&entry,&entry_length)<0){
			free(part.data);goto fail;
		}
		free(part.data);
		if(text_append(&buffer,entry,entry_length)<0){free(entry);goto fail;}
		free(entry);
		while(*cursor==' '||*cursor=='\t'||*cursor=='\n'||*cursor=='\r')cursor++;
	}
	if(text_append(&buffer,"\0\0",2)<0)goto fail;
	*data=buffer.data,*length=buffer.length;
	return 0;
	fail:
	free(buffer.data);
	return -1;
}

int regedit_set_text(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,const char*text
){
	void*data=NULL;
	size_t length=0;
	int result,saved;
	if(!text)text="";
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		if(utf8_to_utf16le(text,&data,&length)<0)return -1;
	break;
	case hive_t_REG_MULTI_SZ:
		if(parse_multi(text,&data,&length)<0)return -1;
	break;
	case hive_t_REG_DWORD:{
		char*end;unsigned long value;uint32_t dword;
		errno=0,value=strtoul(text,&end,0);
		if(errno||end==text||*end||value>UINT32_MAX)return -(errno=EINVAL);
		dword=value;
		if(!(data=malloc(4)))return -1;
		memcpy(data,&dword,4),length=4;
	}break;
	case hive_t_REG_QWORD:{
		char*end;unsigned long long value;uint64_t qword;
		errno=0,value=strtoull(text,&end,0);
		if(errno||end==text||*end)return -(errno=EINVAL);
		qword=value;
		if(!(data=malloc(8)))return -1;
		memcpy(data,&qword,8),length=8;
	}break;
	default:
		if(parse_binary(text,&data,&length)<0)return -1;
	}
	result=regedit_set_value(hive,path,name,type,data,length);
	saved=errno,free(data),errno=saved;
	return result;
}

int regedit_get_value(
	regedit_hive*hive,const char*path,const char*name,regedit_data*value
){
	hive_node_h node=regedit_node(hive,path,false);
	hive_value_h item;
	if(!node||!value)return -1;
	item=hivex_node_get_value(hive->hive,node,name?name:"");
	if(!item)return -(errno=ENOENT);
	memset(value,0,sizeof(*value));
	if(!(value->data=hivex_value_value(hive->hive,item,&value->type,&value->length)))return -1;
	return 0;
}

void regedit_data_free(regedit_data*value){
	if(!value)return;
	free(value->data);
	memset(value,0,sizeof(*value));
}

static void print_hexdump(const void*data,size_t length,FILE*output){
	const unsigned char*bytes=data;
	for(size_t offset=0;offset<length;offset+=16){
		fprintf(output,"\t%08zx  ",offset);
		for(size_t index=0;index<16;index++)
			if(index<length-offset)fprintf(output,"%02x ",bytes[offset+index]);
			else fprintf(output,"   ");
		fprintf(output," |");
		for(size_t index=0;index<16&&index<length-offset;index++){
			unsigned char character=bytes[offset+index];
			fputc(isprint(character)?character:'.',output);
		}
		fprintf(output,"|\n");
	}
}

int regedit_print_value(
	regedit_hive*hive,hive_node_h key,const char*name,FILE*output
){
	hive_value_h value;
	hive_type type;
	size_t length;
	char*key_name=NULL;
	if(!hive||!key||!output)return -(errno=EINVAL);
	value=hivex_node_get_value(hive->hive,key,name?name:"");
	if(!value)return -(errno=ENOENT);
	if(hivex_value_type(hive->hive,value,&type,&length)<0)return -1;
	if(!name){
		key_name=hivex_value_key(hive->hive,value);
		if(!key_name)return -1;
		name=key_name;
	}
	fprintf(output,"\t%s\t%s\t",name&&name[0]?name:"(Default)",regedit_type_name(type));
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:{
		char*text=hivex_value_string(hive->hive,value);
		if(!text){free(key_name);return -1;}
		fprintf(output,"%s\n",text);
		free(text);
	}break;
	case hive_t_REG_MULTI_SZ:{
		char**strings=hivex_value_multiple_strings(hive->hive,value);
		if(!strings){free(key_name);return -1;}
		fputc('\n',output);
		for(size_t index=0;strings[index];index++){
			fprintf(output,"\t\t[%zu] %s\n",index,strings[index]);
			free(strings[index]);
		}
		free(strings);
	}break;
	case hive_t_REG_DWORD:
		errno=0;
		uint32_t dword=(uint32_t)hivex_value_dword(hive->hive,value);
		if(errno){free(key_name);return -1;}
		fprintf(output,"0x%08x\n",dword);
	break;
	case hive_t_REG_QWORD:
		errno=0;
		uint64_t qword=(uint64_t)hivex_value_qword(hive->hive,value);
		if(errno){free(key_name);return -1;}
		fprintf(output,"0x%016llx\n",(unsigned long long)qword);
	break;
	default:{
		size_t read_length;
		char*data=hivex_value_value(hive->hive,value,&type,&read_length);
		if(!data){free(key_name);return -1;}
		fprintf(output,"%zu bytes\n",read_length);
		print_hexdump(data,read_length,output);
		free(data);
	}
	}
	free(key_name);
	return 0;
}

int regedit_list(regedit_hive*hive,const char*path,FILE*output){
	hive_node_h node=regedit_node(hive,path,false);
	hive_node_h*children;
	hive_value_h*values;
	char*key_path;
	if(!node||!output)return -1;
	if(!(key_path=regedit_key_path(hive,node)))return -1;
	fprintf(output,"[%s]\n",key_path);
	free(key_path);
	if(!(children=hivex_node_children(hive->hive,node)))return -1;
	for(size_t index=0;children[index];index++){
		char*name=hivex_node_name(hive->hive,children[index]);
		if(!name){free(children);return -1;}
		fprintf(output,"\t<Key> %s\n",name);
		free(name);
	}
	free(children);
	if(!(values=hivex_node_values(hive->hive,node)))return -1;
	for(size_t index=0;values[index];index++){
		char*name=hivex_value_key(hive->hive,values[index]);
		if(!name||regedit_print_value(hive,node,name,output)<0){
			free(name),free(values);return -1;
		}
		free(name);
	}
	free(values);
	return 0;
}

static int dump_key(
	regedit_hive*hive,hive_node_h node,const char*path,
	FILE*output,struct seen_nodes*seen,size_t depth
){
	hive_node_h*children;
	hive_value_h*values;
	if(seen_node(seen,node,depth)<0)return -1;
	fprintf(output,"[\\%s]\n",path);
	if(!(values=hivex_node_values(hive->hive,node)))return -1;
	for(size_t index=0;values[index];index++){
		char*name=hivex_value_key(hive->hive,values[index]);
		if(!name||regedit_print_value(hive,node,name,output)<0){
			free(name),free(values);return -1;
		}
		free(name);
	}
	free(values);
	if(!(children=hivex_node_children(hive->hive,node)))return -1;
	for(size_t index=0;children[index];index++){
		char*name=hivex_node_name(hive->hive,children[index]);
		char*child_path;
		if(!name){free(children);return -1;}
		if(*path?asprintf(&child_path,"%s\\%s",path,name)<0:
			!(child_path=strdup(name))){free(name);free(children);return -1;}
		int result=dump_key(hive,children[index],child_path,output,seen,depth+1);
		free(child_path),free(name);
		if(result<0){free(children);return -1;}
	}
	free(children);
	return 0;
}

int regedit_dump(regedit_hive*hive,const char*path,FILE*output){
	hive_node_h node=regedit_node(hive,path,false);
	char*relative;
	struct seen_nodes seen={0};
	int result;
	if(!node)return -1;
	if(!(relative=path_normalize(path)))return -1;
	result=dump_key(hive,node,relative,output,&seen,0);
	free(relative),free(seen.slots);
	return result;
}

static int append_escaped(struct text_buffer*buffer,const char*text){
	for(;*text;text++){
		if((unsigned char)*text<0x20)return -(errno=EINVAL);
		if(*text=='\\'||*text=='"')if(text_append(buffer,"\\",1)<0)return -1;
		if(text_append(buffer,text,1)<0)return -1;
	}
	return 0;
}

static int export_key_name_valid(const char*name){
	if(!name||!*name)return 0;
	for(const unsigned char*text=(const unsigned char*)name;*text;text++)
		if(*text<0x20||*text=='\\'||*text==']')return 0;
	return utf8_valid(name);
}

static int export_value(
	regedit_hive*hive,hive_value_h item,
	struct text_buffer*buffer
){
	hive_type type;
	size_t length;
	char*name=hivex_value_key(hive->hive,item);
	char*data=hivex_value_value(hive->hive,item,&type,&length);
	int result=-1;
	if(!name||!data)goto done;
	if(name[0]){
		if(text_append(buffer,"\"",1)<0||append_escaped(buffer,name)<0||
			text_append(buffer,"\"=",2)<0)goto done;
	}else if(text_append(buffer,"@=",2)<0)goto done;
	if(type==hive_t_REG_DWORD&&length==4){
		uint32_t dword;
		memcpy(&dword,data,4);
		if(text_printf(buffer,"dword:%08x\n",dword)<0)goto done;
	}else{
		if(text_printf(buffer,"hex(%x):",type)<0)goto done;
		for(size_t index=0;index<length;index++){
			if(index&&text_append(buffer,",",1)<0)goto done;
			if(text_printf(buffer,"%02x",(unsigned char)data[index])<0)goto done;
		}
		if(text_append(buffer,"\n",1)<0)goto done;
	}
	result=0;
	done:
	free(name),free(data);
	return result;
}

static int export_key(
	regedit_hive*hive,hive_node_h node,const char*path,
	struct text_buffer*buffer,struct seen_nodes*seen,size_t depth
){
	hive_node_h*children;
	hive_value_h*values;
	if(seen_node(seen,node,depth)<0)return -1;
	if(hive->prefix){
		if(text_printf(buffer,"[%s%s%s]\r\n",hive->prefix,
			*path?"\\":"",path)<0)return -1;
	}else if(text_printf(buffer,"[\\%s]\r\n",path)<0)return -1;
	if(!(values=hivex_node_values(hive->hive,node)))return -1;
	{
		for(size_t index=0;values[index];index++)
			if(export_value(hive,values[index],buffer)<0){free(values);return -1;}
		free(values);
	}
	if(text_append(buffer,"\r\n",2)<0)return -1;
	if(!(children=hivex_node_children(hive->hive,node)))return -1;
	{
		for(size_t index=0;children[index];index++){
			char*name=hivex_node_name(hive->hive,children[index]),*child_path;
			if(!export_key_name_valid(name)){
				free(name),free(children);return -(errno=EINVAL);
			}
			if(*path?asprintf(&child_path,"%s\\%s",path,name)<0:
				!(child_path=strdup(name))){free(name),free(children);return -1;}
			int result=export_key(hive,children[index],child_path,buffer,seen,depth+1);
			free(child_path),free(name);
			if(result<0){free(children);return -1;}
		}
		free(children);
	}
	return 0;
}

int regedit_export(regedit_hive*hive,const char*path,const char*file){
	struct text_buffer buffer={0};
	hive_node_h node=regedit_node(hive,path,false);
	void*utf16=NULL;
	size_t utf16_length;
	char*relative;
	struct seen_nodes seen={0};
	FILE*output=NULL;
	char*temporary=NULL;
	bool created=false;
	int descriptor,result=-1,saved;
	if(!node)return -1;
	if(!(relative=path_normalize(path)))return -1;
	if(text_append(&buffer,"Windows Registry Editor Version 5.00\r\n\r\n",
		strlen("Windows Registry Editor Version 5.00\r\n\r\n"))<0)goto done;
	if(export_key(hive,node,relative,&buffer,&seen,0)<0)goto done;
	if(utf8_to_utf16le(buffer.data,&utf16,&utf16_length)<0)goto done;
	if(asprintf(&temporary,"%s.tmp.XXXXXX",file)<0)goto done;
	if((descriptor=mkstemp(temporary))<0)goto done;
	created=true;
	if(!(output=fdopen(descriptor,"wb"))){close(descriptor);goto done;}
	if(fwrite("\xff\xfe",1,2,output)!=2)goto done;
	if(fwrite(utf16,1,utf16_length-2,output)!=utf16_length-2)goto done;
	if(fclose(output)<0){output=NULL;goto done;}
	output=NULL;
	if(rename(temporary,file)<0)goto done;
	result=0;
	done:
	saved=errno;
	if(output)fclose(output);
	if(created)unlink(temporary);
	free(relative),free(seen.slots);
	free(temporary),free(utf16),free(buffer.data),errno=saved;
	return result;
}

static int read_utf8_file(const char*file,char**result){
	FILE*input;
	long size;
	unsigned char*buffer;
	if(!(input=fopen(file,"rb")))return -1;
	if(fseek(input,0,SEEK_END)<0||(size=ftell(input))<0||
		fseek(input,0,SEEK_SET)<0){fclose(input);return -1;}
	if(!(buffer=malloc((size_t)size+1))){fclose(input);return -1;}
	if(fread(buffer,1,(size_t)size,input)!=(size_t)size){free(buffer);fclose(input);return -1;}
	fclose(input);
	if(size>=2&&buffer[0]==0xff&&buffer[1]==0xfe){
		char*text;size_t length;
		if(utf16le_to_utf8(buffer+2,(size_t)size-2,&text,&length)<0){
			free(buffer);
			return -1;
		}
		free(buffer),buffer=(unsigned char*)text;
	}else if(size>=3&&buffer[0]==0xef&&buffer[1]==0xbb&&buffer[2]==0xbf)
		memmove(buffer,buffer+3,(size_t)size-3),size-=3,buffer[size]=0;
	else buffer[size]=0;
	*result=(char*)buffer;
	return 0;
}

static char*trim(char*text){
	char*end;
	while(*text==' '||*text=='\t'||*text=='\r')text++;
	end=text+strlen(text);
	while(end>text&&(end[-1]==' '||end[-1]=='\t'||end[-1]=='\r'))*--end=0;
	return text;
}

static int parse_quoted(const char*input,char**result,const char**end){
	struct text_buffer buffer={0};
	if(*input!='"')return -(errno=EINVAL);
	input++;
	while(*input&&*input!='"'){
		if(*input=='\\'&&(input[1]=='"'||input[1]=='\\'))input++;
		if(text_append(&buffer,input,1)<0){free(buffer.data);return -1;}
		input++;
	}
	if(*input!='"'){free(buffer.data);return -(errno=EINVAL);}
	if(!buffer.data&&!(buffer.data=strdup("")))return -1;
	*result=buffer.data,*end=input+1;
	return 0;
}

static int parse_hex_value(
	const char*input,void**result,size_t*length,hive_type*type
){
	unsigned char*data=NULL;
	size_t used=0,capacity=0;
	hive_type value_type=hive_t_REG_BINARY;
	if(strncasecmp(input,"hex",3))return -(errno=EINVAL);
	input+=3;
	if(*input=='('){
		char*end;
		unsigned long value;
		errno=0,value=strtoul(input+1,&end,16);
		if(errno||end==input+1||*end!=')'||value>0xffffffffUL)return -(errno=EINVAL);
		value_type=(hive_type)value,input=end+1;
	}
	if(*input++!=':'){free(data);return -(errno=EINVAL);}
	while(*input){
		unsigned value=0;int digits=0;
		while(*input==' '||*input=='\t'||*input==',')input++;
		if(!*input)break;
		while(digits<2&&isxdigit((unsigned char)*input)){
			value=(value<<4)|(isdigit((unsigned char)*input)?
				*input-'0':tolower((unsigned char)*input)-'a'+10);
			input++,digits++;
		}
		if(!digits){free(data);return -(errno=EINVAL);}
		if(used==capacity){
			unsigned char*next;
			capacity=capacity?capacity*2:128;
			if(!(next=realloc(data,capacity))){free(data);return -1;}
			data=next;
		}
		data[used++]=value;
	}
	*result=data,*length=used,*type=value_type;
	return 0;
}

static int import_line(regedit_hive*hive,const char*line,const char*base,char**current){
	char*text=strdup(line),*trimmed,*name=NULL,*data_text=NULL;
	char*current_key;
	hive_type type;
	void*data=NULL;
	size_t length=0;
	int result=-1;
	if(!text)return -1;
	trimmed=trim(text);
	if(!*trimmed||*trimmed==';'){result=0;goto done;}
	if(!strcmp(trimmed,"Windows Registry Editor Version 5.00")||!strcmp(trimmed,"REGEDIT4")){
		result=0;goto done;
	}
	if(*trimmed=='['){
		char*closing=strrchr(trimmed,']'),*normalized,*key=NULL,*section=trimmed+1;
		bool deleting=*section=='-';
		if(!closing||*trim(closing+1)){errno=EINVAL;goto done;}
		*closing=0;
		if(deleting)section++;
		if(hive->prefix){
			size_t prefix_length=strlen(hive->prefix);
			if(strncasecmp(section,hive->prefix,prefix_length)||
				(section[prefix_length]&&section[prefix_length]!='\\')){
				errno=EINVAL;goto done;
			}
			section+=prefix_length;
			if(*section=='\\')section++;
		}else if(!strncasecmp(section,"HKEY_",5)){errno=EINVAL;goto done;}
		normalized=path_normalize(section);
		if(!normalized)goto done;
		if(base&&*base){
			if(asprintf(&key,*normalized?"%s\\%s":"%s",base,normalized)<0){
				free(normalized);
				goto done;
			}
		}else if(!(key=strdup(normalized))){
			free(normalized);
			goto done;
		}
		free(normalized);
		if(deleting){
			result=regedit_delete_key(hive,key);
			if(result<0&&errno==ENOENT)result=0;
			free(key),free(*current),*current=NULL;
			goto done;
		}
		if(regedit_mkdir(hive,key)<0){free(key);goto done;}
		free(*current),*current=key;
		result=0;goto done;
	}
	{
		const char*end;
		if(*trimmed=='@')name=strdup(""),end=trimmed+1;
		else if(parse_quoted(trimmed,&name,&end)<0)goto done;
		if(!name)goto done;
		data_text=trim((char*)end);
		if(*data_text++!='='){errno=EINVAL;goto done;}
		data_text=trim(data_text);
	}
	if(!current||!*current){errno=EINVAL;goto done;}
	current_key=*current;
	if(!strcmp(data_text,"-")){
		result=regedit_delete_value(hive,current_key,name);
		if(result<0&&errno==ENOENT)result=0;
		goto done;
	}else if(*data_text=='"'){
		char*quoted;
		const char*end;
		if(parse_quoted(data_text,&quoted,&end)<0)goto done;
		{
			char*end_text=(char*)end;
			if(*trim(end_text)){free(quoted);errno=EINVAL;goto done;}
		}
		if(utf8_to_utf16le(quoted,&data,&length)<0){free(quoted);goto done;}
		free(quoted);
		type=hive_t_REG_SZ;
	}else if(!strncasecmp(data_text,"dword:",6)){
		uint8_t bytes[4];
		char*end;
		const char*number=data_text+6;
		unsigned long value;
		if(!*number||strlen(number)>8){errno=EINVAL;goto done;}
		for(const char*digit=number;*digit;digit++)
			if(!isxdigit((unsigned char)*digit)){errno=EINVAL;goto done;}
		errno=0,value=strtoul(number,&end,16);
		if(errno||*end||value>UINT32_MAX){errno=EINVAL;goto done;}
		for(size_t index=0;index<4;index++)bytes[index]=(uint8_t)(value>>(index*8));
		result=regedit_set_value(hive,current_key,name,hive_t_REG_DWORD,bytes,4);
		goto done;
	}else if(!strncasecmp(data_text,"hex",3)){
		if(parse_hex_value(data_text,&data,&length,&type)<0)goto done;
	}else{errno=EINVAL;goto done;}
	if(regedit_set_value(hive,current_key,name,type,data,length)<0)goto done;
	result=0;
	done:
	free(text),free(name),free(data);
	return result;
}

static int import_text(regedit_hive*hive,char*text,const char*path){
	char*cursor,*base=NULL,*current=NULL;
	struct text_buffer logical={0};
	int result=-1;
	if(path&&*path){
		base=path_normalize(path);
		if(!base)goto done;
	}
	cursor=text;
	while(*cursor){
		char*line=cursor,*newline=strchr(cursor,'\n');
		if(newline)*newline=0,cursor=newline+1;
		else cursor+=strlen(cursor);
		line=trim(line);
		if(!*line)continue;
		if(text_append(&logical,line,strlen(line))<0)goto done;
		if(logical.length&&logical.data[logical.length-1]=='\\'){
			logical.data[--logical.length]=0;
			continue;
		}
		if(import_line(hive,logical.data,base,&current)<0)goto done;
		logical.length=0;
		if(logical.data)logical.data[0]=0;
	}
	if(logical.length&&import_line(hive,logical.data,base,&current)<0)goto done;
	result=0;
	done:
	free(base),free(current),free(logical.data);
	return result;
}

int regedit_import(regedit_hive*hive,const char*file,const char*path){
	regedit_hive working;
	char*text=NULL,*temporary=NULL;
	const char*directory=getenv("TMPDIR");
	hive_h*copy=NULL;
	bool created=false;
	int descriptor,result=-1,saved;
	if(!hive||!hive->hive)return -(errno=EINVAL);
	if(hive->failed)return -(errno=EIO);
	if(read_utf8_file(file,&text)<0)return -1;
	if(!directory||!*directory)directory="/tmp";
	if(asprintf(&temporary,"%s/regedit-import.XXXXXX",directory)<0)goto done;
	if((descriptor=mkstemp(temporary))<0)goto done;
	created=true;
	close(descriptor);
	if(hivex_commit(hive->hive,temporary,0)<0||
		!(copy=hivex_open(temporary,HIVEX_OPEN_WRITE)))goto done;
	working=*hive,working.hive=copy;
	if(import_text(&working,text,path)<0)goto done;
	copy=hive->hive,hive->hive=working.hive,hive->dirty=working.dirty;
	result=0;
	done:
	saved=errno;
	if(copy)hivex_close(copy);
	if(created)unlink(temporary);
	free(temporary),free(text),errno=saved;
	return result;
}
