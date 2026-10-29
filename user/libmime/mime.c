/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/mime.h>
#include<errno.h>
#include<fnmatch.h>
#include<mxml.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct gui_mime_glob gui_mime_glob;
typedef struct gui_mime_magic gui_mime_magic;
typedef struct gui_mime_type gui_mime_type;

struct gui_mime_glob{
	char*pattern;
	unsigned weight;
};

struct gui_mime_magic{
	uint16_t offset_min,offset_max;
	uint16_t priority;
	uint8_t value[GUI_MIME_MAGIC_MAX];
	uint8_t mask[GUI_MIME_MAGIC_MAX];
	size_t size;
};

struct gui_mime_type{
	char*name;
	char**aliases;
	size_t alias_count,alias_capacity;
	gui_mime_glob*globs;
	size_t glob_count,glob_capacity;
	gui_mime_magic*magic;
	size_t magic_count,magic_capacity;
};

static bool mime_string_valid(const char*text,size_t maximum){
	return text&&text[0]&&strnlen(text,maximum)<maximum;
}

bool gui_mime_type_valid(const char*type){
	const char*slash;
	if(!mime_string_valid(type,GUI_MIME_TYPE_MAX)||!(slash=strchr(type,'/'))||
		slash==type||!slash[1]||strchr(slash+1,'/'))return false;
	for(const char*p=type;*p;p++)if(!((*p>='a'&&*p<='z')||
		(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='/'||*p=='+'||
		*p=='-'||*p=='.'))return false;
	return true;
}

static void mime_type_clear(gui_mime_type*type){
	if(!type)return;
	for(size_t index=0;index<type->alias_count;index++)free(type->aliases[index]);
	for(size_t index=0;index<type->glob_count;index++)free(type->globs[index].pattern);
	free(type->aliases);free(type->globs);free(type->magic);free(type->name);
	*type=(gui_mime_type){0};
}

void gui_mime_database_clear(gui_mime_database*database){
	gui_mime_type*types;
	if(!database)return;
	types=database->types;
	for(size_t index=0;index<database->count;index++)mime_type_clear(&types[index]);
	free(types);*database=(gui_mime_database){0};
}

static int reserve(void**items,size_t*capacity,size_t required,size_t size){
	size_t next=*capacity?:4U;
	void*grown;
	if(required<=*capacity)return 0;
	while(next<required){
		if(next>SIZE_MAX/2U){next=required;break;}
		next*=2U;
	}
	if(next>SIZE_MAX/size){errno=EOVERFLOW;return -1;}
	if(!(grown=realloc(*items,next*size)))return -1;
	*items=grown;*capacity=next;
	return 0;
}

static gui_mime_type*find_type(gui_mime_database*database,const char*name){
	gui_mime_type*types=database->types;
	for(size_t index=0;index<database->count;index++)
		if(!strcmp(types[index].name,name))return &types[index];
	return NULL;
}

static int add_type(gui_mime_database*database,const char*name,gui_mime_type**result){
	gui_mime_type*types;
	if(!gui_mime_type_valid(name)){errno=EINVAL;return -1;}
	if(find_type(database,name)){errno=EEXIST;return -1;}
	if(reserve(&database->types,&database->capacity,database->count+1U,
		sizeof(gui_mime_type))<0)return -1;
	types=database->types;types[database->count]=(gui_mime_type){0};
	if(!(types[database->count].name=strdup(name)))return -1;
	*result=&types[database->count++];
	return 0;
}

static int add_alias(gui_mime_type*type,const char*name){
	char**aliases;
	if(!gui_mime_type_valid(name)){errno=EINVAL;return -1;}
	for(size_t index=0;index<type->alias_count;index++)
		if(!strcmp(type->aliases[index],name)){errno=EEXIST;return -1;}
	if(reserve((void**)&type->aliases,&type->alias_capacity,
		type->alias_count+1U,sizeof(char*))<0)return -1;
	aliases=type->aliases;
	if(!(aliases[type->alias_count]=strdup(name)))return -1;
	type->alias_count++;
	return 0;
}

static int parse_number(const char*text,unsigned maximum,unsigned*value){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;parsed=strtoul(text,&end,10);
	if(errno||end==text||*end||parsed>maximum){errno=EINVAL;return -1;}
	*value=(unsigned)parsed;
	return 0;
}

static int parse_offset(const char*text,unsigned*first,unsigned*last){
	const char*separator=strchr(text?:"",':');
	char start[16];
	if(!text){errno=EINVAL;return -1;}
	if(!separator){
		if(parse_number(text,4095U,first)<0)return -1;
		*last=*first;return 0;
	}
	if(separator==text||(size_t)(separator-text)>=sizeof(start)){
		errno=EINVAL;return -1;
	}
	memcpy(start,text,(size_t)(separator-text));start[separator-text]=0;
	if(parse_number(start,4095U,first)<0||
		parse_number(separator+1,4095U,last)<0||*last<*first){errno=EINVAL;return -1;}
	return 0;
}

static int unescape(const char*text,uint8_t*out,size_t capacity,size_t*size){
	size_t count=0;
	if(!text){errno=EINVAL;return -1;}
	for(size_t index=0;text[index];){
		unsigned value=(unsigned char)text[index++];
		if(value=='\\'){
			unsigned digits=0;
			if(text[index]=='x'||text[index]=='X'){
				int hi,lo;
				index++;
				hi=text[index]?text[index++]:0;
				lo=text[index]?text[index++]:0;
				if(hi>='0'&&hi<='9')hi-='0';
				else if(hi>='a'&&hi<='f')hi=hi-'a'+10;
				else if(hi>='A'&&hi<='F')hi=hi-'A'+10;
				else{errno=EINVAL;return -1;}
				if(lo>='0'&&lo<='9')lo-='0';
				else if(lo>='a'&&lo<='f')lo=lo-'a'+10;
				else if(lo>='A'&&lo<='F')lo=lo-'A'+10;
				else{errno=EINVAL;return -1;}
				value=(unsigned)((hi<<4)|lo);
			}else if(text[index]>='0'&&text[index]<='7'){
				while(digits<3U&&text[index]>='0'&&text[index]<='7'){
					value=(value=='\\'?0U:value)*8U+(unsigned)(text[index++]-'0');
					digits++;
				}
				if(value>0xffU){errno=EINVAL;return -1;}
			}else switch(text[index++]){
			case 'n':value='\n';break;
			case 'r':value='\r';break;
			case 't':value='\t';break;
			case '\\':value='\\';break;
			default:errno=EINVAL;return -1;
			}
		}
		if(count==capacity){errno=E2BIG;return -1;}
		out[count++]=(uint8_t)value;
	}
	*size=count;
	if(!count){errno=EINVAL;return -1;}
	return 0;
}

static int parse_hex_mask(const char*text,uint8_t*out,size_t expected){
	size_t length=strlen(text);
	if(length>2U&&text[0]=='0'&&(text[1]=='x'||text[1]=='X'))text+=2,length-=2U;
	if(length==expected*2U){
		for(size_t index=0;index<expected;index++){
			char byte[3]={text[index*2U],text[index*2U+1U],0};
			char*end;
			unsigned long value=strtoul(byte,&end,16);
			if(*end){errno=EINVAL;return -1;}
			out[index]=(uint8_t)value;
		}
		return 0;
	}
	if(length&&text[0]=='\\'){
		size_t actual;
		return unescape(text,out,expected,&actual)<0||actual!=expected?-1:0;
	}
	errno=EINVAL;return -1;
}

static int add_glob(gui_mime_type*type,const char*pattern,unsigned weight){
	gui_mime_glob*globs;
	if(!mime_string_valid(pattern,GUI_MIME_PATTERN_MAX)){errno=EINVAL;return -1;}
	if(reserve((void**)&type->globs,&type->glob_capacity,
		type->glob_count+1U,sizeof(gui_mime_glob))<0)return -1;
	globs=type->globs;
	if(!(globs[type->glob_count].pattern=strdup(pattern)))return -1;
	globs[type->glob_count].weight=weight;type->glob_count++;
	return 0;
}

static int add_magic(gui_mime_type*type,mxml_node_t*node,unsigned priority){
	gui_mime_magic*matches;
	const char*match_type=mxmlElementGetAttr(node,"type");
	const char*value=mxmlElementGetAttr(node,"value");
	const char*mask=mxmlElementGetAttr(node,"mask");
	const char*offset=mxmlElementGetAttr(node,"offset");
	unsigned first,last;
	gui_mime_magic match={.priority=(uint16_t)priority};
	if(!match_type||strcmp(match_type,"string")||!value||!offset||
		parse_offset(offset,&first,&last)<0||
		unescape(value,match.value,sizeof(match.value),&match.size)<0||
		(last+match.size)>4096U){errno=EINVAL;return -1;}
	if(mask){
		if(parse_hex_mask(mask,match.mask,match.size)<0)return -1;
	}else memset(match.mask,0xff,match.size);
	match.offset_min=(uint16_t)first,match.offset_max=(uint16_t)last;
	if(reserve((void**)&type->magic,&type->magic_capacity,
		type->magic_count+1U,sizeof(gui_mime_magic))<0)return -1;
	matches=type->magic;matches[type->magic_count++]=match;
	return 0;
}

static int parse_mime_type(gui_mime_database*database,mxml_node_t*node){
	const char*name=mxmlElementGetAttr(node,"type");
	gui_mime_type*type;
	if(!name||add_type(database,name,&type)<0)return -1;
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;child=mxmlGetNextSibling(child)){
		const char*tag,*attr;
		if(mxmlGetType(child)!=MXML_ELEMENT)continue;
		tag=mxmlGetElement(child);
		if(!strcmp(tag,"alias")){
			attr=mxmlElementGetAttr(child,"type");
			if(add_alias(type,attr)<0)return -1;
		}else if(!strcmp(tag,"glob")){
			unsigned weight=50;
			attr=mxmlElementGetAttr(child,"pattern");
			const char*weight_text=mxmlElementGetAttr(child,"weight");
			if(weight_text&&parse_number(weight_text,100U,&weight)<0)return -1;
			if(add_glob(type,attr,weight)<0)return -1;
		}else if(!strcmp(tag,"magic")){
			unsigned priority=50;
			const char*priority_text=mxmlElementGetAttr(child,"priority");
			if(priority_text&&parse_number(priority_text,100U,&priority)<0)return -1;
			for(mxml_node_t*match=mxmlGetFirstChild(child);match;
				match=mxmlGetNextSibling(match))if(
					mxmlGetType(match)==MXML_ELEMENT&&
					!strcmp(mxmlGetElement(match),"match")&&
					add_magic(type,match,priority)<0)return -1;
		}
	}
	return 0;
}

int gui_mime_database_load(gui_mime_database*database,const char*path){
	mxml_node_t*tree,*root;
	FILE*file;
	gui_mime_database parsed={0};
	int saved;
	if(!database||!path){errno=EINVAL;return -1;}
	if(!(file=fopen(path,"r")))return -1;
	tree=mxmlLoadFile(NULL,file,MXML_OPAQUE_CALLBACK);
	saved=errno;fclose(file);errno=saved;
	if(!tree){errno=EINVAL;return -1;}
	root=mxmlFindElement(tree,tree,"mime-info",NULL,NULL,MXML_DESCEND_FIRST);
	if(!root){errno=EINVAL;goto fail;}
	for(mxml_node_t*node=mxmlGetFirstChild(root);node;node=mxmlGetNextSibling(node))
		if(mxmlGetType(node)==MXML_ELEMENT&&
			!strcmp(mxmlGetElement(node),"mime-type")&&
			parse_mime_type(&parsed,node)<0)goto fail;
	if(!parsed.count||!find_type(&parsed,"application/octet-stream")){
		errno=EINVAL;goto fail;
	}
	mxmlDelete(tree);gui_mime_database_clear(database);*database=parsed;
	return 0;
fail:
	saved=errno?:EINVAL;mxmlDelete(tree);gui_mime_database_clear(&parsed);errno=saved;
	return -1;
}

const char*gui_mime_canonical_type(const gui_mime_database*database,const char*type){
	gui_mime_type*types=database?database->types:NULL;
	if(!database||!gui_mime_type_valid(type))return NULL;
	for(size_t index=0;index<database->count;index++){
		if(!strcmp(types[index].name,type))return types[index].name;
		for(size_t alias=0;alias<types[index].alias_count;alias++)
			if(!strcmp(types[index].aliases[alias],type))return types[index].name;
	}
	return NULL;
}

static bool magic_matches(const gui_mime_magic*magic,const uint8_t*sample,size_t size){
	for(size_t offset=magic->offset_min;offset<=magic->offset_max;offset++){
		if(offset+magic->size>size)break;
		for(size_t byte=0;byte<magic->size;byte++)
			if((sample[offset+byte]&magic->mask[byte])!=
				(magic->value[byte]&magic->mask[byte]))break;
			else if(byte+1U==magic->size)return true;
	}
	return false;
}

static unsigned char fold(unsigned char value){
	return value>='A'&&value<='Z'?(unsigned char)(value-'A'+'a'):value;
}

static bool glob_matches(const char*pattern,const char*name){
	char lowered[GUI_MIME_PATTERN_MAX],base[GUI_MIME_PATTERN_MAX];
	size_t length=strlen(name);
	if(length>=sizeof(base))return false;
	for(size_t index=0;index<=length;index++)base[index]=(char)fold((unsigned char)name[index]);
	length=strlen(pattern);
	if(length>=sizeof(lowered))return false;
	for(size_t index=0;index<=length;index++)lowered[index]=(char)fold((unsigned char)pattern[index]);
	return fnmatch(lowered,base,FNM_PERIOD)==0;
}

const char*gui_mime_detect(
	const gui_mime_database*database,const char*path,
	const void*sample_data,size_t sample_size
){
	const uint8_t*sample=sample_data;
	const gui_mime_type*types;
	const char*base,*magic_type=NULL,*glob_type=NULL,*fallback=NULL;
	unsigned magic_priority=0,glob_weight=0;
	if(!database||!path||!path[0]){errno=EINVAL;return NULL;}
	if(sample_size>GUI_MIME_SAMPLE_MAX){errno=E2BIG;return NULL;}
	if(sample_size&&!sample_data){errno=EINVAL;return NULL;}
	if(!database->types||!database->count){errno=EINVAL;return NULL;}
	types=database->types;
	for(size_t index=0;index<database->count;index++){
		if(!gui_mime_type_valid(types[index].name)){errno=EINVAL;return NULL;}
		if(types[index].name&&!strcmp(types[index].name,"application/octet-stream"))
			fallback=types[index].name;
	}
	if(!fallback){errno=EINVAL;return NULL;}
	base=strrchr(path,'/');base=base?base+1:path;
	for(size_t index=0;index<database->count;index++){
		for(size_t match=0;match<types[index].magic_count;match++)
			if(sample_size&&magic_matches(&types[index].magic[match],sample,sample_size)&&
				(!magic_type||types[index].magic[match].priority>magic_priority)){
				magic_priority=types[index].magic[match].priority;
				magic_type=types[index].name;
			}
	}
	if(magic_type)return magic_type;
	for(size_t index=0;index<database->count;index++)
		for(size_t glob=0;glob<types[index].glob_count;glob++)
			if(glob_matches(types[index].globs[glob].pattern,base)&&
				(!glob_type||types[index].globs[glob].weight>glob_weight)){
				glob_weight=types[index].globs[glob].weight;
				glob_type=types[index].name;
			}
	return glob_type?:fallback;
}
