/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vm-host.h"
#include<errno.h>
#include<stdarg.h>
#include<stdlib.h>
#include<string.h>
#include<ctype.h>
#include<cJSON.h>

#define JSON_LIMIT (1U<<20)
#define JSON_NUMBER_MAX UINT64_C(9007199254740991)

void vm_error(char*err,size_t size,const char*fmt,...){
	va_list ap;
	if(!err||!size)return;
	va_start(ap,fmt);
	vsnprintf(err,size,fmt,ap);
	va_end(ap);
}

int vm_read_file(const char*path,size_t limit,void**data,size_t*len,char*err,size_t errsize){
	FILE*f=fopen(path,"rb");
	char*buf=NULL;
	size_t used=0,capacity=0;
	int r=0;
	if(!f){
		vm_error(err,errsize,"%s: %s",path,strerror(errno));
		return -1;
	}
	for(;;){
		size_t got;
		if(used==capacity){
			size_t next=capacity?capacity*2:4096;
			char*bigger;
			if(next>limit)next=limit;
			if(next==capacity){r=EFBIG;break;}
			if(!(bigger=realloc(buf,next))){r=ENOMEM;break;}
			buf=bigger;
			capacity=next;
		}
		got=fread(buf+used,1,capacity-used,f);
		used+=got;
		if(got<capacity-used+got)break;
		if(ferror(f)){r=EIO;break;}
	}
	if(fclose(f)&&!r)r=EIO;
	if(!r&&!used)r=EINVAL;
	if(r){
		free(buf);
		vm_error(err,errsize,"%s: %s",path,strerror(r));
		return -1;
	}
	*data=buf;
	*len=used;
	return 0;
}

static bool utf8_valid(const uint8_t*p,size_t n){
	size_t i=0;
	while(i<n){
		uint8_t c=p[i++];
		unsigned need;
		uint32_t value;
		if(c<0x80)continue;
		if(c>=0xc2&&c<=0xdf){need=1;value=c&0x1f;}
		else if(c>=0xe0&&c<=0xef){need=2;value=c&0x0f;}
		else if(c>=0xf0&&c<=0xf4){need=3;value=c&0x07;}
		else return false;
		if(i+need>n)return false;
		for(unsigned j=0;j<need;j++){
			uint8_t d=p[i++];
			if((d&0xc0)!=0x80)return false;
			value=(value<<6)|(d&0x3f);
		}
		if(value<0x80||(value>=0xd800&&value<=0xdfff)||value>0x10ffff)return false;
	}
	return true;
}

/* Reject float/exponent number literals outside strings. */
static bool json_lexical_ok(const char*p,size_t n){
	bool string=false,escape=false;
	for(size_t i=0;i<n;i++){
		char c=p[i];
		if(string){
			if(escape){escape=false;continue;}
			if(c=='\\'){escape=true;continue;}
			if(c=='"')string=false;
			continue;
		}
		if(c=='"'){string=true;continue;}
		if(c=='-'||(c>='0'&&c<='9')){
			for(;i<n;i++){
				char d=p[i];
				if(d=='.'||d=='e'||d=='E')return false;
				if(!(d>='0'&&d<='9'))break;
			}
			i--;
		}
	}
	return !string&&!escape;
}

static bool tree_values_ok(const cJSON*item,char*err,size_t errsize){
	const cJSON*child;
	if(cJSON_IsNumber(item)){
		double v=item->valuedouble;
		if(v!=v||v<-(double)JSON_NUMBER_MAX||v>(double)JSON_NUMBER_MAX){
			vm_error(err,errsize,"numeric literal out of range");
			return false;
		}
		if((double)(int64_t)v!=v){
			vm_error(err,errsize,"numeric literal is not integral");
			return false;
		}
	}
	if(cJSON_IsString(item)&&!utf8_valid((const uint8_t*)item->valuestring,
		strlen(item->valuestring))){
		vm_error(err,errsize,"string is not valid UTF-8");
		return false;
	}
	if(cJSON_IsObject(item)){
		for(child=item->child;child;child=child->next){
			const cJSON*other;
			for(other=item->child;other!=child;other=other->next)
				if(!strcmp(other->string,child->string)){
					vm_error(err,errsize,"duplicate key '%s'",child->string);
					return false;
				}
			if(!tree_values_ok(child,err,errsize))return false;
		}
	}else if(cJSON_IsArray(item)){
		for(child=item->child;child;child=child->next)
			if(!tree_values_ok(child,err,errsize))return false;
	}
	return true;
}

int vm_json_load(const char*path,void**tree,char*err,size_t errsize){
	void*raw=NULL;
	size_t len=0;
	const char*end=NULL;
	cJSON*root;
	if(vm_read_file(path,JSON_LIMIT,&raw,&len,err,errsize))return -1;
	if(memchr(raw,0,len)||!utf8_valid(raw,len)||!json_lexical_ok(raw,len)){
		free(raw);
		vm_error(err,errsize,"%s: invalid UTF-8, NUL or non-integer number",path);
		return -1;
	}
	{
		char*text=realloc(raw,len+1);
		if(!text){
			free(raw);
			vm_error(err,errsize,"out of memory");
			return -1;
		}
		text[len]=0;
		root=cJSON_ParseWithLengthOpts(text,len+1,&end,1);
		if(!root){
			const char*where=end?end:text;
			vm_error(err,errsize,"%s: JSON error near byte %zu",path,
				(size_t)(where-text));
			free(text);
			return -1;
		}
		free(text);
	}
	if(!tree_values_ok(root,err,errsize)){
		cJSON_Delete(root);
		return -1;
	}
	*tree=root;
	return 0;
}

void vm_json_free(void*tree){
	cJSON_Delete(tree);
}

int vm_json_merge(void*into,void*from,char*err,size_t errsize){
	cJSON*dst=into,*src=from;
	cJSON*item,*next;
	if(!cJSON_IsObject(dst)||!cJSON_IsObject(src)){
		vm_error(err,errsize,"only MAP values merge");
		return -1;
	}
	for(item=src->child;item;item=next){
		cJSON*old=cJSON_GetObjectItemCaseSensitive(dst,item->string);
		next=item->next;
		cJSON_DetachItemViaPointer(src,item);
		if(old&&cJSON_IsObject(old)&&cJSON_IsObject(item)){
			if(vm_json_merge(old,item,err,errsize)){
				cJSON_Delete(item);
				return -1;
			}
			cJSON_Delete(item);
		}else{
			if(old){
				cJSON_DetachItemViaPointer(dst,old);
				cJSON_Delete(old);
			}
			cJSON_AddItemToObject(dst,item->string,item);
		}
	}
	return 0;
}

static const cJSON*member(const cJSON*map,const char*key){
	return cJSON_GetObjectItemCaseSensitive(map,key);
}

static bool keys_exact(const cJSON*map,const char*const*keys,size_t count,char*err,size_t errsize){
	const cJSON*item;
	if(!cJSON_IsObject(map)){
		vm_error(err,errsize,"expected a MAP");
		return false;
	}
	for(item=map->child;item;item=item->next){
		size_t i;
		for(i=0;i<count;i++)if(!strcmp(item->string,keys[i]))break;
		if(i==count){
			vm_error(err,errsize,"unknown key '%s'",item->string);
			return false;
		}
	}
	return true;
}

static int as_int(const cJSON*item,int64_t*out,char*err,size_t errsize){
	if(!cJSON_IsNumber(item)){
		vm_error(err,errsize,"expected an INTEGER");
		return -1;
	}
	*out=(int64_t)item->valuedouble;
	return 0;
}

static int get_int(const cJSON*map,const char*key,int64_t*out,bool required,bool has_default,
	int64_t def,char*err,size_t errsize){
	const cJSON*item=member(map,key);
	if(!item||cJSON_IsNull(item)){
		if(required){
			vm_error(err,errsize,"missing '%s'",key);
			return -1;
		}
		if(has_default)*out=def;
		return 0;
	}
	if(as_int(item,out,err,errsize)){
		vm_error(err,errsize,"'%s': expected an INTEGER",key);
		return -1;
	}
	return 0;
}

static const char*get_string(const cJSON*map,const char*key,bool required,
	char*buf,size_t size,char*err,size_t errsize){
	size_t len;
	const cJSON*item=member(map,key);
	if(!item||cJSON_IsNull(item)){
		if(required){
			vm_error(err,errsize,"missing '%s'",key);
			return NULL;
		}
		return buf?buf:"";
	}
	if(!cJSON_IsString(item)){
		vm_error(err,errsize,"'%s': expected a STRING",key);
		return NULL;
	}
	len=strlen(item->valuestring);
	if(len>=size){
		vm_error(err,errsize,"'%s': too long",key);
		return NULL;
	}
	memcpy(buf,item->valuestring,len+1);
	return buf;
}

static int get_bool(const cJSON*map,const char*key,bool*out,bool has_default,bool def,
	char*err,size_t errsize){
	const cJSON*item=member(map,key);
	if(!item||cJSON_IsNull(item)){
		if(has_default)*out=def;
		return 0;
	}
	if(!cJSON_IsBool(item)){
		vm_error(err,errsize,"'%s': expected a BOOL",key);
		return -1;
	}
	*out=cJSON_IsTrue(item);
	return 0;
}

static int parse_size_value(const cJSON*item,uint64_t*out,char*err,size_t errsize){
	char s[64];
	char*end;
	uint64_t value,multiplier=1;
	if(cJSON_IsNumber(item)){
		double v=item->valuedouble;
		if(v<0||v>(double)INT64_MAX||(double)(int64_t)v!=v){
			vm_error(err,errsize,"size is not a nonnegative INTEGER");
			return -1;
		}
		*out=(uint64_t)v;
		return 0;
	}
	if(!cJSON_IsString(item)||strlen(item->valuestring)>=sizeof(s)){
		vm_error(err,errsize,"size must be an INTEGER or a size string");
		return -1;
	}
	strcpy(s,item->valuestring);
	if(!*s||!isdigit((unsigned char)*s)){
		vm_error(err,errsize,"invalid size '%s'",s);
		return -1;
	}
	errno=0;
	value=strtoull(s,&end,10);
	if(errno||end==s){
		vm_error(err,errsize,"invalid size '%s'",s);
		return -1;
	}
	if(*end){
		if(!strcmp(end,"K")||!strcmp(end,"KiB"))multiplier=1024;
		else if(!strcmp(end,"M")||!strcmp(end,"MiB"))multiplier=1024*1024;
		else if(!strcmp(end,"G")||!strcmp(end,"GiB"))multiplier=(uint64_t)1024*1024*1024;
		else{
			vm_error(err,errsize,"invalid size suffix in '%s'",s);
			return -1;
		}
	}
	if(value>UINT64_MAX/multiplier){
		vm_error(err,errsize,"size '%s' overflows",s);
		return -1;
	}
	*out=value*multiplier;
	return 0;
}

static int parse_address_value(const cJSON*item,uint64_t*out,char*err,size_t errsize){
	char s[64];
	char*end;
	if(cJSON_IsNumber(item)){
		double v=item->valuedouble;
		if(v<0||v>(double)INT64_MAX||(double)(int64_t)v!=v){
			vm_error(err,errsize,"address is not a nonnegative INTEGER");
			return -1;
		}
		*out=(uint64_t)v;
		return 0;
	}
	if(!cJSON_IsString(item)||strlen(item->valuestring)>=sizeof(s)){
		vm_error(err,errsize,"address must be an INTEGER or a string");
		return -1;
	}
	strcpy(s,item->valuestring);
	if(!*s){
		vm_error(err,errsize,"empty address");
		return -1;
	}
	errno=0;
	if(s[0]=='0'&&(s[1]=='x'||s[1]=='X'))
		*out=strtoull(s+2,&end,16);
	else
		*out=strtoull(s,&end,10);
	if(errno||*end||*out>INT64_MAX){
		vm_error(err,errsize,"invalid address '%s'",s);
		return -1;
	}
	return 0;
}

static int get_size(const cJSON*map,const char*key,uint64_t*out,bool has_default,uint64_t def,
	char*err,size_t errsize){
	const cJSON*item=member(map,key);
	if(!item||cJSON_IsNull(item)){
		if(has_default)*out=def;
		return 0;
	}
	if(parse_size_value(item,out,err,errsize)){
		vm_error(err,errsize,"'%s': %s",key,err);
		return -1;
	}
	return 0;
}

static int get_address(const cJSON*map,const char*key,uint64_t*out,bool*set,bool has_default,
	uint64_t def,char*err,size_t errsize){
	const cJSON*item=member(map,key);
	*set=false;
	if(!item||cJSON_IsNull(item)){
		if(has_default)*out=def;
		return 0;
	}
	if(parse_address_value(item,out,err,errsize)){
		vm_error(err,errsize,"'%s': %s",key,err);
		return -1;
	}
	*set=true;
	return 0;
}

static bool name_ok(const char*s){
	size_t len=strlen(s);
	if(!len||len>63)return false;
	if(!isalnum((unsigned char)s[0]))return false;
	for(size_t i=1;i<len;i++)
		if(!isalnum((unsigned char)s[i])&&s[i]!='-'&&s[i]!='_')return false;
	return true;
}

static bool path_ok(const char*s){
	size_t len=strlen(s);
	return len>=1&&len<=1023;
}

static const char*type_name(vm_device_kind k){
	switch(k){
	case VM_DEVICE_PL011:return "pl011";
	case VM_DEVICE_NS16550:return "ns16550";
	case VM_DEVICE_VIRTIO_CONSOLE:return "virtio-console";
	case VM_DEVICE_VIRTIO_BLK:return "virtio-blk";
	case VM_DEVICE_VIRTIO_RNG:return "virtio-rng";
	case VM_DEVICE_VIRTIO_NET:return "virtio-net";
	}
	return "";
}

static int type_from_name(const char*s,vm_device_kind*out){
	static const vm_device_kind kinds[]={VM_DEVICE_PL011,VM_DEVICE_NS16550,
		VM_DEVICE_VIRTIO_CONSOLE,VM_DEVICE_VIRTIO_BLK,VM_DEVICE_VIRTIO_RNG,
		VM_DEVICE_VIRTIO_NET};
	for(size_t i=0;i<sizeof(kinds)/sizeof(kinds[0]);i++)
		if(!strcmp(s,type_name(kinds[i]))){*out=kinds[i];return 0;}
	return -1;
}


static int parse_backend(const cJSON*item,vm_device*d,char*err,size_t errsize){
	static const char*const common[]={"kind"};
	static const char*const fd_keys[]={"kind","input-fd","output-fd"};
	static const char*const file_keys[]={"kind","path"};
	static const char*const block_keys[]={"kind","object"};
	static const char*const net_keys[]={"kind","name"};
	char kind[16];
	const char*name;
	d->backend=VM_BACKEND_STDIO;
	d->input_fd=d->output_fd=-1;
	if(!item||cJSON_IsNull(item))return 0;
	if(!cJSON_IsObject(item)){
		vm_error(err,errsize,"backend: expected a MAP");
		return -1;
	}
	if(!member(item,"kind")){
		vm_error(err,errsize,"backend: missing 'kind'");
		return -1;
	}
	if(!get_string(item,"kind",true,kind,sizeof(kind),err,errsize))return -1;
	if(!strcmp(kind,"stdio")){
		if(!keys_exact(item,common,1,err,errsize))return -1;
		d->backend=VM_BACKEND_STDIO;
	}else if(!strcmp(kind,"pty")){
		if(!keys_exact(item,common,1,err,errsize))return -1;
		d->backend=VM_BACKEND_PTY;
	}else if(!strcmp(kind,"null")){
		if(!keys_exact(item,common,1,err,errsize))return -1;
		d->backend=VM_BACKEND_NULL;
	}else if(!strcmp(kind,"fd")){
		int64_t in=-1,out;
		if(!keys_exact(item,fd_keys,3,err,errsize))return -1;
		if(member(item,"input-fd")&&!cJSON_IsNull(member(item,"input-fd"))){
			if(get_int(item,"input-fd",&in,false,false,0,err,errsize)||
				in<0||in>INT32_MAX){
				vm_error(err,errsize,"backend: bad input-fd");
				return -1;
			}
		}
		if(get_int(item,"output-fd",&out,true,false,0,err,errsize)||
			out<0||out>INT32_MAX){
			vm_error(err,errsize,"backend: bad output-fd");
			return -1;
		}
		d->backend=VM_BACKEND_FD;
		d->input_fd=(int)in;
		d->output_fd=(int)out;
	}else if(!strcmp(kind,"file")){
		if(!keys_exact(item,file_keys,2,err,errsize))return -1;
		if(!(name=get_string(item,"path",true,d->path,sizeof(d->path),err,errsize)))
			return -1;
		if(!path_ok(name)){vm_error(err,errsize,"backend: bad path");return -1;}
		d->backend=VM_BACKEND_FILE;
	}else if(!strcmp(kind,"block")){
		if(!keys_exact(item,block_keys,2,err,errsize))return -1;
		if(!(name=get_string(item,"object",true,d->object,sizeof(d->object),err,errsize)))
			return -1;
		if(name[0]!='/'){vm_error(err,errsize,"backend: object must be absolute");return -1;}
		d->backend=VM_BACKEND_BLOCK;
	}else if(!strcmp(kind,"netdev")){
		if(!keys_exact(item,net_keys,2,err,errsize))return -1;
		if(!get_string(item,"name",false,d->netdev,sizeof(d->netdev),err,errsize))
			return -1;
		if(strlen(d->netdev)>15){vm_error(err,errsize,"backend: long netdev name");return -1;}
		d->backend=VM_BACKEND_NETDEV;
	}else{
		vm_error(err,errsize,"backend: unknown kind '%s'",kind);
		return -1;
	}
	return 0;
}

static int parse_device(const cJSON*item,vm_device*d,char*err,size_t errsize){
	static const char*const common[]={"id","type","mmio","irq","queue-size","backend",
		"clock-hz","baud","reg-shift","io-width","readonly","serial","rate-bytes",
		"burst-bytes","mac","mtu"};
	const char*name;
	int64_t value;
	if(!cJSON_IsObject(item)){
		vm_error(err,errsize,"device: expected a MAP");
		return -1;
	}
	if(!keys_exact(item,common,sizeof(common)/sizeof(common[0]),err,errsize))return -1;
	memset(d,0,sizeof(*d));
	if(!(name=get_string(item,"id",true,d->id,sizeof(d->id),err,errsize)))
		return -1;
	if(!name_ok(name)){vm_error(err,errsize,"device: invalid id '%s'",name);return -1;}
	{
		char type[32];
		if(!get_string(item,"type",true,type,sizeof(type),err,errsize))return -1;
		if(type_from_name(type,&d->type)){
			vm_error(err,errsize,"device: unknown type '%s'",type);
			return -1;
		}
	}
	if(!get_address(item,"mmio",&d->mmio,&d->mmio_set,false,0,err,errsize))return -1;
	if(member(item,"irq")&&!cJSON_IsNull(member(item,"irq"))){
		if(get_int(item,"irq",&value,true,false,0,err,errsize)||value<0){
			vm_error(err,errsize,"device: bad irq");
			return -1;
		}
		d->irq=(uint64_t)value;
		d->irq_set=true;
	}
	if(parse_backend(member(item,"backend"),d,err,errsize))return -1;
	if(uart_kind(d->type)){
		d->clock_hz=d->type==VM_DEVICE_PL011?24000000:1843200;
		d->baud=115200;
		d->io_width=d->type==VM_DEVICE_PL011?4:1;
		if(get_int(item,"clock-hz",&value,false,true,(int64_t)d->clock_hz,err,errsize)||
			value<=0){vm_error(err,errsize,"device: bad clock-hz");return -1;}
		d->clock_hz=(uint64_t)value;
		if(get_int(item,"baud",&value,false,true,115200,err,errsize)||
			value<50||value>4000000){
			vm_error(err,errsize,"device: baud out of range");
			return -1;
		}
		d->baud=(uint64_t)value;
		if(get_int(item,"reg-shift",&value,false,true,0,err,errsize)||value<0||value>2){
			vm_error(err,errsize,"device: bad reg-shift");
			return -1;
		}
		d->reg_shift=(unsigned)value;
		if(get_int(item,"io-width",&value,false,true,d->io_width,err,errsize)||
			(value!=1&&value!=4)){
			vm_error(err,errsize,"device: bad io-width");
			return -1;
		}
		d->io_width=(unsigned)value;
		if(d->type==VM_DEVICE_PL011){
			if(d->reg_shift||d->io_width!=4){
				vm_error(err,errsize,"device: PL011 needs shift 0 and width 4");
				return -1;
			}
		}else if(!((d->reg_shift==0&&d->io_width==1)||
			(d->reg_shift==2&&d->io_width==4))){
			vm_error(err,errsize,"device: NS16550 needs (0,1) or (2,4)");
			return -1;
		}
		if(d->clock_hz/(16*d->baud)<1||d->clock_hz/(16*d->baud)>65535){
			vm_error(err,errsize,"device: divisor not representable");
			return -1;
		}
		if(d->backend!=VM_BACKEND_STDIO&&d->backend!=VM_BACKEND_PTY&&
			d->backend!=VM_BACKEND_NULL&&d->backend!=VM_BACKEND_FD){
			vm_error(err,errsize,"device: backend not valid for a UART");
			return -1;
		}
	}else if(d->type==VM_DEVICE_VIRTIO_CONSOLE){
		if(d->backend!=VM_BACKEND_STDIO&&d->backend!=VM_BACKEND_PTY&&
			d->backend!=VM_BACKEND_NULL&&d->backend!=VM_BACKEND_FD){
			vm_error(err,errsize,"device: backend not valid for virtio-console");
			return -1;
		}
	}else if(d->type==VM_DEVICE_VIRTIO_BLK){
		if(d->backend!=VM_BACKEND_FILE&&d->backend!=VM_BACKEND_BLOCK){
			vm_error(err,errsize,"device: virtio-blk needs a file or block backend");
			return -1;
		}
	}else if(d->type==VM_DEVICE_VIRTIO_RNG){
		if(member(item,"backend")&&!cJSON_IsNull(member(item,"backend"))){
			vm_error(err,errsize,"device: virtio-rng takes no backend");
			return -1;
		}
	}else if(d->type==VM_DEVICE_VIRTIO_NET){
		if(d->backend!=VM_BACKEND_NETDEV){
			vm_error(err,errsize,"device: virtio-net needs a netdev backend");
			return -1;
		}
	}
	if(virtio_kind(d->type)){
		if(get_int(item,"queue-size",&value,false,true,256,err,errsize)||
			value<8||value>256||(value&(value-1))){
			vm_error(err,errsize,"device: queue-size must be a power of two in 8..256");
			return -1;
		}
		d->queue_size=(unsigned)value;
	}else if(member(item,"queue-size")){
		vm_error(err,errsize,"device: queue-size only applies to virtio");
		return -1;
	}
	if(d->type==VM_DEVICE_VIRTIO_BLK){
		if(get_bool(item,"readonly",&d->readonly,true,true,err,errsize))return -1;
		if(!get_string(item,"serial",false,d->serial,sizeof(d->serial),err,errsize))
			return -1;
		for(size_t i=0;i<strlen(d->serial);i++)
			if((unsigned char)d->serial[i]<0x20||(unsigned char)d->serial[i]>0x7e){
				vm_error(err,errsize,"device: serial must be ASCII");
				return -1;
			}
	}
	if(d->type==VM_DEVICE_VIRTIO_NET){
		char mac[32]={0};
		if(get_int(item,"mtu",&value,false,true,1500,err,errsize)||
			value<576||value>1500){
			vm_error(err,errsize,"device: mtu out of range");
			return -1;
		}
		d->mtu=(unsigned)value;
		if(!get_string(item,"mac",false,mac,sizeof(mac),err,errsize))return -1;
		if(*mac){
			unsigned bytes[6];
			if(sscanf(mac,"%2x:%2x:%2x:%2x:%2x:%2x",
				&bytes[0],&bytes[1],&bytes[2],&bytes[3],&bytes[4],&bytes[5])!=6||
				(bytes[0]&1)){
				vm_error(err,errsize,"device: bad unicast MAC");
				return -1;
			}
			for(unsigned i=0;i<6;i++)d->mac[i]=(uint8_t)bytes[i];
			d->mac_set=true;
		}
	}
	return 0;
}

static int parse_root(const cJSON*root,vm_config*cfg,char*err,size_t errsize){
	static const char*const keys[]={"version","name","cpus","memory","boot","devices","lifecycle"};
	static const char*const cpus_keys[]={"count","affinity"};
	static const char*const memory_keys[]={"size","base","model","shared-size","shared-base"};
	static const char*const boot_keys[]={"kernel","format","initrd","dtb","cmdline",
		"kernel-address","initrd-address","dtb-address","entry"};
	static const char*const lifecycle_keys[]={"autostart","on-exit","timeout-ms",
		"stop-timeout-ms","restart-limit","restart-delay-ms"};
	const cJSON*map;
	const cJSON*item;
	int64_t value;
	if(!keys_exact(root,keys,sizeof(keys)/sizeof(keys[0]),err,errsize))return -1;
	memset(cfg,0,sizeof(*cfg));
	cfg->version=1;
	strcpy(cfg->name,"vm");
	cfg->cpus=1;
	cfg->memory_size=(uint64_t)128*1024*1024;
	strcpy(cfg->memory_model,"auto");
	cfg->shared_size=(uint64_t)16*1024*1024;
	strcpy(cfg->format,"image");
	strcpy(cfg->dtb,"generate");
	strcpy(cfg->cmdline,"console=ttyAMA0,115200");
	cfg->autostart=true;
	strcpy(cfg->on_exit,"stop");
	cfg->stop_timeout_ms=5000;
	cfg->restart_delay_ms=1000;
	if(get_int(root,"version",&value,false,true,1,err,errsize))return -1;
	if(value!=1){vm_error(err,errsize,"version must be 1");return -1;}
	cfg->version=1;
	if(!get_string(root,"name",false,cfg->name,sizeof(cfg->name),err,errsize))return -1;
	if(!name_ok(cfg->name)){vm_error(err,errsize,"invalid VM name");return -1;}
	if((map=member(root,"cpus"))&&!cJSON_IsNull(map)){
		if(!keys_exact(map,cpus_keys,2,err,errsize))return -1;
		if(get_int(map,"count",&value,false,true,1,err,errsize)||
			value<1||value>VM_HOST_MAX_CPUS){
			vm_error(err,errsize,"cpus.count out of range");
			return -1;
		}
		cfg->cpus=(unsigned)value;
		item=member(map,"affinity");
		if(item&&!cJSON_IsNull(item)){
			if(!cJSON_IsArray(item)){
				vm_error(err,errsize,"cpus.affinity must be an ARRAY");
				return -1;
			}
			const cJSON*entry;
			cJSON_ArrayForEach(entry,item){
				int64_t id;
				if(as_int(entry,&id,err,errsize)||id<0||id>=VM_HOST_MAX_CPUS){
					vm_error(err,errsize,"cpus.affinity has a bad CPU id");
					return -1;
				}
				for(unsigned i=0;i<cfg->n_affinity;i++)
					if(cfg->affinity[i]==(uint32_t)id){
						vm_error(err,errsize,"cpus.affinity repeats a CPU");
						return -1;
					}
				cfg->affinity[cfg->n_affinity++]=(uint32_t)id;
			}
			if(cfg->n_affinity&&cfg->n_affinity!=cfg->cpus){
				vm_error(err,errsize,"cpus.affinity must name every CPU or be empty");
				return -1;
			}
		}
	}
	if((map=member(root,"memory"))&&!cJSON_IsNull(map)){
		if(!keys_exact(map,memory_keys,5,err,errsize))return -1;
		if(get_size(map,"size",&cfg->memory_size,true,(uint64_t)128*1024*1024,err,errsize))return -1;
		if(get_address(map,"base",&cfg->memory_base,&cfg->memory_base_set,false,0,err,errsize))return -1;
		if(!get_string(map,"model",false,cfg->memory_model,sizeof(cfg->memory_model),err,errsize))
			return -1;
		if(get_size(map,"shared-size",&cfg->shared_size,true,(uint64_t)16*1024*1024,err,errsize))
			return -1;
		if(get_address(map,"shared-base",&cfg->shared_base,&cfg->shared_base_set,false,0,err,errsize))
			return -1;
	}
	if(strcmp(cfg->memory_model,"auto")&&strcmp(cfg->memory_model,"host")&&
		strcmp(cfg->memory_model,"shared")&&strcmp(cfg->memory_model,"lent")){
		vm_error(err,errsize,"memory.model is not auto/host/shared/lent");
		return -1;
	}
	if(cfg->memory_size<(uint64_t)32*1024*1024){
		vm_error(err,errsize,"memory.size must be at least 32MiB");
		return -1;
	}
	if(cfg->memory_size>(uint64_t)INT64_MAX){
		vm_error(err,errsize,"memory.size is too large");
		return -1;
	}
	if(cfg->shared_size&&(cfg->shared_size>cfg->memory_size/2)){
		vm_error(err,errsize,"memory.shared-size exceeds half the RAM");
		return -1;
	}
	if((map=member(root,"boot"))&&!cJSON_IsNull(map)){
		if(!keys_exact(map,boot_keys,sizeof(boot_keys)/sizeof(boot_keys[0]),err,errsize))
			return -1;
		if(!get_string(map,"kernel",true,cfg->kernel,sizeof(cfg->kernel),err,errsize))
			return -1;
		if(!path_ok(cfg->kernel)){vm_error(err,errsize,"bad kernel path");return -1;}
		if(!get_string(map,"format",false,cfg->format,sizeof(cfg->format),err,errsize))
			return -1;
		if(strcmp(cfg->format,"image")&&strcmp(cfg->format,"raw")){
			vm_error(err,errsize,"boot.format must be image or raw");
			return -1;
		}
		item=member(map,"initrd");
		if(item&&!cJSON_IsNull(item)){
			if(!get_string(map,"initrd",true,cfg->initrd,sizeof(cfg->initrd),err,errsize))
				return -1;
			if(!path_ok(cfg->initrd)){vm_error(err,errsize,"bad initrd path");return -1;}
			cfg->initrd_set=true;
		}
		if(!get_string(map,"dtb",false,cfg->dtb,sizeof(cfg->dtb),err,errsize))return -1;
		if(strcmp(cfg->dtb,"generate")&&!path_ok(cfg->dtb)){
			vm_error(err,errsize,"bad dtb path");
			return -1;
		}
		if(member(map,"cmdline")){
			if(!get_string(map,"cmdline",false,cfg->cmdline,sizeof(cfg->cmdline),err,errsize))
				return -1;
		}
		if(get_address(map,"kernel-address",&cfg->kernel_address,&cfg->kernel_address_set,
			false,0,err,errsize))return -1;
		if(get_address(map,"initrd-address",&cfg->initrd_address,&cfg->initrd_address_set,
			false,0,err,errsize))return -1;
		if(cfg->initrd_address_set&&!cfg->initrd_set){
			vm_error(err,errsize,"boot.initrd-address without an initrd");
			return -1;
		}
		if(get_address(map,"dtb-address",&cfg->dtb_address,&cfg->dtb_address_set,
			false,0,err,errsize))return -1;
		if(get_address(map,"entry",&cfg->entry,&cfg->entry_set,false,0,err,errsize))return -1;
	}else{
		vm_error(err,errsize,"missing boot.kernel");
		return -1;
	}
	if((map=member(root,"devices"))&&!cJSON_IsNull(map)){
		if(!cJSON_IsArray(map)){
			vm_error(err,errsize,"devices must be an ARRAY");
			return -1;
		}
		item=map->child;
		for(;item;item=item->next){
			if(cfg->n_devices==VM_HOST_MAX_DEVICES){
				vm_error(err,errsize,"too many devices");
				return -1;
			}
			if(parse_device(item,&cfg->devices[cfg->n_devices],err,errsize))return -1;
			for(unsigned i=0;i<cfg->n_devices;i++)
				if(!strcmp(cfg->devices[i].id,cfg->devices[cfg->n_devices].id)){
					vm_error(err,errsize,"duplicate device id '%s'",cfg->devices[i].id);
					return -1;
				}
			cfg->n_devices++;
		}
	}else{
		vm_device*d=&cfg->devices[0];
		memset(d,0,sizeof(*d));
		strcpy(d->id,"console0");
		d->type=VM_DEVICE_PL011;
		d->backend=VM_BACKEND_STDIO;
		d->input_fd=d->output_fd=-1;
		d->clock_hz=24000000;
		d->baud=115200;
		d->io_width=4;
		cfg->n_devices=1;
	}
	{
		bool has_pl011=false;
		for(unsigned i=0;i<cfg->n_devices;i++)
			if(cfg->devices[i].type==VM_DEVICE_PL011)has_pl011=true;
		if(!has_pl011&&!member(member(root,"boot"),"cmdline")){
			vm_error(err,errsize,"boot.cmdline is required without a default PL011");
			return -1;
		}
	}
	if((map=member(root,"lifecycle"))&&!cJSON_IsNull(map)){
		if(!keys_exact(map,lifecycle_keys,sizeof(lifecycle_keys)/sizeof(lifecycle_keys[0]),
			err,errsize))return -1;
		if(get_bool(map,"autostart",&cfg->autostart,true,true,err,errsize))return -1;
		if(!get_string(map,"on-exit",false,cfg->on_exit,sizeof(cfg->on_exit),err,errsize))
			return -1;
		if(strcmp(cfg->on_exit,"stop")&&strcmp(cfg->on_exit,"destroy")&&
			strcmp(cfg->on_exit,"restart")){
			vm_error(err,errsize,"lifecycle.on-exit is not stop/destroy/restart");
			return -1;
		}
		if(get_int(map,"timeout-ms",&value,false,true,0,err,errsize)||
			value<0||value>86400000U){
			vm_error(err,errsize,"lifecycle.timeout-ms out of range");
			return -1;
		}
		cfg->timeout_ms=(uint64_t)value;
		if(get_int(map,"stop-timeout-ms",&value,false,true,5000,err,errsize)||
			value<1||value>60000){
			vm_error(err,errsize,"lifecycle.stop-timeout-ms out of range");
			return -1;
		}
		cfg->stop_timeout_ms=(uint64_t)value;
		if(get_int(map,"restart-limit",&value,false,true,0,err,errsize)||
			value<0||value>100){
			vm_error(err,errsize,"lifecycle.restart-limit out of range");
			return -1;
		}
		cfg->restart_limit=(uint64_t)value;
		if(get_int(map,"restart-delay-ms",&value,false,true,1000,err,errsize)||
			value<0||value>60000){
			vm_error(err,errsize,"lifecycle.restart-delay-ms out of range");
			return -1;
		}
		cfg->restart_delay_ms=(uint64_t)value;
		if(!strcmp(cfg->on_exit,"restart")&&!cfg->restart_limit){
			vm_error(err,errsize,"restart policy needs restart-limit > 0");
			return -1;
		}
	}
	return 0;
}

int vm_config_from_tree(const void*tree,vm_config*cfg,char*err,size_t errsize){
	return parse_root(tree,cfg,err,errsize);
}

typedef struct json_out{
	FILE*f;
	unsigned depth;
	bool first[32];
}json_out;

static void out_indent(json_out*o){
	for(unsigned i=0;i<o->depth;i++)fputc(' ',o->f),fputc(' ',o->f);
}

static void out_sep(json_out*o){
	if(o->depth){
		if(!o->first[o->depth])fputc(',',o->f);
		o->first[o->depth]=false;
		fputc('\n',o->f);
		out_indent(o);
	}
}

static void out_open(json_out*o,char c){
	if(o->depth)out_sep(o);
	fputc(c,o->f);
	o->depth++;
	o->first[o->depth]=true;
}

static void out_close(json_out*o,char c){
	bool empty=o->first[o->depth];
	o->depth--;
	if(!empty){fputc('\n',o->f);out_indent(o);}
	fputc(c,o->f);
}

static void out_key(json_out*o,const char*key){
	out_sep(o);
	fprintf(o->f,"\"%s\": ",key);
}

static void out_num(json_out*o,uint64_t v){
	fprintf(o->f,"%llu",(unsigned long long)v);
}

static void out_int(json_out*o,int64_t v){
	fprintf(o->f,"%lld",(long long)v);
}

static void out_str(json_out*o,const char*s){
	fputc('"',o->f);
	for(;*s;s++){
		unsigned char c=*s;
		if(c=='"'||c=='\\'){fputc('\\',o->f);fputc(c,o->f);}
		else if(c=='\n')fputs("\\n",o->f);
		else if(c=='\t')fputs("\\t",o->f);
		else if(c=='\r')fputs("\\r",o->f);
		else if(c<0x20)fprintf(o->f,"\\u%04x",c);
		else fputc(c,o->f);
	}
	fputc('"',o->f);
}

static const char*backend_name(vm_backend_kind k){
	switch(k){
	case VM_BACKEND_STDIO:return "stdio";
	case VM_BACKEND_PTY:return "pty";
	case VM_BACKEND_NULL:return "null";
	case VM_BACKEND_FD:return "fd";
	case VM_BACKEND_FILE:return "file";
	case VM_BACKEND_BLOCK:return "block";
	case VM_BACKEND_NETDEV:return "netdev";
	case VM_BACKEND_NONE:return "none";
	}
	return "";
}

static void dump_backend(json_out*o,const vm_device*d){
	out_key(o,"backend");
	out_open(o,'{');
	out_key(o,"kind");out_str(o,backend_name(d->backend));
	switch(d->backend){
	case VM_BACKEND_FD:
		out_key(o,"input-fd");
		if(d->input_fd<0)fputs("null",o->f);else out_int(o,d->input_fd);
		out_key(o,"output-fd");out_int(o,d->output_fd);
		break;
	case VM_BACKEND_FILE:
		out_key(o,"path");out_str(o,d->path);
		break;
	case VM_BACKEND_BLOCK:
		out_key(o,"object");out_str(o,d->object);
		break;
	case VM_BACKEND_NETDEV:
		out_key(o,"name");out_str(o,d->netdev);
		break;
	default:break;
	}
	out_close(o,'}');
}

static void dump_device(json_out*o,const vm_device*d){
	out_open(o,'{');
	dump_backend(o,d);
	if(uart_kind(d->type)){
		out_key(o,"baud");out_num(o,d->baud);
		out_key(o,"clock-hz");out_num(o,d->clock_hz);
		out_key(o,"io-width");out_num(o,d->io_width);
	}
	out_key(o,"id");out_str(o,d->id);
	out_key(o,"irq");
	if(d->irq_set)out_num(o,d->irq);else fputs("null",o->f);
	if(d->type==VM_DEVICE_VIRTIO_NET){
		out_key(o,"mac");
		if(!d->mac_set)fputs("null",o->f);
		else{
			char mac[24];
			snprintf(mac,sizeof(mac),"%02x:%02x:%02x:%02x:%02x:%02x",
				d->mac[0],d->mac[1],d->mac[2],d->mac[3],d->mac[4],d->mac[5]);
			out_str(o,mac);
		}
	}
	out_key(o,"mmio");
	if(d->mmio_set)out_num(o,d->mmio);else fputs("null",o->f);
	if(d->type==VM_DEVICE_VIRTIO_NET){
		out_key(o,"mtu");out_num(o,d->mtu);
	}
	if(virtio_kind(d->type)){
		out_key(o,"queue-size");out_num(o,d->queue_size);
	}
	if(d->type==VM_DEVICE_VIRTIO_RNG){
		out_key(o,"burst-bytes");out_num(o,d->burst_bytes);
		out_key(o,"rate-bytes");out_num(o,d->rate_bytes);
	}
	if(d->type==VM_DEVICE_VIRTIO_BLK){
		out_key(o,"readonly");fputs(d->readonly?"true":"false",o->f);
		out_key(o,"serial");out_str(o,d->serial);
	}
	if(uart_kind(d->type)){
		out_key(o,"reg-shift");out_num(o,d->reg_shift);
	}
	out_key(o,"type");out_str(o,type_name(d->type));
	out_close(o,'}');
}

int vm_config_dump(const vm_config*cfg,FILE*out){
	json_out o={.f=out,.depth=0};
	out_open(&o,'{');
	out_key(&o,"boot");
	out_open(&o,'{');
	out_key(&o,"cmdline");out_str(&o,cfg->cmdline);
	out_key(&o,"dtb");out_str(&o,cfg->dtb);
	out_key(&o,"dtb-address");
	if(cfg->dtb_address_set)out_num(&o,cfg->dtb_address);else fputs("null",out);
	out_key(&o,"entry");
	if(cfg->entry_set)out_num(&o,cfg->entry);else fputs("null",out);
	out_key(&o,"format");out_str(&o,cfg->format);
	out_key(&o,"initrd");
	if(cfg->initrd_set)out_str(&o,cfg->initrd);else fputs("null",out);
	out_key(&o,"initrd-address");
	if(cfg->initrd_address_set)out_num(&o,cfg->initrd_address);else fputs("null",out);
	out_key(&o,"kernel");out_str(&o,cfg->kernel);
	out_key(&o,"kernel-address");
	if(cfg->kernel_address_set)out_num(&o,cfg->kernel_address);else fputs("null",out);
	out_close(&o,'}');
	out_key(&o,"cpus");
	out_open(&o,'{');
	out_key(&o,"affinity");
	out_open(&o,'[');
	for(unsigned i=0;i<cfg->n_affinity;i++){out_sep(&o);out_num(&o,cfg->affinity[i]);}
	out_close(&o,']');
	out_key(&o,"count");out_num(&o,cfg->cpus);
	out_close(&o,'}');
	out_key(&o,"devices");
	out_open(&o,'[');
	for(unsigned i=0;i<cfg->n_devices;i++){
		out_sep(&o);
		dump_device(&o,&cfg->devices[i]);
	}
	out_close(&o,']');
	out_key(&o,"lifecycle");
	out_open(&o,'{');
	out_key(&o,"autostart");fputs(cfg->autostart?"true":"false",out);
	out_key(&o,"on-exit");out_str(&o,cfg->on_exit);
	out_key(&o,"restart-delay-ms");out_num(&o,cfg->restart_delay_ms);
	out_key(&o,"restart-limit");out_num(&o,cfg->restart_limit);
	out_key(&o,"stop-timeout-ms");out_num(&o,cfg->stop_timeout_ms);
	out_key(&o,"timeout-ms");out_num(&o,cfg->timeout_ms);
	out_close(&o,'}');
	out_key(&o,"memory");
	out_open(&o,'{');
	out_key(&o,"base");
	if(cfg->memory_base_set)out_num(&o,cfg->memory_base);else fputs("null",out);
	out_key(&o,"model");out_str(&o,cfg->memory_model);
	out_key(&o,"shared-base");
	if(cfg->shared_base_set)out_num(&o,cfg->shared_base);else fputs("null",out);
	out_key(&o,"shared-size");out_num(&o,cfg->shared_size);
	out_key(&o,"size");out_num(&o,cfg->memory_size);
	out_close(&o,'}');
	out_key(&o,"name");out_str(&o,cfg->name);
	out_key(&o,"version");out_num(&o,cfg->version);
	out_close(&o,'}');
	fputc('\n',out);
	return 0;
}
