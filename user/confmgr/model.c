/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"model.h"
#include<cJSON.h>
#include<gui/file-chooser.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<math.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<unistd.h>

#define CONFMGR_DEPTH_MAX 32U
#define CONFMGR_FILE_MAX (1024U*1024U)

static int reserve(void**items,size_t*capacity,size_t required,size_t size){
	size_t next=*capacity?:8U;
	void*value;
	if(required<=*capacity)return 0;
	while(next<required){
		if(next>SIZE_MAX/2U){next=required;break;}
		next*=2U;
	}
	if(next>SIZE_MAX/size){errno=EOVERFLOW;return -1;}
	if(!(value=realloc(*items,next*size)))return -1;
	*items=value;*capacity=next;
	return 0;
}

static void node_free(confmgr_node*node){
	if(!node)return;
	for(size_t i=0;i<node->count;i++)node_free(node->children[i]);
	free(node->children);ipcbus_value_free(node->value);
	free(node->path);free(node->name);free(node);
}

void confmgr_model_init(confmgr_model*model){
	if(model){
		memset(model,0,sizeof(*model));
		(void)snprintf(model->namespace_name,sizeof(model->namespace_name),
			"%s",CONF_NAMESPACE_SYSTEM);
	}
}

void confmgr_model_destroy(confmgr_model*model){
	if(!model)return;
	node_free(model->root);
	for(size_t i=0;i<model->expanded_count;i++)free(model->expanded[i]);
	free(model->expanded);free(model->rows);
	memset(model,0,sizeof(*model));
}

int confmgr_model_set_namespace(confmgr_model*model,const char*name){
	size_t length;
	if(!model||!name||!name[0]){errno=EINVAL;return -1;}
	length=strlen(name);
	if(length>=sizeof(model->namespace_name)||strchr(name,'/')||
		strchr(name,'\\')||strchr(name,' ')||strchr(name,'\t')||
		strchr(name,'\n')){
		errno=EINVAL;
		return -1;
	}
	memcpy(model->namespace_name,name,length+1U);
	return 0;
}

const char*confmgr_model_namespace(const confmgr_model*model){
	return model&&model->namespace_name[0]?model->namespace_name:
		CONF_NAMESPACE_SYSTEM;
}

static confmgr_node*node_new(const char*name,const char*path,confmgr_kind kind,unsigned depth){
	confmgr_node*node;
	if(!(node=calloc(1,sizeof(*node))))return NULL;
	node->kind=kind;node->depth=depth;
	if(!(node->name=strdup(name))||!(node->path=strdup(path))){
		free(node->name);free(node);
		return NULL;
	}
	return node;
}

static int node_add(confmgr_node*parent,confmgr_node*node){
	if(reserve((void**)&parent->children,&parent->capacity,parent->count+1U,
		sizeof(*parent->children))<0)return -1;
	parent->children[parent->count++]=node;
	return 0;
}

static int node_compare(const void*a,const void*b){
	const confmgr_node*left=*(const confmgr_node*const*)a;
	const confmgr_node*right=*(const confmgr_node*const*)b;
	return strcmp(left->name,right->name);
}

static void node_sort(confmgr_node*node){
	for(size_t i=0;i<node->count;i++)node_sort(node->children[i]);
	if(node->count>1)qsort(node->children,node->count,sizeof(*node->children),node_compare);
}

static int expanded_compare(const void*a,const void*b){
	return strcmp(*(const char*const*)a,*(const char*const*)b);
}

static bool expanded(const confmgr_model*model,const char*path){
	size_t lo=0,hi=model->expanded_count;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		int order=strcmp(model->expanded[mid],path);
		if(!order)return true;
		if(order<0)lo=mid+1U;else hi=mid;
	}
	return false;
}

static void apply_expanded(confmgr_model*model,confmgr_node*node){
	if(node==model->root&&model->expanded_count>1U)
		qsort(model->expanded,model->expanded_count,sizeof(*model->expanded),
			expanded_compare);
	node->expanded=expanded(model,node->path);
	for(size_t i=0;i<node->count;i++)apply_expanded(model,node->children[i]);
}

static confmgr_kind value_kind(const ipcbus_value*value){
	switch(ipcbus_value_type(value)){
	case IPCBUS_TYPE_BOOL:return CONFMGR_BOOL;
	case IPCBUS_TYPE_INTEGER:return CONFMGR_INTEGER;
	case IPCBUS_TYPE_NUMBER:return CONFMGR_NUMBER;
	case IPCBUS_TYPE_STRING:return CONFMGR_STRING;
	case IPCBUS_TYPE_ARRAY:return CONFMGR_LIST;
	case IPCBUS_TYPE_MAP:return CONFMGR_MAP;
	case IPCBUS_TYPE_NULL:return CONFMGR_NULL;
	case IPCBUS_TYPE_BLOB:return CONFMGR_BLOB;
	default:return CONFMGR_INVALID;
	}
}

static int add_path(confmgr_model*model,const char*path,confmgr_node**result){
	char current[CONF_PATH_MAX]="/";
	const char*part;
	confmgr_node*parent=model->root;
	if(result)*result=NULL;
	if(!path||path[0]!='/'||!path[1]){errno=EINVAL;return -1;}
	part=path+1;
	while(*part){
		const char*end=strchr(part,'/');
		size_t length=end?(size_t)(end-part):strlen(part);
		char name[CONF_PATH_MAX];
		confmgr_node*node=NULL;
		if(!length||length>=sizeof(name)){errno=EINVAL;return -1;}
		memcpy(name,part,length);name[length]=0;
		if(confmgr_join_path(current,sizeof(current),parent->path,name)<0)return -1;
		for(size_t i=0;i<parent->count;i++)
			if(!strcmp(parent->children[i]->name,name)){node=parent->children[i];break;}
		if(!node){
			unsigned depth=parent->depth+(parent==model->root?0U:1U);
			node=node_new(name,current,CONFMGR_DIRECTORY,depth);
			if(!node)return -1;
			if(node_add(parent,node)<0){node_free(node);return -1;}
		}
		if(!end)return *result=node,0;
		if(node->kind!=CONFMGR_DIRECTORY||node->secret){errno=ENOTDIR;return -1;}
		parent=node;part=end+1;
	}
	errno=EINVAL;return -1;
}

static int load_directory(confmgr_model*model,int bus,confmgr_node*parent){
	ipcbus_value*list=NULL;
	int saved=0;
	if(parent->depth>=CONFMGR_DEPTH_MAX){errno=E2BIG;return -1;}
	if(conf_list(bus,confmgr_model_namespace(model),parent->path,&list)<0)return -1;
	for(size_t i=0;i<ipcbus_value_count(list);i++){
		const char*name=ipcbus_value_key_at(list,i);
		const ipcbus_value*listed=name?ipcbus_value_get(list,name):NULL;
		char path[CONF_PATH_MAX];
		confmgr_node*node;
		bool directory;
		if(!name||!ipcbus_value_as_bool(listed,&directory)){errno=EPROTO;saved=EPROTO;break;}
		if(confmgr_join_path(path,sizeof(path),parent->path,name)<0){saved=errno;break;}
		if(!(node=node_new(name,path,directory?CONFMGR_DIRECTORY:CONFMGR_INVALID,
			parent->depth+(parent==model->root?0U:1U)))){
			saved=errno;break;
		}
		if(directory){
			int r=load_directory(model,bus,node);
			if(r<0)node->unavailable=true;
			errno=saved;
		}else{
			ipcbus_value*value=NULL;
			if(conf_get(bus,confmgr_model_namespace(model),path,&value)<0)node->unavailable=true;
			else{
				node->value=value;
				node->kind=value_kind(node->value);
			}
		}
		if(node_add(parent,node)<0){node_free(node);saved=errno;break;}
	}
	ipcbus_value_free(list);
	if(saved){errno=saved;return -1;}
	return 0;
}

static void load_secrets(confmgr_model*model,int bus,int*error){
	ipcbus_value*list=NULL;
	int saved=0;
	*error=0;
	if(conf_secret_list(bus,"/",&list)<0){
		*error=errno?:EIO;
		return;
	}
	for(size_t i=0;i<ipcbus_value_count(list);i++){
		const char*path=ipcbus_value_key_at(list,i);
		confmgr_node*node=NULL;
		if(!path)continue;
		if(add_path(model,path,&node)<0||!node){saved=errno;break;}
		ipcbus_value_free(node->value);node->value=NULL;
		node->kind=CONFMGR_SECRET;node->secret=true;node->unavailable=false;
	}
	ipcbus_value_free(list);
	if(saved)*error=saved;
}

static bool contains(const char*text,const char*needle){
	size_t length;
	if(!needle||!needle[0])return true;
	if(!text)return false;
	length=strlen(needle);
	for(;*text;text++)if(!strncasecmp(text,needle,length))return true;
	return false;
}

static bool node_matches(const confmgr_node*node,const char*search){
	char text[192];
	if(!search[0])return true;
	if(contains(node->name,search)||contains(node->path,search)||
		contains(confmgr_kind_name(node->kind),search))return true;
	return confmgr_node_text(node,text,sizeof(text))==0&&contains(text,search);
}

static bool mark_matches(confmgr_node*node,const char*search){
	node->search_match=!search[0]||node_matches(node,search);
	node->search_subtree=node->search_match;
	for(size_t i=0;i<node->count;i++)
		if(mark_matches(node->children[i],search))node->search_subtree=true;
	return node->search_subtree;
}

static int row_add(confmgr_model*model,confmgr_node*node){
	if(reserve((void**)&model->rows,&model->row_capacity,model->row_count+1U,
		sizeof(*model->rows))<0)return -1;
	model->rows[model->row_count++]=node;
	return 0;
}

static int flatten(confmgr_model*model,confmgr_node*node,bool searching){
	if(searching&&!node->search_subtree)return 0;
	if(row_add(model,node)<0)return -1;
	if(node->kind==CONFMGR_DIRECTORY&&(node->expanded||searching))
		for(size_t i=0;i<node->count;i++)
			if(flatten(model,node->children[i],searching)<0)return -1;
	return 0;
}

static int rebuild_rows(confmgr_model*model){
	bool searching=model->search[0]!=0;
	model->row_count=0;
	if(!model->root)return 0;
	if(searching)
		for(size_t i=0;i<model->root->count;i++)
			(void)mark_matches(model->root->children[i],model->search);
	for(size_t i=0;i<model->root->count;i++)
		if(flatten(model,model->root->children[i],searching)<0)return -1;
	return 0;
}

int confmgr_model_load(confmgr_model*model,int bus){
	confmgr_node*root;
	confmgr_node*previous;
	int previous_secret_error,secret_error=0;
	int saved;
	if(!model||bus<0){errno=EINVAL;return -1;}
	previous=model->root;
	previous_secret_error=model->secret_error;
	if(!(root=node_new("","/",CONFMGR_DIRECTORY,0)))return -1;
	model->row_count=0;
	model->root=root;
	if(confmgr_model_expand(model,"/",true)<0)goto fail;
	if(load_directory(model,bus,root)<0)goto fail;
	load_secrets(model,bus,&secret_error);
	node_sort(root);apply_expanded(model,root);
	if(rebuild_rows(model)<0)goto fail;
	model->secret_error=secret_error;
	node_free(previous);
	return 0;
fail:
	saved=errno;node_free(model->root);model->root=previous;model->row_count=0;
	model->secret_error=previous_secret_error;
	(void)rebuild_rows(model);
	errno=saved;return -1;
}

int confmgr_model_search(confmgr_model*model,const char*text){
	size_t length;
	if(!model||!text){errno=EINVAL;return -1;}
	length=strlen(text);
	if(length>=sizeof(model->search)){errno=ENAMETOOLONG;return -1;}
	memcpy(model->search,text,length+1U);
	return rebuild_rows(model);
}

static int remember_expansion(confmgr_model*model,const char*path,bool expand){
	size_t index;
	for(index=0;index<model->expanded_count;index++)
		if(!strcmp(model->expanded[index],path))break;
	if(expand){
		char*copy;
		if(index<model->expanded_count)return 0;
		if(reserve((void**)&model->expanded,&model->expanded_capacity,
			model->expanded_count+1U,sizeof(*model->expanded))<0)return -1;
		if(!(copy=strdup(path)))return -1;
		model->expanded[model->expanded_count++]=copy;
	}else if(index<model->expanded_count){
		free(model->expanded[index]);
		memmove(model->expanded+index,model->expanded+index+1U,
			(model->expanded_count-index-1U)*sizeof(*model->expanded));
		model->expanded_count--;
	}
	return 0;
}

int confmgr_model_expand(confmgr_model*model,const char*path,bool expand){
	confmgr_node*node;
	if(!model||!path){errno=EINVAL;return -1;}
	if(remember_expansion(model,path,expand)<0)return -1;
	node=confmgr_model_node(model,path);
	if(node)node->expanded=expand;
	return rebuild_rows(model);
}

confmgr_node*confmgr_model_node(confmgr_model*model,const char*path){
	const char*part;
	confmgr_node*node;
	if(!model||!model->root||!path||path[0]!='/'){errno=EINVAL;return NULL;}
	if(!path[1])return model->root;
	node=model->root;part=path+1;
	while(*part&&node){
		const char*end=strchr(part,'/');
		size_t length=end?(size_t)(end-part):strlen(part);
		size_t index;
		for(index=0;index<node->count;index++){
			const char*name=node->children[index]->name;
			if(strlen(name)==length&&!memcmp(name,part,length))break;
		}
		node=index<node->count?node->children[index]:NULL;
		part=end?end+1:part+length;
	}
	if(!node)errno=ENOENT;
	return node;
}

confmgr_node*confmgr_model_parent(confmgr_model*model,const char*path){
	char parent[CONF_PATH_MAX];
	if(confmgr_parent_path(parent,sizeof(parent),path)<0)return NULL;
	return confmgr_model_node(model,parent);
}

int confmgr_node_text(const confmgr_node*node,char*buffer,size_t size){
	int written=-1;
	if(!node||!buffer||!size){errno=EINVAL;return -1;}
	switch(node->kind){
	case CONFMGR_DIRECTORY:written=snprintf(buffer,size,"%zu",node->count);break;
	case CONFMGR_BOOL:{
		bool value;
		if(ipcbus_value_as_bool(node->value,&value))
			written=snprintf(buffer,size,"%s",value?"true":"false");
		break;
	}
	case CONFMGR_INTEGER:{
		int64_t value;
		if(ipcbus_value_as_int(node->value,&value))written=snprintf(buffer,size,"%lld",(long long)value);
		break;
	}
	case CONFMGR_NUMBER:{
		double value;
		if(ipcbus_value_as_number(node->value,&value))written=snprintf(buffer,size,"%.17g",value);
		break;
	}
	case CONFMGR_STRING:{
		size_t length;
		const char*value=ipcbus_value_as_string(node->value,&length);
		if(length>=size)length=size-1U;
		if(value)written=snprintf(buffer,size,"%.*s",(int)length,value);
		break;
	}
	case CONFMGR_LIST:written=snprintf(buffer,size,"[%zu]",ipcbus_value_count(node->value));break;
	case CONFMGR_MAP:written=snprintf(buffer,size,"{%zu}",ipcbus_value_count(node->value));break;
	case CONFMGR_NULL:written=snprintf(buffer,size,"null");break;
	case CONFMGR_BLOB:{
		size_t length;
		if(ipcbus_value_as_blob(node->value,&length))written=snprintf(buffer,size,"%zu B",length);
		break;
	}
	case CONFMGR_SECRET:
		written=snprintf(buffer,size,
			"\342\200\242\342\200\242\342\200\242\342\200\242\342\200\242\342\200\242");
		break;
	case CONFMGR_INVALID:written=snprintf(buffer,size,"-");break;
	default:break;
	}
	if(written<0){errno=EINVAL;return -1;}
	if((size_t)written>=size)return (int)size-1;
	return written;
}

const char*confmgr_kind_name(confmgr_kind kind){
	switch(kind){
	case CONFMGR_DIRECTORY:return "Directory";
	case CONFMGR_BOOL:return "Boolean";
	case CONFMGR_INTEGER:return "Integer";
	case CONFMGR_NUMBER:return "Number";
	case CONFMGR_STRING:return "String";
	case CONFMGR_LIST:return "List";
	case CONFMGR_MAP:return "Map";
	case CONFMGR_NULL:return "Null";
	case CONFMGR_BLOB:return "Blob";
	case CONFMGR_SECRET:return "Secret";
	default:return "Unavailable";
	}
}

bool confmgr_kind_editable(confmgr_kind kind){
	return kind==CONFMGR_BOOL||kind==CONFMGR_INTEGER||kind==CONFMGR_NUMBER||
		kind==CONFMGR_STRING||kind==CONFMGR_LIST;
}

bool confmgr_node_editable(const confmgr_node*node){
	return node&&!node->secret&&!node->unavailable&&confmgr_kind_editable(node->kind);
}

bool confmgr_name_valid(const char*name){
	size_t length;
	if(!name||!name[0]||(length=strlen(name))>=CONF_PATH_MAX)return false;
	if(!strcmp(name,".")||!strcmp(name,".."))return false;
	for(size_t i=0;i<length;i++){
		char c=name[i];
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'))
			return false;
	}
	return true;
}

int confmgr_join_path(char*path,size_t size,const char*parent,const char*name){
	int length;
	if(!path||!size||!parent||!parent[0]||parent[0]!='/'||!name||!name[0]||strchr(name,'/'))
		{errno=EINVAL;return -1;}
	if(!strcmp(parent,"/"))length=snprintf(path,size,"/%s",name);
	else length=snprintf(path,size,"%s/%s",parent,name);
	if(length<0||(size_t)length>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int confmgr_parent_path(char*path,size_t size,const char*child){
	const char*slash;
	size_t length;
	if(!path||!size||!child||child[0]!='/'||!child[1]){errno=EINVAL;return -1;}
	slash=strrchr(child,'/');
	length=(size_t)(slash-child);
	if(!length)length=1U;
	if(length>=size){errno=ENAMETOOLONG;return -1;}
	if(length==1U)path[0]='/';else memcpy(path,child,length);
	path[length]=0;
	return 0;
}

int confmgr_value_from_text(confmgr_kind kind,const char*text,ipcbus_value**value){
	char*end;
	if(!text||!value){errno=EINVAL;return -1;}
	*value=NULL;
	switch(kind){
	case CONFMGR_BOOL:
		if(!strcmp(text,"true"))*value=ipcbus_value_bool(true);
		else if(!strcmp(text,"false"))*value=ipcbus_value_bool(false);
		else {errno=EINVAL;return -1;}
		break;
	case CONFMGR_INTEGER:{
		int64_t number;
		if(!text[0]||text[0]=='+'||isspace((unsigned char)text[0])){errno=EINVAL;return -1;}
		errno=0;number=strtoll(text,&end,10);
		if(errno||*end){errno=EINVAL;return -1;}
		*value=ipcbus_value_int(number);break;
	}
	case CONFMGR_NUMBER:{
		double number;
		if(!text[0]||text[0]=='+'||isspace((unsigned char)text[0])){errno=EINVAL;return -1;}
		errno=0;number=strtod(text,&end);
		if(errno||*end||!isfinite(number)){errno=EINVAL;return -1;}
		*value=ipcbus_value_number(number);break;
	}
	case CONFMGR_STRING:*value=ipcbus_value_string(text);break;
	default:errno=EOPNOTSUPP;return -1;
	}
	if(!*value)return -1;
	return 0;
}

static int reload(confmgr_model*model,int bus){
	return confmgr_model_load(model,bus);
}

typedef struct confmgr_json{
	char*data;
	size_t length;
	size_t capacity;
}confmgr_json;

static int json_append(confmgr_json*json,const char*text,size_t length){
	size_t needed,capacity;
	char*data;
	if(length>SIZE_MAX-json->length-1U){errno=EOVERFLOW;return -1;}
	needed=json->length+length+1U;
	if(needed>json->capacity){
		capacity=json->capacity?:64U;
		while(capacity<needed){
			if(capacity>SIZE_MAX/2U){capacity=needed;break;}
			capacity*=2U;
		}
		if(!(data=realloc(json->data,capacity)))return -1;
		json->data=data;json->capacity=capacity;
	}
	memcpy(json->data+json->length,text,length);
	json->length+=length;json->data[json->length]=0;
	return 0;
}

static int json_character(confmgr_json*json,char character){
	return json_append(json,&character,1U);
}

static int json_string(confmgr_json*json,const char*text,size_t length){
	static const char hex[]="0123456789abcdef";
	char escaped[6];
	if(json_character(json,'"')<0)return -1;
	for(size_t i=0;i<length;i++){
		unsigned char character=(unsigned char)text[i];
		switch(character){
		case '"':case '\\':
			if(json_character(json,'\\')<0||json_character(json,character)<0)return -1;
			break;
		case '\b':if(json_append(json,"\\b",2)<0)return -1;break;
		case '\f':if(json_append(json,"\\f",2)<0)return -1;break;
		case '\n':if(json_append(json,"\\n",2)<0)return -1;break;
		case '\r':if(json_append(json,"\\r",2)<0)return -1;break;
		case '\t':if(json_append(json,"\\t",2)<0)return -1;break;
		default:
			if(character<0x20U){
				escaped[0]='\\';escaped[1]='u';escaped[2]='0';escaped[3]='0';
				escaped[4]=hex[character>>4];escaped[5]=hex[character&15U];
				if(json_append(json,escaped,sizeof(escaped))<0)return -1;
			}else if(json_character(json,(char)character)<0)return -1;
			break;
		}
	}
	return json_character(json,'"');
}

static int json_value(confmgr_json*json,const ipcbus_value*value,unsigned depth){
	char number[64];
	int written;
	if(depth>=CONFMGR_DEPTH_MAX){errno=E2BIG;return -1;}
	switch(ipcbus_value_type(value)){
	case IPCBUS_TYPE_NULL:return json_append(json,"null",4);
	case IPCBUS_TYPE_BOOL:{
		bool boolean;
		if(!ipcbus_value_as_bool(value,&boolean)){errno=EPROTO;return -1;}
		return boolean?json_append(json,"true",4):json_append(json,"false",5);
	}
	case IPCBUS_TYPE_INTEGER:{
		int64_t integer;
		if(!ipcbus_value_as_int(value,&integer)){errno=EPROTO;return -1;}
		written=snprintf(number,sizeof(number),"%lld",(long long)integer);
		break;
	}
	case IPCBUS_TYPE_NUMBER:{
		double real;
		if(!ipcbus_value_as_number(value,&real)||!isfinite(real)){
			errno=EOPNOTSUPP;return -1;
		}
		written=snprintf(number,sizeof(number),"%.17g",real);
		break;
	}
	case IPCBUS_TYPE_STRING:{
		size_t length;
		const char*text=ipcbus_value_as_string(value,&length);
		if(!text){errno=EPROTO;return -1;}
		return json_string(json,text,length);
	}
	case IPCBUS_TYPE_ARRAY:
		if(json_character(json,'[')<0)return -1;
		for(size_t i=0;i<ipcbus_value_count(value);i++){
			if(i&&json_character(json,',')<0)return -1;
			if(json_value(json,ipcbus_value_at(value,i),depth+1U)<0)return -1;
		}
		return json_character(json,']');
	case IPCBUS_TYPE_MAP:
		if(json_character(json,'{')<0)return -1;
		for(size_t i=0;i<ipcbus_value_count(value);i++){
			const char*key=ipcbus_value_key_at(value,i);
			if(i&&json_character(json,',')<0)return -1;
			if(!key||json_string(json,key,strlen(key))<0||
				json_character(json,':')<0||
				json_value(json,ipcbus_value_get(value,key),depth+1U)<0)return -1;
		}
		return json_character(json,'}');
	default:errno=EOPNOTSUPP;return -1;
	}
	if(written<0||(size_t)written>=sizeof(number)){errno=EOVERFLOW;return -1;}
	return json_append(json,number,(size_t)written);
}

static int json_check_node(const cJSON*json,unsigned depth){
	if(depth>=CONFMGR_DEPTH_MAX){errno=E2BIG;return -1;}
	if(cJSON_IsObject(json)){
		for(const cJSON*value=json->child;value;value=value->next){
			for(const cJSON*other=value->next;other;other=other->next)
				if(value->string&&other->string&&!strcmp(value->string,other->string)){
					errno=EINVAL;return -1;
				}
			if(json_check_node(value,depth+1U)<0)return -1;
		}
	}else if(cJSON_IsArray(json)){
		for(const cJSON*value=json->child;value;value=value->next)
			if(json_check_node(value,depth+1U)<0)return -1;
	}else if(!cJSON_IsString(json)&&!cJSON_IsNumber(json)&&
		!cJSON_IsBool(json)&&!cJSON_IsNull(json)){
		errno=EINVAL;return -1;
	}
	return 0;
}

static int json_preflight(const char*text,confmgr_kind kind){
	const char*end;
	cJSON*json;
	size_t length;
	int r=0,saved;
	if(!text){errno=EINVAL;return -1;}
	length=strlen(text);
	if(!(json=cJSON_ParseWithLengthOpts(text,length,&end,0))){errno=EINVAL;return -1;}
	while(end<text+length&&isspace((unsigned char)*end))end++;
	if(end!=text+length||
		(kind==CONFMGR_LIST&&!cJSON_IsArray(json))||
		(kind==CONFMGR_MAP&&!cJSON_IsObject(json))){
		errno=EINVAL;r=-1;
	}else r=json_check_node(json,0);
	saved=errno;cJSON_Delete(json);errno=saved;
	return r;
}

int confmgr_value_json(const ipcbus_value*value,char**text){
	confmgr_json json={0};
	int r=-1,saved;
	if(!value||!text||ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY){
		errno=EINVAL;return -1;
	}
	*text=NULL;
	if(json_value(&json,value,0)<0)goto done;
	*text=json.data;json.data=NULL;r=0;
done:
	saved=errno;free(json.data);errno=saved;
	return r;
}

int confmgr_model_set_value(confmgr_model*model,int bus,const char*path,
	confmgr_kind kind,const char*text){
	confmgr_node*node;
	ipcbus_value*value=NULL;
	int r;
	if(!model||!path||!text){errno=EINVAL;return -1;}
	node=confmgr_model_node(model,path);
	if(!node){errno=ENOENT;return -1;}
	if(!confmgr_node_editable(node)){errno=node->secret?EACCES:EOPNOTSUPP;return -1;}
	if(kind!=node->kind){errno=EINVAL;return -1;}
	if(kind==CONFMGR_LIST){
		if(json_preflight(text,kind)<0)return -1;
		r=conf_import(bus,confmgr_model_namespace(model),path,"json",text);
	}else{
		if(confmgr_value_from_text(kind,text,&value)<0)return -1;
		r=conf_set(bus,confmgr_model_namespace(model),path,value);ipcbus_value_free(value);
	}
	return r<0?-1:reload(model,bus);
}

static int set_new_value(confmgr_model*model,int bus,const char*path,
	confmgr_kind kind,const char*text){
	ipcbus_value*value=NULL;
	int r;
	if(kind==CONFMGR_LIST){
		if(json_preflight(text,kind)<0)return -1;
		return conf_import(bus,confmgr_model_namespace(model),path,"json",text);
	}
	if(confmgr_value_from_text(kind,text,&value)<0)return -1;
	r=conf_set(bus,confmgr_model_namespace(model),path,value);ipcbus_value_free(value);
	return r;
}

int confmgr_model_add(confmgr_model*model,int bus,const char*parent,
	const char*name,confmgr_kind kind,const char*text){
	char path[CONF_PATH_MAX];
	confmgr_node*node;
	if(!model||!parent||!text){errno=EINVAL;return -1;}
	if(!confmgr_name_valid(name)){errno=EINVAL;return -1;}
	if(confmgr_join_path(path,sizeof(path),parent,name)<0)return -1;
	node=confmgr_model_node(model,parent);
	if(!node){errno=ENOENT;return -1;}
	if(node->kind!=CONFMGR_DIRECTORY||node->secret){errno=ENOTDIR;return -1;}
	if(confmgr_model_node(model,path)){errno=EEXIST;return -1;}
	if(!confmgr_kind_editable(kind)){errno=EOPNOTSUPP;return -1;}
	return set_new_value(model,bus,path,kind,text)<0?-1:reload(model,bus);
}

int confmgr_model_delete(confmgr_model*model,int bus,const char*path){
	confmgr_node*node;
	int r;
	if(!model||!path){errno=EINVAL;return -1;}
	node=confmgr_model_node(model,path);
	if(!node){errno=ENOENT;return -1;}
	if(node->secret){errno=EACCES;return -1;}
	if(!strcmp(path,"/")){errno=EBUSY;return -1;}
	r=conf_delete(bus,confmgr_model_namespace(model),path);
	return r<0?-1:reload(model,bus);
}

int confmgr_model_export(confmgr_model*model,int bus,const char*path,
	const char*format,char**text){
	ipcbus_value*value=NULL;
	confmgr_node*node;
	const char*string;
	size_t length;
	if(!model||!path||!format||!text){errno=EINVAL;return -1;}
	*text=NULL;
	if(strcmp(format,"json")){errno=EINVAL;return -1;}
	node=confmgr_model_node(model,path);
	if(!node){errno=ENOENT;return -1;}
	if(node->secret){errno=EACCES;return -1;}
	if(conf_export(bus,confmgr_model_namespace(model),path,format,&value)<0)return -1;
	string=ipcbus_value_as_string(value,&length);
	if(!string||!(*text=malloc(length+1U))){errno=errno?:EPROTO;ipcbus_value_free(value);return -1;}
	memcpy(*text,string,length);(*text)[length]=0;
	ipcbus_value_free(value);
	return 0;
}

static bool path_secret(confmgr_model*model,const char*path){
	char current[CONF_PATH_MAX],parent[CONF_PATH_MAX];
	size_t length;
	bool secret=false;
	int saved=errno;
	if(!path||path[0]!='/'||!path[1]||(length=strlen(path))>=sizeof(current))goto done;
	memcpy(current,path,length+1U);
	while(strcmp(current,"/")){
		confmgr_node*node=confmgr_model_node(model,current);
		if(node&&node->secret){secret=true;break;}
		if(confmgr_parent_path(parent,sizeof(parent),current)<0)break;
		memcpy(current,parent,strlen(parent)+1U);
	}
done:
	errno=saved;return secret;
}

static int file_path_check(const char*path){
	static const char*const roots[]={"/run","/tmp","/data","/home","/mnt","/media"};
	const char*component,*slash;
	size_t length;
	bool allowed=false;
	if(!path||path[0]!='/'||!path[1]){errno=EINVAL;return -1;}
	if(strlen(path)>=CONFMGR_FILE_PATH_MAX){errno=ENAMETOOLONG;return -1;}
	for(component=path+1;;component=slash+1){
		slash=strchr(component,'/');
		length=slash?(size_t)(slash-component):strlen(component);
		if(!length||(length==1U&&component[0]=='.')||
			(length==2U&&component[0]=='.'&&component[1]=='.')){
			errno=EINVAL;return -1;
		}
		if(length>=CONFMGR_FILE_NAME_MAX){errno=ENAMETOOLONG;return -1;}
		if(!slash)break;
	}
	for(size_t i=0;i<sizeof(roots)/sizeof(roots[0]);i++){
		length=strlen(roots[i]);
		if(!strncmp(path,roots[i],length)&&(path[length]==0||path[length]=='/')){
			allowed=true;break;
		}
	}
	if(!allowed){errno=EACCES;return -1;}
	return 0;
}

bool confmgr_file_path_valid(const char*path){
	return file_path_check(path)==0;
}

static int file_parent_open(const char*file,char*name,size_t size){
	const char*component,*slash;
	int dir=-1,next=-1,saved;
	size_t length;
	if(file_path_check(file)<0)return -1;
	if((dir=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	for(component=file+1;;component=slash+1){
		slash=strchr(component,'/');
		length=slash?(size_t)(slash-component):strlen(component);
		if(length>=size){errno=ENAMETOOLONG;goto fail;}
		memcpy(name,component,length);name[length]=0;
		if(!slash)return dir;
		if((next=openat(dir,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
			goto fail;
		close(dir);dir=next;next=-1;
	}
fail:
	saved=errno;
	if(next>=0)close(next);
	if(dir>=0)close(dir);
	errno=saved;return -1;
}

static int load_file(int fd,char**text,size_t*length){
	char*buffer=NULL;
	size_t used=0,capacity=4096;
	int saved=0;
	struct stat status;
	if(fd<0||!text){errno=EINVAL;return -1;}
	if(fstat(fd,&status)<0)return -1;
	if(!S_ISREG(status.st_mode)){errno=EINVAL;return -1;}
	if(!(buffer=malloc(capacity+1U)))return -1;
	for(;;){
		ssize_t count;
		if(used==capacity){
			char extra;
			if(capacity==CONFMGR_FILE_MAX){
				do count=read(fd,&extra,1);while(count<0&&errno==EINTR);
				if(count<0)saved=errno;
				else if(count)saved=EFBIG;
				else break;
				goto fail;
			}
			size_t next=capacity>CONFMGR_FILE_MAX/2U?CONFMGR_FILE_MAX:capacity*2U;
			char*grown=realloc(buffer,next+1U);
			if(!grown){saved=errno;goto fail;}
			buffer=grown;capacity=next;
		}
		do count=read(fd,buffer+used,capacity-used);while(count<0&&errno==EINTR);
		if(count<0){saved=errno;goto fail;}
		if(!count)break;
		used+=(size_t)count;
	}
	buffer[used]=0;*text=buffer;*length=used;return 0;
fail:
	free(buffer);errno=saved;return -1;
}

static int export_text(confmgr_model*model,int bus,const char*path,char**text,size_t*length){
	char*value=NULL;
	if(path_secret(model,path)){errno=EACCES;return -1;}
	if(confmgr_model_export(model,bus,path,"json",&value)<0)return -1;
	*length=strlen(value);
	if(*length>CONFMGR_FILE_MAX){
		free(value);errno=EFBIG;return -1;
	}
	*text=value;
	return 0;
}

int confmgr_model_save_at(confmgr_model*model,int bus,const char*path,
	int dirfd,const char*name){
	char*text=NULL;
	size_t length;
	int r=-1,saved;
	if(!model||!path||dirfd<0||!name){errno=EINVAL;return -1;}
	if(export_text(model,bus,path,&text,&length)<0)return -1;
	r=gui_file_chooser_save_at(bus,dirfd,name,text,length);
	saved=errno;free(text);errno=saved;
	return r;
}

int confmgr_model_save_file(confmgr_model*model,int bus,const char*path,
	const char*file){
	char*text=NULL;
	size_t length;
	int r=-1,saved;
	if(!model||!path||!file||!file[0]){errno=EINVAL;return -1;}
	if(file_path_check(file)<0)return -1;
	if(export_text(model,bus,path,&text,&length)<0)return -1;
	r=gui_file_chooser_save_path(bus,file,text,length);
	saved=errno;
	free(text);errno=saved;
	return r;
}

int confmgr_model_load_file(confmgr_model*model,int bus,int fd,const char*path){
	char*text=NULL;
	size_t length;
	int r,saved;
	if(!model||!path||!path[0]||path[0]!='/'){errno=EINVAL;return -1;}
	if(path_secret(model,path)){errno=EACCES;return -1;}
	if(load_file(fd,&text,&length)<0)return -1;
	if(strlen(text)!=length){
		free(text);errno=EINVAL;return -1;
	}
	r=confmgr_model_import(model,bus,path,"json",text);
	saved=errno;free(text);errno=saved;
	return r;
}

int confmgr_model_load_path(confmgr_model*model,int bus,const char*file,
	const char*path){
	char name[CONFMGR_FILE_NAME_MAX];
	int dir=-1,fd=-1,r=-1,saved;
	if(!model||!file||!path){errno=EINVAL;return -1;}
	if((dir=file_parent_open(file,name,sizeof(name)))<0)return -1;
	if((fd=openat(dir,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK))<0)goto done;
	r=confmgr_model_load_file(model,bus,fd,path);
done:
	saved=errno;
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	errno=saved;
	return r;
}

int confmgr_model_import(confmgr_model*model,int bus,const char*path,
	const char*format,const char*text){
	ipcbus_value*args=NULL;
	ipcbus_value*reply=NULL;
	int r=-1,saved;
	if(!model||!path||!format||!text){errno=EINVAL;return -1;}
	if(strcmp(format,"json")||json_preflight(text,CONFMGR_MAP)<0){
		if(strcmp(format,"json"))errno=EINVAL;
		return -1;
	}
	if(path_secret(model,path)){errno=EACCES;return -1;}
	if(!(args=ipcbus_value_map()))return -1;
	if(ipcbus_value_set(args,"path",ipcbus_value_string(path))<0||
		ipcbus_value_set(args,"format",ipcbus_value_string(format))<0||
		ipcbus_value_set(args,"data",ipcbus_value_string(text))<0||
		ipcbus_value_set(args,"tree",ipcbus_value_bool(true))<0)goto done;
	if(conf_request(bus,"Import",args,confmgr_model_namespace(model),&reply)<0)goto done;
	r=reload(model,bus);
done:
	saved=errno;ipcbus_value_free(reply);ipcbus_value_free(args);errno=saved;
	return r;
}
