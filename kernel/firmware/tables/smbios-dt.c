/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/firmware/smbios-dt.h>
#include"smbios-schema.h"

enum field_kind{N,S,H,U,B};
typedef struct field{
	uint8_t type,offset,width,kind;
	unsigned version;
	const char*name;
}field;

#define FIELD(t,n,o,w,k,v) {t,o,w,k,v,n},
static const field fields[]={SMBIOS_FIELDS(FIELD)};
static const field elements[]={SMBIOS_ELEMENTS(FIELD)};
static const field trailers[]={SMBIOS_TRAILERS(FIELD)};
#undef FIELD
#define COUNT(a) (sizeof(a)/sizeof(*(a)))

typedef struct record{
	int node;
	unsigned type,index;
	uint16_t handle,mapped;
	const uint8_t*base;
	size_t size;
}record;

typedef struct builder{
	const void*dt;
	unsigned version;
	record*records;
	size_t count,generated;
	bool replaced[256];
	uint8_t*occupied;
	uint8_t*data;
	size_t size;
	const char*strings[255];
	unsigned nstrings;
	char*error;
	size_t error_size;
}builder;

static uint64_t getle(const uint8_t*p,unsigned n){
	uint64_t v=0;
	for(unsigned i=0;i<n;i++)v|=(uint64_t)p[i]<<(8*i);
	return v;
}

static void putle(uint8_t*p,uint64_t v,unsigned n){
	for(unsigned i=0;i<n;i++)p[i]=(uint8_t)(v>>(8*i));
}

static int fail(builder*b,int node,const char*property,int error){
	if(b->error&&b->error_size)snprintf(b->error,b->error_size,"%s: %s: %s",
		node>=0?fdt_get_name(b->dt,node,NULL):"smbios",property,strerror(error));
	return error;
}

static bool string_list(const char*p,int size){
	if(!p||size<1||p[size-1])return false;
	for(int at=0;at<size;){
		size_t n=strlen(p+at);
		if(!n)return false;
		at+=(int)n+1;
	}
	return true;
}

static int number(const void*p,int size,unsigned width,uint64_t*out){
	if(!p||size!=(width==8?8:4))return EINVAL;
	uint64_t v=0;
	const uint8_t*bytes=p;
	for(int i=0;i<size;i++)v=(v<<8)|bytes[i];
	if(width<8&&v>=(UINT64_C(1)<<(width*8)))return ERANGE;
	*out=v;
	return 0;
}

static int cell(const void*dt,int node,const char*name,uint32_t*out){
	int size,r;
	uint64_t v;
	const void*p=fdt_getprop(dt,node,name,&size);
	if((r=number(p,size,4,&v)))return r;
	*out=(uint32_t)v;
	return 0;
}

enum match_want{MATCH_ANY=-1,MATCH_ROOT=0,MATCH_BOARD=1};

static int match(const void*dt,size_t size,const void*root,const char*board,int want,int*rank){
	int node,prop,best=INT_MAX;
	bool any=false,matched=false;
	if(!dt||size>SMBIOS_DT_LIMIT||fdt_check_full(dt,size)||
		(fdt_node_check_compatible(dt,0,"auxiliaryos,smbios-machine")&&
		fdt_node_check_compatible(dt,0,"auxiliaryos,machine-description")))return EINVAL;
	if(root&&fdt_check_header(root))return EINVAL;
	fdt_for_each_subnode(node,dt,0){
		const char*name=fdt_get_name(dt,node,NULL);
		if(strncmp(name,"match-",6))continue;
		any=true;
		bool fits=true,has_property=false,has_board=false;
		int score=INT_MAX-1;
		if(fdt_first_subnode(dt,node)>=0)return EINVAL;
		fdt_for_each_property_offset(prop,dt,node){
			int len,other_len;
			const char*key;
			const void*p=fdt_getprop_by_offset(dt,prop,&key,&len);
			const void*q=root?fdt_getprop(root,0,key,&other_len):NULL;
			has_property=true;
			if(!strcmp(key,"board")){
				if(has_board||len<2||strnlen(p,len)!=(size_t)len-1)return EINVAL;
				has_board=true;
				if(!board||strcmp(p,board))fits=false;
			}else if(!strcmp(key,"compatible")){
				if(!string_list(p,len))return EINVAL;
				for(int at=0;at<len;at+=(int)strlen((const char*)p+at)+1){
					int index=root?fdt_stringlist_search(root,0,key,(const char*)p+at):-1;
					if(index<0)fits=false;
					else if(index<score)score=index;
				}
			}else if(!q||len!=other_len||memcmp(p,q,len))fits=false;
		}
		if(!has_property)return EINVAL;
		if(want!=MATCH_ANY&&has_board!=(want==MATCH_BOARD))continue;
		if(fits){matched=true;if(score<best)best=score;}
	}
	if(rank)*rank=best;
	if(want==MATCH_BOARD)return matched?0:ENOENT;
	return !any||matched?0:ENOENT;
}

int smbios_dt_match(const void*dt,size_t size,const void*root,const char*board,int*rank){
	return match(dt,size,root,board,MATCH_ANY,rank);
}

static const void*select_pass(const void*data,size_t size,const void*root,const char*board,int want){
	const uint8_t*p=data,*best=NULL;
	int best_rank=INT_MAX;
	while(size>=sizeof(struct fdt_header)){
		if(fdt_check_header(p))return NULL;
		size_t n=fdt_totalsize(p),padded=(n+7)&~(size_t)7;
		if(n<sizeof(struct fdt_header)||n>size)return NULL;
		int rank;
		if(!match(p,n,root,board,want,&rank)){
			if(!fdt_getprop(p,0,"fallback",NULL))return p;
			if(!best||rank<best_rank)best=p,best_rank=rank;
		}
		if(padded>size)return best;
		p+=padded,size-=padded;
	}
	return best;
}

const void*smbios_dt_select(const void*data,size_t size,const void*root,const char*board,bool*by_board){
	const void*p=board&&*board?select_pass(data,size,root,board,MATCH_BOARD):NULL;
	if(by_board)*by_board=p!=NULL;
	return p?p:select_pass(data,size,root,NULL,MATCH_ROOT);
}

static int record_size(const uint8_t*p,size_t size,size_t*out){
	if(size<6||p[1]<4||p[1]>size-2)return EINVAL;
	for(size_t at=p[1];at+1<size;at++)if(!p[at]&&!p[at+1]){
		*out=at+2;
		return 0;
	}
	return EINVAL;
}

static record*by_type(builder*b,unsigned type,unsigned index,bool generated){
	for(size_t i=generated?0:b->generated;i<(generated?b->generated:b->count);i++){
		record*r=&b->records[i];
		if(r->type==type&&r->index==index)return r;
	}
	return NULL;
}

static record*by_handle(builder*b,uint16_t handle){
	for(size_t i=0;i<b->generated;i++)if(b->records[i].handle==handle)return &b->records[i];
	return NULL;
}

static int remap(builder*b,uint16_t old,uint16_t*out){
	if(old==0xFFFF||old==0xFFFE){*out=old;return 0;}
	record*r=by_handle(b,old);
	if(!r)return EINVAL;
	*out=r->mapped;
	return 0;
}

static bool occupied(builder*b,unsigned h){return !!(b->occupied[h/8]&(1U<<(h%8)));}
static void occupy(builder*b,unsigned h){b->occupied[h/8]|=1U<<(h%8);}

static int handles(builder*b){
	for(size_t i=b->generated;i<b->count;i++){
		record*r=&b->records[i];
		if(occupied(b,r->handle))return fail(b,r->node,"duplicate handle",EEXIST);
		occupy(b,r->handle);
		r->mapped=r->handle;
	}
	for(size_t i=0;i<b->generated;i++){
		record*r=&b->records[i];
		if(b->replaced[r->type]){
			record*d=by_type(b,r->type,r->index,false);
			r->mapped=d?d->handle:0xFFFF;
			continue;
		}
		unsigned h=r->handle;
		if(h>=0xFF00||occupied(b,h)){
			for(h=0;h<0xFF00&&occupied(b,h);h++);
			if(h==0xFF00)return ENOSPC;
		}
		r->mapped=(uint16_t)h;
		occupy(b,h);
	}
	return 0;
}

static const field*lookup(const field*set,size_t count,unsigned type,const char*name){
	for(size_t i=0;i<count;i++)if(set[i].type==type&&!strcmp(set[i].name,name))return &set[i];
	return NULL;
}

static bool fillable(const field*f){
	if((f->type==1||f->type==2||f->type==3)&&!strcmp(f->name,"serial-number"))return true;
	if(f->type==1&&f->kind==U)return true;
	if(f->type==4)return f->offset==8||f->offset==20||f->offset==22||
		(f->offset>=35&&f->offset<=48&&f->offset!=40);
	if(f->type==7)return f->offset==7||f->offset==9||f->offset==19||f->offset==23;
	if(f->type==16)return f->offset==7||f->offset==13||f->offset==15;
	if(f->type==17)return f->offset==8||f->offset==10||f->offset==12||f->offset==18||
		f->offset==21||f->offset==23||f->offset==28||f->offset==32||f->offset==60;
	if(f->type==19)return f->offset==4||f->offset==8||f->offset==15||f->offset==23;
	return false;
}

static int add_string(builder*b,const char*s,uint8_t*out){
	if(!*s){*out=0;return 0;}
	for(unsigned i=0;i<b->nstrings;i++)if(!strcmp(b->strings[i],s)){*out=i+1;return 0;}
	if(b->nstrings==255)return E2BIG;
	b->strings[b->nstrings++]=s;
	*out=b->nstrings;
	return 0;
}

static const char*base_string(const record*r,unsigned index){
	if(!index)return "";
	const char*p=(const char*)r->base+r->base[1];
	while(*p&&--index)p+=strlen(p)+1;
	return index||!*p?NULL:p;
}

static int uuid(const char*s,int size,uint8_t*out){
	static const uint8_t order[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
	unsigned n=0;
	if(size!=37||s[36])return EINVAL;
	for(int i=0;i<36;){
		if(i==8||i==13||i==18||i==23){if(s[i++]!='-')return EINVAL;continue;}
		unsigned value=0;
		for(unsigned j=0;j<2;j++){
			char c=s[i++];
			unsigned digit=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:16;
			if(digit>15)return EINVAL;
			value=value*16+digit;
		}
		out[order[n++]]=value;
	}
	return 0;
}

static int reference(builder*b,int node,const char*name,const void*p,int size,uint16_t*out){
	uint64_t value;
	if(p){
		if(number(p,size,4,&value))return EINVAL;
		int target=of_node_offset_by_phandle(b->dt,(uint32_t)value);
		for(size_t i=b->generated;i<b->count;i++)if(b->records[i].node==target){
			*out=b->records[i].handle;
			return 0;
		}
		return EINVAL;
	}
	char key[96];
	snprintf(key,sizeof(key),"%s-type",name);
	const fdt32_t*q=fdt_getprop(b->dt,node,key,&size);
	if(!q)return ENOENT;
	if(size!=8)return EINVAL;
	unsigned type=fdt32_to_cpu(q[0]),index=fdt32_to_cpu(q[1]);
	if(type>255||b->replaced[type])return EINVAL;
	record*r=by_type(b,type,index,true);
	if(!r)return ENOENT;
	*out=r->mapped;
	return 0;
}

static int field_value(builder*b,record*r,int node,const field*f,uint8_t*out,bool fill){
	int size,error=0;
	const void*p=fdt_getprop(b->dt,node,f->name,&size);
	uint64_t v;
	if(fill){
		if(p||!fillable(f))return EINVAL;
		unsigned type=r->type,index=r->index,offset=f->offset;
		uint32_t specified;
		if(fdt_getprop(b->dt,r->node,"system-index",NULL)){
			if(cell(b->dt,r->node,"system-index",&specified))return EINVAL;
			index=specified;
		}
		if((type==2||type==3)&&f->offset==7)type=1,index=0;
		record*source=by_type(b,type,index,true);
		if(!source||offset+f->width>source->base[1])return ENODATA;
		if(f->kind==S){
			const char*s=base_string(source,source->base[offset]);
			return s?add_string(b,s,out):EINVAL;
		}
		memcpy(out,source->base+offset,f->width);
		return 0;
	}
	if(f->kind==H){
		uint16_t h=0xFFFF;
		error=reference(b,node,f->name,p,size,&h);
		if(error==ENOENT&&!p){
			char key[96];
			snprintf(key,sizeof(key),"%s-type",f->name);
			if(fdt_getprop(b->dt,node,key,NULL))return ENOENT;
			record*source=by_type(b,r->type,r->index,true);
			if(node==r->node&&source&&f->offset+2<=source->base[1])
				error=remap(b,(uint16_t)getle(source->base+f->offset,2),&h);
			else error=0;
		}
		putle(out,h,2);
		return error;
	}
	if(!p){if(f->kind==U)memset(out,0xFF,16);return 0;}
	switch(f->kind){
		case N:
			if(!(error=number(p,size,f->width,&v)))putle(out,v,f->width);
			break;
		case S:
			if(size<1||((const char*)p)[size-1]||strlen(p)!=(size_t)size-1)return EINVAL;
			error=add_string(b,p,out);
			break;
		case U:error=uuid(p,size,out);break;
		case B:
			if(size!=f->width)return EINVAL;
			memcpy(out,p,size);
			break;
		default:return EINVAL;
	}
	return error;
}

static int emit_fields(builder*b,record*r,int node,const field*set,size_t count,uint8_t*out,unsigned*length){
	for(size_t i=0;i<count;i++){
		const field*f=&set[i];
		if(f->type!=r->type)continue;
		bool fill=node==r->node&&fdt_stringlist_search(b->dt,node,"fill-from-system",f->name)>=0;
		/* Validate newer fields as well, but do not add them to the record. */
		uint8_t scratch[16]={0};
		unsigned saved=b->nstrings;
		int error=field_value(b,r,node,f,f->version<=b->version?out+f->offset:scratch,fill);
		if(error)return fail(b,node,f->name,error);
		if(f->version>b->version){b->nstrings=saved;continue;}
		if(*length<f->offset+f->width)*length=f->offset+f->width;
	}
	return 0;
}

static const char*child_prefix(unsigned type){
	switch(type){
		case 3:return "element";
		case 9:return "peer";
		case 10:return "device";
		case 14:return "item";
		case 15:return "event";
		case 37:return "device";
		case 40:return "entry";
		case 42:return "protocol";
		case 44:return "processor";
		default:return NULL;
	}
}

static const char*handle_array(unsigned type){
	switch(type){
		case 2:return "contained-object-handles";
		case 5:return "memory-module-configuration-handles";
		case 45:return "associated-component-handles";
		default:return NULL;
	}
}

static bool metadata(const char*name){
	return !strcmp(name,"type")||!strcmp(name,"phandle")||!strcmp(name,"linux,phandle")||
		!strcmp(name,"fill-from-system")||!strcmp(name,"system-index");
}

static bool special(unsigned type,const char*name,bool child){
	if(child)return (type==40&&!strcmp(name,"value"))||
		(type==42&&!strcmp(name,"protocol-type-data"))||
		(type==44&&!strcmp(name,"processor-specific-data"));
	const char*array=handle_array(type);
	return (array&&!strcmp(name,array))||((type==11||type==12||type==13)&&!strcmp(name,"strings"))||
		(type==42&&!strcmp(name,"interface-type-specific-data"))||
		(type==32&&!strcmp(name,"boot-status-data"));
}

static int properties(builder*b,record*r,int node,bool child,bool raw){
	int prop;
	fdt_for_each_property_offset(prop,b->dt,node){
		const char*name;
		int size;
		const void*p=fdt_getprop_by_offset(b->dt,prop,&name,&size);
		if(!child&&metadata(name)){
			if(raw&&(!strcmp(name,"fill-from-system")||!strcmp(name,"system-index")))return fail(b,node,name,EINVAL);
			continue;
		}
		if(raw){
			if(!strcmp(name,"raw-data")||!strcmp(name,"strings"))continue;
			return fail(b,node,name,EINVAL);
		}
		const field*f=lookup(child?elements:fields,child?COUNT(elements):COUNT(fields),r->type,name);
		if(!child&&!f)f=lookup(trailers,COUNT(trailers),r->type,name);
		if(f||special(r->type,name,child))continue;
		size_t n=strlen(name);
		if(n>5&&!strcmp(name+n-5,"-type")){
			char key[96];
			if(n-5>=sizeof(key))return EINVAL;
			memcpy(key,name,n-5),key[n-5]=0;
			f=lookup(child?elements:fields,child?COUNT(elements):COUNT(fields),r->type,key);
			if(f&&f->kind==H&&size==8&&!fdt_getprop(b->dt,node,key,NULL))continue;
		}
		(void)p;
		return fail(b,node,name,EINVAL);
	}
	if(child&&fdt_first_subnode(b->dt,node)>=0)return fail(b,node,"nested element",EINVAL);
	return 0;
}

static int string_array(builder*b,record*r,bool raw){
	int size;
	const char*p=fdt_getprop(b->dt,r->node,"strings",&size);
	if(!p)return 0;
	if(!string_list(p,size))return EINVAL;
	for(int at=0;at<size;at+=(int)strlen(p+at)+1){
		uint8_t index;
		if(raw){
			if(b->nstrings==255)return E2BIG;
			b->strings[b->nstrings++]=p+at;
		}else{
			int error=add_string(b,p+at,&index);
			if(error)return error;
		}
	}
	return 0;
}

static int append_bytes(builder*b,int node,const char*name,uint8_t*out,unsigned*len,unsigned min){
	int size;
	const void*p=fdt_getprop(b->dt,node,name,&size);
	if(!p)size=0;
	if(size<(int)min||size>255-(int)*len)return fail(b,node,name,EINVAL);
	if(size)memcpy(out+*len,p,size);
	*len+=size;
	return 0;
}

static int variable(builder*b,record*r,uint8_t*out,unsigned*length){
	unsigned type=r->type,count=0,at=*length,count_offset=0,minimum=0;
	const char*array=handle_array(type),*prefix=child_prefix(type);
	int node,error;
	switch(type){
		case 2:case 5:at=15,count_offset=14;break;
		case 3:if(b->version>=203)at=21,count_offset=19;break;
		case 9:if(b->version>=302)at=19,count_offset=18;break;
		case 10:at=4;break;
		case 11:case 12:case 13:
			if((error=string_array(b,r,false)))return error;
			out[4]=b->nstrings;
			if(type!=13)at=5;
			break;
		case 15:if(b->version>=201)at=23,count_offset=21;break;
		case 37:at=7,count_offset=6;break;
		case 40:at=5,count_offset=4;break;
		case 42:
			at=b->version>=302?6:5;
			unsigned first=at;
			if((error=append_bytes(b,r->node,"interface-type-specific-data",out,&at,4)))return error;
			if(b->version>=302){
				out[5]=at-first;
				if(at==255)return E2BIG;
				count_offset=at++;
			}
			break;
		case 44:at=6,minimum=1;break;
		case 45:at=24,count_offset=23;break;
	}
	if(array){
		int size;
		const fdt32_t*p=fdt_getprop(b->dt,r->node,array,&size);
		if(p){
			if(size<0||size%4||(unsigned)(size/4)>(255-at)/2)return E2BIG;
			for(int i=0;i<size/4;i++){
				uint16_t h;
				if((error=reference(b,r->node,array,p+i,4,&h)))return fail(b,r->node,array,error);
				putle(out+at,h,2),at+=2,count++;
			}
		}
	}
	fdt_for_each_subnode(node,b->dt,r->node){
		const char*name=fdt_get_name(b->dt,node,NULL);
		if(!prefix||strncmp(name,prefix,strlen(prefix))||
			(name[strlen(prefix)]&&name[strlen(prefix)]!='@'&&name[strlen(prefix)]!='-'))return fail(b,node,"element",EINVAL);
		if((error=properties(b,r,node,true,false)))return error;
		unsigned saved=b->nstrings;
		uint8_t item[255]={0};
		unsigned len=0;
		if((error=emit_fields(b,r,node,elements,COUNT(elements),item,&len)))return error;
		if(type==40){
			if((error=append_bytes(b,node,"value",item,&len,1)))return error;
			item[0]=len;
		}else if(type==42){
			len=2;
			if((error=append_bytes(b,node,"protocol-type-data",item,&len,0)))return error;
			item[1]=len-2;
		}else if(type==44){
			if((error=append_bytes(b,node,"processor-specific-data",item,&len,0)))return error;
			item[0]=len-2;
		}
		if((type==3&&b->version<203)||(type==9&&b->version<302)||
			(type==15&&b->version<201)||(type==42&&b->version<302)){
			b->nstrings=saved;
			continue;
		}
		if(at+len>255)return E2BIG;
		memcpy(out+at,item,len),at+=len,count++;
	}
	if(count<minimum||(type==44&&count!=1))return EINVAL;
	if(count_offset)out[count_offset]=count;
	if(type==3&&b->version>=203)out[20]=3;
	if(type==15&&b->version>=201)out[22]=2;
	uint8_t tail[16]={0};
	unsigned len=0;
	if((error=emit_fields(b,r,r->node,trailers,COUNT(trailers),tail,&len)))return error;
	if(at+len>255)return E2BIG;
	memcpy(out+at,tail,len),at+=len;
	if(type==32&&(error=append_bytes(b,r->node,"boot-status-data",out,&at,0)))return error;
	*length=at;
	return 0;
}

static unsigned first_version(unsigned type){
	if(type<=12||type==14||type==15)return 200;
	if(type==13||type<=25)return 201;
	if(type<=30)return 202;
	if(type<=39||type==126||type==127)return 203;
	if(type<=42)return 206;
	if(type==43)return 301;
	if(type==44)return 303;
	if(type<=46)return 305;
	return 0;
}

static int emit(builder*b,record*r){
	uint8_t out[255]={0};
	unsigned len=4;
	int size,error;
	b->nstrings=0;
	const void*raw=fdt_getprop(b->dt,r->node,"raw-data",&size);
	if((error=properties(b,r,r->node,false,raw!=NULL)))return error;
	if(raw){
		if(size>251||fdt_first_subnode(b->dt,r->node)>=0)return EINVAL;
		memcpy(out+4,raw,size),len+=size;
		if((error=string_array(b,r,true)))return error;
	}else{
		unsigned v=first_version(r->type);
		if(!v||b->version<v)return fail(b,r->node,"type/version",EINVAL);
		const char*fill=fdt_getprop(b->dt,r->node,"fill-from-system",&size);
		if(fill){
			if(!string_list(fill,size))return EINVAL;
			for(int at=0;at<size;at+=(int)strlen(fill+at)+1){
				const field*f=lookup(fields,COUNT(fields),r->type,fill+at);
				if(!f||!fillable(f))return fail(b,r->node,fill+at,EINVAL);
			}
		}
		/* Language indices refer to the installable string set. */
		if(r->type==13&&(error=string_array(b,r,false)))return error;
		if((error=emit_fields(b,r,r->node,fields,COUNT(fields),out,&len)))return error;
		if((error=variable(b,r,out,&len)))return fail(b,r->node,"variable fields",error);
		if(r->type==0&&b->version>=201&&b->version<203)len=19;
	}
	out[0]=r->type,out[1]=len;
	putle(out+2,r->handle,2);
	if(r->type==31&&!raw){
		uint8_t sum=0;
		out[4]=0;
		for(unsigned i=0;i<len;i++)sum+=out[i];
		out[4]=0-sum;
	}
	size_t total=len+1+!b->nstrings;
	for(unsigned i=0;i<b->nstrings;i++)total+=strlen(b->strings[i])+1;
	if(total>SMBIOS_DT_LIMIT-b->size)return E2BIG;
	memcpy(b->data+b->size,out,len),b->size+=len;
	for(unsigned i=0;i<b->nstrings;i++){
		size_t n=strlen(b->strings[i])+1;
		memcpy(b->data+b->size,b->strings[i],n),b->size+=n;
	}
	b->data[b->size++]=0;
	if(!b->nstrings)b->data[b->size++]=0;
	return 0;
}

static int generated(builder*b,record*r){
	if(r->size>SMBIOS_DT_LIMIT-b->size)return E2BIG;
	uint8_t*p=b->data+b->size;
	memcpy(p,r->base,r->size);
	putle(p+2,r->mapped,2);
	for(size_t i=0;i<COUNT(fields);i++){
		const field*f=&fields[i];
		if(f->type!=r->type||f->kind!=H||f->offset+2>p[1])continue;
		uint16_t h;
		int error=remap(b,(uint16_t)getle(p+f->offset,2),&h);
		if(error)return fail(b,-1,"generated handle reference",error);
		putle(p+f->offset,h,2);
	}
	b->size+=r->size;
	return 0;
}

static int validate_fields(const uint8_t*p,unsigned length,const field*set,size_t count,
	unsigned type,unsigned strings,const uint8_t*handles){
	for(size_t i=0;i<count;i++){
		const field*f=&set[i];
		if(f->type!=type||f->offset+f->width>length)continue;
		if(f->kind==S&&p[f->offset]>strings)return EINVAL;
		if(f->kind==H){
			unsigned h=(unsigned)getle(p+f->offset,2);
			if(h<0xFFFE&&!(handles[h/8]&(1U<<(h%8))))return EINVAL;
		}
	}
	return 0;
}

static int validate_array(const uint8_t*p,unsigned at,unsigned n,unsigned stride,
	unsigned offset,const uint8_t*handles){
	if(at+n*stride>p[1])return EINVAL;
	for(unsigned i=0;i<n;i++){
		unsigned h=(unsigned)getle(p+at+i*stride+offset,2);
		if(h<0xFFFE&&!(handles[h/8]&(1U<<(h%8))))return EINVAL;
	}
	return 0;
}

int smbios_dt_validate(const void*data,size_t size){
	const uint8_t*p=data;
	uint8_t*handles=calloc(1,8192);
	size_t end=0;
	int error=EINVAL;
	if(!handles)return ENOMEM;
	if(!p||size>SMBIOS_DT_LIMIT)goto done;
	for(size_t at=0;at<size;at+=end){
		if(record_size(p+at,size-at,&end))goto done;
		unsigned h=(unsigned)getle(p+at+2,2);
		if(handles[h/8]&(1U<<(h%8)))goto done;
		handles[h/8]|=1U<<(h%8);
		if(p[at]==127&&(end!=6||at+end!=size))goto done;
		if(at+end==size&&p[at]!=127)goto done;
	}
	if(!size)goto done;
	for(size_t at=0;at<size;at+=end){
		const uint8_t*r=p+at;
		unsigned strings=0,type=r[0],length=r[1];
		if(record_size(r,size-at,&end))goto done;
		for(size_t n=length;n+1<end&&r[n];n+=strlen((const char*)r+n)+1)strings++;
		if(strings>255||validate_fields(r,length,fields,COUNT(fields),type,strings,handles))goto done;
		if(type==2&&length>=15&&validate_array(r,15,r[14],2,0,handles))goto done;
		if(type==5&&length>=15&&validate_array(r,15,r[14],2,0,handles))goto done;
		if(type==45&&length>=24&&validate_array(r,24,r[23],2,0,handles))goto done;
		unsigned start=0,count=0,stride=0;
		switch(type){
			case 3:if(length>=21){start=21;count=r[19];stride=r[20];if(count&&stride<3)goto done;}break;
			case 9:if(length>=19)start=19,count=r[18],stride=5;break;
			case 10:start=4;count=(length-4)/2;stride=2;if((length-4)%2)goto done;break;
			case 14:if(length>=5){start=5;count=(length-5)/3;stride=3;if((length-5)%3)goto done;}break;
			case 15:if(length>=23){start=23;count=r[21];stride=r[22];if(count&&stride<2)goto done;}break;
			case 37:if(length>=7)start=7,count=r[6],stride=3;break;
			case 40:if(length>=5)start=5,count=r[4];break;
			case 42:if(length>=11){start=6+r[5];if(start>length)goto done;if(start<length)count=r[start++];}break;
			case 44:if(length>=8)start=6,count=1;break;
		}
		for(unsigned i=0;i<count;i++){
			unsigned n=stride;
			if(type==40){if(start>=length)goto done;n=r[start];}
			if(type==44){if(start>=length)goto done;n=2+r[start];}
			if(type==42){if(start+2>length)goto done;n=2+r[start+1];}
			if(!n||start+n>length||((type==40)&&n<6)||((type==44)&&n<2))goto done;
			if(validate_fields(r+start,n,elements,COUNT(elements),type,strings,handles))goto done;
			start+=n;
		}
		if(start>length||((type==11||type==12)&&length>=5&&r[4]!=strings))goto done;
		if(type==3&&length>=21&&validate_fields(r+start,length-start,trailers,COUNT(trailers),type,strings,handles))goto done;
	}
	error=0;
done:
	free(handles);
	return error;
}

__attribute__((weak)) void*smbios_dt_alloc(size_t size){return malloc(size);}
__attribute__((weak)) void smbios_dt_free(void*buffer){free(buffer);}

int smbios_dt_build(const void*dt,size_t size,const void*root,const char*board,const void*baseline,
	size_t baseline_size,smbios_dt_result*result,char*error,size_t error_size){
	if(!result||baseline_size>SMBIOS_DT_LIMIT||(!baseline&&baseline_size))return EINVAL;
	int status=smbios_dt_match(dt,size,root,board,NULL),node,smbios;
	if(error&&error_size)*error=0;
	if(status){if(error&&error_size)snprintf(error,error_size,"description %s",status==ENOENT?"does not match":"is invalid");return status;}
	if((smbios=of_path_offset(dt,"/smbios"))<0)return EINVAL;
	/* Other top-level nodes are device-class data, each naming its controllers. */
	fdt_for_each_subnode(node,dt,0){
		const char*name=fdt_get_name(dt,node,NULL);
		int size;
		const char*compatible;
		if(node==smbios||!strncmp(name,"match-",6)||!strcmp(name,"__symbols__")||
			!strcmp(name,"machine")||!strcmp(name,"devices"))continue;
		compatible=fdt_getprop(dt,node,"compatible",&size);
		if(!string_list(compatible,size)){
			if(error&&error_size)snprintf(error,error_size,"node %s needs a compatible list",name);
			return EINVAL;
		}
	}
	int length;
	const fdt32_t*version=fdt_getprop(dt,smbios,"version",&length);
	if(!version||length!=12)return EINVAL;
	unsigned major=fdt32_to_cpu(version[0]),minor=fdt32_to_cpu(version[1]),rev=fdt32_to_cpu(version[2]);
	if(major<2||major>3||minor>(major==2?8U:9U)||rev>255)return EINVAL;
	builder*b=calloc(1,sizeof(*b));
	if(!b)return ENOMEM;
	b->dt=dt,b->version=major*100+minor,b->error=error,b->error_size=error_size;
	size_t capacity=baseline_size/6+1;
	fdt_for_each_subnode(node,dt,smbios)capacity++;
	if(capacity>0xFF00){status=E2BIG;goto done;}
	b->records=smbios_dt_alloc(capacity*sizeof(*b->records));
	b->occupied=smbios_dt_alloc(8192);
	b->data=smbios_dt_alloc(SMBIOS_DT_LIMIT);
	if(!b->records||!b->occupied||!b->data){status=ENOMEM;goto done;}
	memset(b->records,0,capacity*sizeof(*b->records));
	memset(b->occupied,0,8192);
	unsigned indices[256]={0};
	const uint8_t*p=baseline;
	for(size_t at=0;at<baseline_size;){
		size_t n;
		if((status=record_size(p+at,baseline_size-at,&n)))goto done;
		unsigned h=(unsigned)getle(p+at+2,2),type=p[at];
		if(occupied(b,h)){status=EINVAL;goto done;}
		occupy(b,h);
		b->records[b->count++]=(record){.node=-1,.type=type,.index=indices[type]++,
			.handle=h,.base=p+at,.size=n};
		at+=n;
		if(type==127&&at!=baseline_size){status=EINVAL;goto done;}
	}
	b->generated=b->count;
	memset(b->occupied,0,8192),memset(indices,0,sizeof(indices));
	fdt_for_each_subnode(node,dt,smbios){
		const char*name=fdt_get_name(dt,node,NULL);
		char*end;
		uint32_t type;
		if(strncmp(name,"table@",6)||!name[6]){status=fail(b,node,"node name",EINVAL);goto done;}
		for(const char*q=name+6;*q;q++)if(!((*q>='0'&&*q<='9')||(*q>='a'&&*q<='f'))){status=EINVAL;goto done;}
		unsigned long h=strtoul(name+6,&end,16);
		if(*end||h>=0xFF00||cell(dt,node,"type",&type)||type>255){status=fail(b,node,"type/handle",EINVAL);goto done;}
		uint32_t phandle=0,legacy=0,index;
		if(fdt_getprop(dt,node,"phandle",NULL)){
			if(cell(dt,node,"phandle",&phandle)||!phandle||phandle==UINT32_MAX||
				of_node_offset_by_phandle(dt,phandle)!=node){status=fail(b,node,"phandle",EINVAL);goto done;}
		}
		if(fdt_getprop(dt,node,"linux,phandle",NULL)){
			if(cell(dt,node,"linux,phandle",&legacy)||!legacy||legacy==UINT32_MAX||
				(phandle&&legacy!=phandle)||of_node_offset_by_phandle(dt,legacy)!=node){status=fail(b,node,"linux,phandle",EINVAL);goto done;}
		}
		if(fdt_getprop(dt,node,"system-index",NULL)&&cell(dt,node,"system-index",&index)){status=EINVAL;goto done;}
		b->records[b->count++]=(record){.node=node,.type=type,.index=indices[type]++,.handle=(uint16_t)h};
		b->replaced[type]=true;
	}
	if(indices[127]>1){status=EINVAL;goto done;}
	if((status=handles(b)))goto done;
	for(size_t i=b->generated;i<b->count;i++)if(b->records[i].type!=127){
		if((status=emit(b,&b->records[i])))goto done;
	}
	for(size_t i=0;i<b->generated;i++)if(!b->replaced[b->records[i].type]&&b->records[i].type!=127){
		if((status=generated(b,&b->records[i])))goto done;
	}
	record*end=by_type(b,127,0,false);
	if(end)status=emit(b,end);
	else{
		record*old=by_type(b,127,0,true);
		unsigned h=old?old->mapped:127;
		if(!old&&occupied(b,h))for(h=0;h<0xFF00&&occupied(b,h);h++);
		if(h>=0xFF00){status=ENOSPC;goto done;}
		uint8_t terminator[]={127,4,0,0,0,0};
		putle(terminator+2,h,2);
		if(b->size>SMBIOS_DT_LIMIT-6)status=E2BIG;
		else memcpy(b->data+b->size,terminator,6),b->size+=6;
	}
	if(!status)status=smbios_dt_validate(b->data,b->size);
	if(!status){
		uint8_t*data=malloc(b->size);
		if(data){
			memcpy(data,b->data,b->size);
			*result=(smbios_dt_result){.data=data,.size=b->size,.version={major,minor,rev}};
		}else status=ENOMEM;
	}
done:
	if(status&&error&&error_size&&!*error)snprintf(error,error_size,"SMBIOS description: %s",strerror(status));
	smbios_dt_free(b->data),smbios_dt_free(b->records),smbios_dt_free(b->occupied),free(b);
	return status;
}
