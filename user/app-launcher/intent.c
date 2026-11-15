/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../desktopd/activity-internal.h"
#include<pkgd/manifest.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

struct intent_uri{
	bool present;
	bool hierarchical;
	bool local_file;
	char canonical[GUI_INTENT_URI_MAX];
	char scheme[32];
	char host[128];
	char path[GUI_INTENT_URI_MAX];
	int port;
};

static bool ident_ok(const char*text,size_t maximum){
	size_t length;
	if(!text||!(length=strlen(text))||length>=maximum)return false;
	if(!strcmp(text,".")||!strcmp(text,".."))return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
			c=='.'||c=='_'||c=='-')continue;
		return false;
	}
	return true;
}

static bool scheme_ok(const char*text){
	size_t length;
	if(!text||!(length=strlen(text))||length>=32U)return false;
	if(!((text[0]>='a'&&text[0]<='z')||(text[0]>='A'&&text[0]<='Z')))return false;
	for(size_t i=1;i<length;i++){
		char c=text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
			c=='+'||c=='-'||c=='.')continue;
		return false;
	}
	return true;
}

static bool host_ok(const char*text){
	size_t length=strlen(text);
	if(!length||length>=128U)return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-')continue;
		return false;
	}
	return true;
}

static bool mime_ok(const char*type,bool allow_wild){
	const char*slash,*star;
	size_t length;
	if(!type||!(length=strlen(type))||length>=GUI_INTENT_MIME_MAX)return false;
	slash=strchr(type,'/');
	if(!slash||slash==type||!slash[1]||strchr(slash+1,'/'))return false;
	for(const char*p=type;*p;p++){
		unsigned char c=(unsigned char)*p;
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
			c=='+'||c=='-'||c=='.'||c=='/')continue;
		if(allow_wild&&c=='*')continue;
		return false;
	}
	star=strchr(type,'*');
	if(!star)return true;
	if(!allow_wild)return false;
	if(!strcmp(type,"*/*"))return true;
	return slash[1]=='*'&&!slash[2]&&star==slash+1;
}

static bool path_segments_ok(const char*path){
	const char*cursor=path;
	while(*cursor){
		const char*slash=strchr(cursor,'/');
		size_t length=slash?(size_t)(slash-cursor):strlen(cursor);
		if((length==1&&cursor[0]=='.')||(length==2&&cursor[0]=='.'&&cursor[1]=='.'))return false;
		if(!slash)break;
		cursor=slash+1;
	}
	return true;
}

static bool prefix_boundary(const char*path,const char*prefix){
	size_t length=strlen(prefix);
	if(!length||strncmp(path,prefix,length))return false;
	if(!path[length]||prefix[length-1]=='/')return true;
	return path[length]=='/';
}

static int hex_value(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static int decode_path(const char*in,size_t length,char*out,size_t out_size){
	size_t written=0;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)in[i];
		if(c=='%'){
			int high,low;
			if(i+2>=length)return -1;
			high=hex_value(in[i+1]);low=hex_value(in[i+2]);
			if(high<0||low<0)return -1;
			c=(unsigned char)((high<<4)|low);
			if(!c||c<' '||c=='/'||c=='\\'||c=='%'||c=='?'||c=='#')return -1;
			i+=2;
		}else if(c<' '||c=='\\')return -1;
		if(written+1>=out_size)return -1;
		out[written++]=(char)c;
	}
	out[written]=0;
	return path_segments_ok(out)?0:-1;
}

static void fold_ascii(char*text){
	for(;*text;text++)if(*text>='A'&&*text<='Z')*text=(char)(*text-'A'+'a');
}

static int copy_folded(char*out,size_t size,const char*text){
	if(strlcpy(out,text?text:"",size)>=size)return -1;
	fold_ascii(out);
	return 0;
}

static bool mime_match(const char*filter,const char*intent){
	char left[GUI_INTENT_MIME_MAX],right[GUI_INTENT_MIME_MAX];
	const char*left_slash,*right_slash;
	if(!filter||!filter[0]||!intent||!intent[0])return false;
	if(copy_folded(left,sizeof(left),filter)<0||copy_folded(right,sizeof(right),intent)<0)return false;
	if(!strcmp(left,"*/*"))return true;
	left_slash=strchr(left,'/');right_slash=strchr(right,'/');
	if(!left_slash||!right_slash)return false;
	if((left_slash[1]=='*'&&!left_slash[2])||(right_slash[1]=='*'&&!right_slash[2]))
		return (size_t)(left_slash-left)==(size_t)(right_slash-right)&&
			!strncmp(left,right,(size_t)(left_slash-left));
	return !strcmp(left,right);
}

static int parse_port(const char*begin,const char*end,int*port){
	int value=0;
	if(begin==end)return -1;
	for(const char*p=begin;p<end;p++){
		if(*p<'0'||*p>'9')return -1;
		value=value*10+(*p-'0');
		if(value>65535)return -1;
	}
	if(value<1)return -1;
	*port=value;
	return 0;
}

static int uri_finish(struct intent_uri*uri,const char*query){
	char port_text[8]={0};
	int length;
	if(uri->port&&snprintf(port_text,sizeof(port_text),":%d",uri->port)>=(int)sizeof(port_text))return -1;
	length=snprintf(uri->canonical,sizeof(uri->canonical),"%s://%s%s%s%s%s",
		uri->scheme,uri->host,port_text,uri->path,query?"?":"",query?query:"");
	if(length<0||length>=(int)sizeof(uri->canonical))return -1;
	if(!strcmp(uri->scheme,"file")){
		if(uri->host[0]&&strcasecmp(uri->host,"localhost"))return -1;
		uri->local_file=true;
	}
	if(!strcmp(uri->scheme,"content")&&!uri->hierarchical)return -1;
	return 0;
}

static int query_ok(const char*query){
	char decoded[GUI_INTENT_URI_MAX];
	if(!query||!query[0])return 0;
	if(strstr(query,".."))return -1;
	if(decode_path(query,strlen(query),decoded,sizeof(decoded))<0)return -1;
	return strstr(decoded,"..")?-1:0;
}

static int uri_parse(struct intent_uri*uri,const char*text){
	const char*colon,*rest,*query,*path;
	char raw_path[GUI_INTENT_URI_MAX];
	size_t path_length;
	memset(uri,0,sizeof(*uri));
	if(!text||!text[0])return 0;
	if(strnlen(text,GUI_INTENT_URI_MAX)>=GUI_INTENT_URI_MAX)return -1;
	for(const char*p=text;*p;p++){
		unsigned char c=(unsigned char)*p;
		if(c<' '||c=='\\'||c=='@'||c=='#')return -1;
	}
	if(text[0]=='/'){
		if(decode_path(text,strlen(text),uri->path,sizeof(uri->path))<0)return -1;
		if(strlcpy(uri->scheme,"file",sizeof(uri->scheme))>=sizeof(uri->scheme))return -1;
		uri->present=uri->hierarchical=uri->local_file=true;
		return uri_finish(uri,NULL);
	}
	colon=strchr(text,':');
	if(!colon||colon==text)return -1;
	if((size_t)(colon-text)>=sizeof(uri->scheme))return -1;
	memcpy(uri->scheme,text,(size_t)(colon-text));
	uri->scheme[colon-text]=0;
	fold_ascii(uri->scheme);
	if(!scheme_ok(uri->scheme))return -1;
	rest=colon+1;
	query=strchr(rest,'?');
	if(rest[0]=='/'&&rest[1]=='/'){
		const char*authority=rest+2;
		const char*end=query?query:authority+strlen(authority);
		const char*slash=memchr(authority,'/',(size_t)(end-authority));
		const char*host_end=slash?slash:end;
		const char*port_mark=NULL;
		uri->hierarchical=true;
		for(const char*p=authority;p<host_end;p++)if(*p==':')port_mark=p;
		if(port_mark){
			if((size_t)(port_mark-authority)>=sizeof(uri->host))return -1;
			memcpy(uri->host,authority,(size_t)(port_mark-authority));
			uri->host[port_mark-authority]=0;
			if(parse_port(port_mark+1,host_end,&uri->port)<0)return -1;
		}else{
			if((size_t)(host_end-authority)>=sizeof(uri->host))return -1;
			memcpy(uri->host,authority,(size_t)(host_end-authority));
			uri->host[host_end-authority]=0;
		}
		fold_ascii(uri->host);
		if(uri->host[0]&&!host_ok(uri->host))return -1;
		path=slash?slash:"";
	}else path=rest;
	path_length=query?(size_t)(query-path):strlen(path);
	if(path_length>=sizeof(raw_path))return -1;
	memcpy(raw_path,path,path_length);raw_path[path_length]=0;
	if(decode_path(raw_path,path_length,uri->path,sizeof(uri->path))<0)return -1;
	if(query&&query[1]&&query_ok(query+1)<0)return -1;
	uri->present=true;
	return uri_finish(uri,query&&query[1]?query+1:NULL);
}

static bool grant_specific(const char*grant){
	const char*mark=strstr(grant,"://");
	return mark&&mark[3];
}

static bool grant_matches(const char*grant,const char*uri){
	const char*auth;
	size_t length;
	if(!grant||!uri||!grant_specific(grant))return false;
	length=strlen(grant);
	if(strncmp(uri,grant,length))return false;
	if(!uri[length]||grant[length-1]=='/')return true;
	if(uri[length]=='/'||uri[length]=='?')return true;
	if(uri[length]!=':')return false;
	auth=strstr(grant,"://");
	return auth&&!strchr(auth+3,'/');
}

static bool content_granted(const gui_intent_caller*caller,const struct intent_uri*uri){
	if(!uri->present||strcmp(uri->scheme,"content"))return true;
	for(size_t i=0;i<caller->auth.uri_grant_count;i++)
		if(grant_matches(caller->auth.uri_grants[i],uri->canonical))return true;
	return false;
}

static int extras_valid(const void*data,size_t length){
	const uint8_t*bytes=data;
	size_t offset=0;
	if(!length)return 0;
	if(!data||length>GUI_INTENT_EXTRAS_MAX)return -1;
	while(offset<length){
		uint8_t type;uint16_t item;
		if(length-offset<3U)return -1;
		type=bytes[offset];
		item=(uint16_t)bytes[offset+1]|((uint16_t)bytes[offset+2]<<8);
		offset+=3;
		if(type<1||type>3||length-offset<item)return -1;
		if(type==1&&(!item||bytes[offset+item-1]!=0))return -1;
		if(type==2&&item!=8)return -1;
		if(type==3&&item!=1)return -1;
		offset+=item;
	}
	return 0;
}

static bool component_split(const char*component,char*package,char*id){
	const char*slash=strchr(component,'/');
	size_t package_length;
	if(!component||!component[0]||strnlen(component,GUI_INTENT_COMPONENT_MAX)>=GUI_INTENT_COMPONENT_MAX)return false;
	if(!slash){
		if(!ident_ok(component,GUI_INTENT_ID_MAX))return false;
		if(strlcpy(package,component,GUI_INTENT_ID_MAX)>=GUI_INTENT_ID_MAX)return false;
		if(strlcpy(id,component,GUI_INTENT_ID_MAX)>=GUI_INTENT_ID_MAX)return false;
		return true;
	}
	if(slash==component||!slash[1]||strchr(slash+1,'/'))return false;
	package_length=(size_t)(slash-component);
	if(package_length>=GUI_INTENT_ID_MAX||strlen(slash+1)>=GUI_INTENT_ID_MAX)return false;
	memcpy(package,component,package_length);package[package_length]=0;
	if(strlcpy(id,slash+1,GUI_INTENT_ID_MAX)>=GUI_INTENT_ID_MAX)return false;
	return ident_ok(package,GUI_INTENT_ID_MAX)&&ident_ok(id,GUI_INTENT_ID_MAX);
}

static bool unique_strings(const char table[][GUI_INTENT_ACTION_MAX],size_t count,size_t maximum){
	if(count>maximum)return false;
	for(size_t i=0;i<count;i++){
		if(!ident_ok(table[i],GUI_INTENT_ACTION_MAX))return false;
		for(size_t j=0;j<i;j++)if(!strcmp(table[i],table[j]))return false;
	}
	return true;
}

static bool data_valid(const gui_intent_data*data){
	bool any=false;
	if(data->mime[0]){
		if(!mime_ok(data->mime,true))return false;
		any=true;
	}
	if(data->scheme[0]){
		if(!scheme_ok(data->scheme))return false;
		any=true;
	}
	if(data->host[0]){
		if(!host_ok(data->host))return false;
		any=true;
	}
	if(data->port){
		if(data->port<1||data->port>65535)return false;
		any=true;
	}
	if(data->path_prefix[0]){
		if(data->path_prefix[0]!='/'||strchr(data->path_prefix,'%')||
			!path_segments_ok(data->path_prefix))return false;
		any=true;
	}
	return any;
}

static bool record_valid(const gui_activity_record*record){
	char package[GUI_INTENT_ID_MAX],id[GUI_INTENT_ID_MAX];
	if(!record||!record->generation)return false;
	if(!component_split(record->component,package,id))return false;
	if(strcmp(record->package,package)||strcmp(record->id,id))return false;
	if(record->permission[0]&&!ident_ok(record->permission,GUI_INTENT_PERMISSION_MAX))return false;
	if(record->launch_mode[0]&&strcmp(record->launch_mode,"standard")&&
		strcmp(record->launch_mode,"singleTop")&&strcmp(record->launch_mode,"singleTask"))return false;
	if(record->filter_count>GUI_INTENT_FILTER_MAX)return false;
	for(size_t i=0;i<record->filter_count;i++){
		const gui_intent_filter*filter=&record->filters[i];
		if(!filter->action_count||filter->action_count>GUI_INTENT_ACTION_PER_FILTER||
			filter->category_count>GUI_INTENT_CATEGORY_MAX||filter->data_count>GUI_INTENT_DATA_MAX)return false;
		if(!unique_strings(filter->actions,filter->action_count,GUI_INTENT_ACTION_PER_FILTER))return false;
		if(!unique_strings(filter->categories,filter->category_count,GUI_INTENT_CATEGORY_MAX))return false;
		for(size_t j=0;j<filter->data_count;j++)if(!data_valid(&filter->data[j]))return false;
	}
	return true;
}

static void touch(gui_activity_catalog*catalog){catalog->revision++;}

void gui_activity_catalog_init(gui_activity_catalog*catalog){
	if(!catalog)return;
	memset(catalog,0,sizeof(*catalog));
	catalog->epoch=1;
}

void gui_activity_catalog_clear(gui_activity_catalog*catalog){
	if(!catalog)return;
	free(catalog->items);
	memset(catalog,0,sizeof(*catalog));
}

static gui_activity_record*find_mutable(gui_activity_catalog*catalog,const char*component,
	bool specific_user,uint32_t user,bool include_removed
){
	if(!catalog||!component)return NULL;
	for(size_t i=0;i<catalog->count;i++){
		gui_activity_record*item=&catalog->items[i];
		if(!include_removed&&item->removed)continue;
		if(strcmp(item->component,component))continue;
		if(specific_user&&item->user!=user)continue;
		return item;
	}
	return NULL;
}

const gui_activity_record*gui_activity_catalog_find(const gui_activity_catalog*catalog,const char*component){
	return find_mutable((gui_activity_catalog*)catalog,component,false,0,false);
}

int gui_activity_catalog_add(gui_activity_catalog*catalog,const gui_activity_record*record){
	gui_activity_record*slot;
	size_t capacity;
	if(!catalog||!record_valid(record)){errno=EINVAL;return -1;}
	if((slot=find_mutable(catalog,record->component,true,record->user,true))){
		memcpy(slot,record,sizeof(*slot));
		if(!slot->launch_mode[0])strlcpy(slot->launch_mode,"standard",sizeof(slot->launch_mode));
		slot->removed=false;
		touch(catalog);
		return 0;
	}
	if(catalog->count>=GUI_ACTIVITY_CATALOG_MAX){errno=E2BIG;return -1;}
	capacity=catalog->capacity?catalog->capacity:4U;
	while(capacity<=catalog->count){
		if(capacity>GUI_ACTIVITY_CATALOG_MAX/2U){capacity=GUI_ACTIVITY_CATALOG_MAX;break;}
		capacity*=2U;
	}
	if(catalog->count+1>capacity){errno=E2BIG;return -1;}
	if(capacity!=catalog->capacity){
		gui_activity_record*items=realloc(catalog->items,capacity*sizeof(*items));
		if(!items)return -1;
		catalog->items=items;catalog->capacity=capacity;
	}
	slot=&catalog->items[catalog->count++];
	memcpy(slot,record,sizeof(*slot));
	if(!slot->launch_mode[0])strlcpy(slot->launch_mode,"standard",sizeof(slot->launch_mode));
	slot->removed=false;
	touch(catalog);
	return 0;
}

int gui_activity_catalog_remove(gui_activity_catalog*catalog,const char*component){
	bool found=false;
	if(!catalog||!component){errno=EINVAL;return -1;}
	for(size_t i=0;i<catalog->count;i++){
		if(catalog->items[i].removed||strcmp(catalog->items[i].component,component))continue;
		catalog->items[i].removed=true;
		found=true;
	}
	if(!found){errno=ENOENT;return -1;}
	touch(catalog);
	return 0;
}

int gui_activity_catalog_set_generation(gui_activity_catalog*catalog,const char*component,uint64_t generation){
	bool found=false;
	if(!catalog||!component||!generation){errno=EINVAL;return -1;}
	for(size_t i=0;i<catalog->count;i++){
		if(catalog->items[i].removed||strcmp(catalog->items[i].component,component))continue;
		catalog->items[i].generation=generation;
		found=true;
	}
	if(!found){errno=ENOENT;return -1;}
	touch(catalog);
	return 0;
}

int gui_activity_catalog_set_permission(gui_activity_catalog*catalog,const char*component,const char*permission){
	bool found=false;
	if(!catalog||!component){errno=EINVAL;return -1;}
	if(permission&&permission[0]&&!ident_ok(permission,GUI_INTENT_PERMISSION_MAX)){errno=EINVAL;return -1;}
	for(size_t i=0;i<catalog->count;i++){
		gui_activity_record*slot=&catalog->items[i];
		if(slot->removed||strcmp(slot->component,component))continue;
		if(strlcpy(slot->permission,permission?permission:"",sizeof(slot->permission))>=sizeof(slot->permission)){
			errno=ENAMETOOLONG;return -1;
		}
		found=true;
	}
	if(!found){errno=ENOENT;return -1;}
	touch(catalog);
	return 0;
}

int gui_activity_catalog_set_epoch(gui_activity_catalog*catalog,uint64_t epoch){
	if(!catalog||!epoch){errno=EINVAL;return -1;}
	if(catalog->epoch!=epoch){catalog->epoch=epoch;touch(catalog);}
	return 0;
}

void gui_activity_catalog_summary(const gui_activity_catalog*catalog,uint64_t*epoch,uint64_t*revision,size_t*count){
	size_t active=0;
	if(!catalog)return;
	for(size_t i=0;i<catalog->count;i++)if(!catalog->items[i].removed)active++;
	if(epoch)*epoch=catalog->epoch;
	if(revision)*revision=catalog->revision;
	if(count)*count=active;
}

static bool view_filter(const gui_intent_filter*filter){
	return filter->action_count==1&&!strcmp(filter->actions[0],GUI_INTENT_ACTION_VIEW);
}

static int add_view_mime(gui_intent_filter*filters,size_t*count,const char*mime){
	gui_intent_filter*filter=NULL;
	if(!mime_ok(mime,false)){errno=EINVAL;return -1;}
	if(*count&&view_filter(&filters[*count-1])&&filters[*count-1].data_count<GUI_INTENT_DATA_MAX)
		filter=&filters[*count-1];
	if(!filter){
		if(*count>=GUI_INTENT_FILTER_MAX){errno=E2BIG;return -1;}
		filter=&filters[(*count)++];
		memset(filter,0,sizeof(*filter));
		strlcpy(filter->actions[0],GUI_INTENT_ACTION_VIEW,sizeof(filter->actions[0]));
		filter->action_count=1;
	}
	strlcpy(filter->data[filter->data_count].mime,mime,GUI_INTENT_MIME_MAX);
	filter->data_count++;
	return 0;
}

int gui_activity_catalog_import_entry(gui_activity_catalog*catalog,const gui_app_registry_entry*entry){
	gui_activity_record*record;
	int result=-1;
	if(!catalog||!entry||!ident_ok(entry->id,GUI_INTENT_ID_MAX)||
		(entry->media_type_count&&!entry->media_types)){errno=EINVAL;return -1;}
	if(!(record=calloc(1,sizeof(*record))))return -1;
	if(strlcpy(record->package,entry->id,sizeof(record->package))>=sizeof(record->package)||
		strlcpy(record->id,entry->id,sizeof(record->id))>=sizeof(record->id)||
		strlcpy(record->component,entry->id,sizeof(record->component))>=sizeof(record->component)){
		errno=ENAMETOOLONG;goto done;
	}
	record->exported=true;
	record->user=1;
	record->generation=1;
	strlcpy(record->launch_mode,"standard",sizeof(record->launch_mode));
	strlcpy(record->filters[0].actions[0],GUI_INTENT_ACTION_MAIN,GUI_INTENT_ACTION_MAX);
	strlcpy(record->filters[0].categories[0],GUI_INTENT_CATEGORY_LAUNCHER,GUI_INTENT_ACTION_MAX);
	record->filters[0].action_count=record->filters[0].category_count=1;
	record->filter_count=1;
	for(size_t i=0;i<entry->media_type_count;i++)
		if(add_view_mime(record->filters,&record->filter_count,entry->media_types[i])<0)goto done;
	result=gui_activity_catalog_add(catalog,record);
done:
	free(record);
	return result;
}

size_t gui_intent_encoded_size(const gui_intent*intent){
	size_t total=0;
	if(!intent){errno=EINVAL;return 0;}
	total+=strlen(intent->action)+strlen(intent->type)+strlen(intent->data);
	total+=strlen(intent->package)+strlen(intent->component);
	for(size_t i=0;i<intent->category_count&&i<GUI_INTENT_CATEGORY_MAX;i++)total+=strlen(intent->categories[i]);
	if(intent->extras_len>SIZE_MAX-total){errno=EOVERFLOW;return 0;}
	return total+intent->extras_len;
}

static bool same_package(const gui_intent_caller*caller,const gui_activity_record*activity){
	return caller->auth.package[0]&&!strcmp(caller->auth.package,activity->package);
}

static bool data_matches(const gui_intent_data*alt,const gui_intent*intent,const struct intent_uri*uri){
	if(alt->mime[0]&&!mime_match(alt->mime,intent->type))return false;
	if(alt->scheme[0]&&(!uri->present||strcasecmp(alt->scheme,uri->scheme)))return false;
	if(alt->host[0]&&(!uri->present||strcasecmp(alt->host,uri->host)))return false;
	if(alt->port&&(!uri->present||uri->port!=alt->port))return false;
	if(alt->path_prefix[0]&&(!uri->present||!prefix_boundary(uri->path,alt->path_prefix)))return false;
	return true;
}

static bool filter_matches(const gui_intent_filter*filter,const gui_intent*intent,const struct intent_uri*uri){
	bool action=false;
	for(size_t i=0;i<filter->action_count;i++)if(!strcmp(filter->actions[i],intent->action)){action=true;break;}
	if(!action)return false;
	for(size_t i=0;i<intent->category_count;i++){
		bool found=false;
		for(size_t j=0;j<filter->category_count;j++)
			if(!strcmp(intent->categories[i],filter->categories[j])){found=true;break;}
		if(!found)return false;
	}
	if(!filter->data_count)return !intent->type[0]&&!uri->present;
	if(!intent->type[0]&&!uri->present)return false;
	for(size_t i=0;i<filter->data_count;i++)if(data_matches(&filter->data[i],intent,uri))return true;
	return false;
}

static bool activity_matches(const gui_activity_record*activity,const gui_intent*intent,const struct intent_uri*uri){
	for(size_t i=0;i<activity->filter_count;i++)
		if(filter_matches(&activity->filters[i],intent,uri))return true;
	return false;
}

static int intent_fields_valid(const gui_intent*intent,const gui_intent_caller*caller){
	size_t encoded;
	char package[GUI_INTENT_ID_MAX],id[GUI_INTENT_ID_MAX];
	errno=0;
	encoded=gui_intent_encoded_size(intent);
	if(errno==EOVERFLOW)return -1;
	if(encoded>GUI_INTENT_ENCODED_MAX){errno=E2BIG;return -1;}
	if(!ident_ok(intent->action,GUI_INTENT_ACTION_MAX)){errno=EINVAL;return -1;}
	if(intent->type[0]&&!mime_ok(intent->type,true)){errno=EINVAL;return -1;}
	if(intent->category_count>GUI_INTENT_CATEGORY_MAX){errno=EINVAL;return -1;}
	for(size_t i=0;i<intent->category_count;i++){
		if(!ident_ok(intent->categories[i],GUI_INTENT_ACTION_MAX)){errno=EINVAL;return -1;}
		for(size_t j=0;j<i;j++)if(!strcmp(intent->categories[i],intent->categories[j])){errno=EEXIST;return -1;}
	}
	if(intent->package[0]&&!ident_ok(intent->package,GUI_INTENT_ID_MAX)){errno=EINVAL;return -1;}
	if(intent->component[0]){
		if(!component_split(intent->component,package,id)){errno=EINVAL;return -1;}
		if(intent->package[0]&&strcmp(intent->package,package)){errno=EINVAL;return -1;}
	}
	if(caller->auth.package[0]&&!ident_ok(caller->auth.package,GUI_INTENT_ID_MAX)){errno=EINVAL;return -1;}
	if(intent->extras_len>GUI_INTENT_EXTRAS_MAX){errno=E2BIG;return -1;}
	if((intent->extras_len&&!intent->extras)||extras_valid(intent->extras,intent->extras_len)<0){errno=EINVAL;return -1;}
	return 0;
}

static void candidate_store(gui_intent_candidate*candidate,const gui_activity_record*activity){
	memset(candidate,0,sizeof(*candidate));
	strlcpy(candidate->component,activity->component,sizeof(candidate->component));
	strlcpy(candidate->package,activity->package,sizeof(candidate->package));
	strlcpy(candidate->activity,activity->id,sizeof(candidate->activity));
	strlcpy(candidate->permission,activity->permission,sizeof(candidate->permission));
	strlcpy(candidate->launch_mode,activity->launch_mode,sizeof(candidate->launch_mode));
	candidate->user=activity->user;
	candidate->instance_limit=activity->instance_limit;
	candidate->generation=activity->generation;
}

static bool holds_permission(const gui_intent_caller*caller,const char*permission){
	if(!permission[0])return true;
	for(size_t i=0;i<caller->auth.permission_count;i++)
		if(!strcmp(caller->auth.permissions[i],permission))return true;
	return false;
}

static int authorize(const gui_activity_record*activity,const gui_intent*intent,const gui_intent_caller*caller,
	const struct intent_uri*uri,gui_intent_policy policy,void*opaque,int*reason
){
	if(activity->user!=caller->user){*reason=EPERM;return -1;}
	if(!activity->exported&&!same_package(caller,activity)){*reason=EPERM;return -1;}
	if(!holds_permission(caller,activity->permission)){*reason=EACCES;return -1;}
	if(!same_package(caller,activity)&&(caller->background||!caller->user_interaction)){
		*reason=EPERM;return -1;
	}
	if(uri->local_file&&!same_package(caller,activity)){*reason=EPERM;return -1;}
	if(policy&&policy(opaque,activity,intent,caller)<0){*reason=errno?errno:EPERM;return -1;}
	return 0;
}

static int candidate_order(const void*left,const void*right){
	const gui_intent_candidate*a=left,*b=right;
	return strcmp(a->component,b->component);
}

static int resolve_at(
	const gui_activity_catalog*catalog,const gui_intent_caller*caller,
	const gui_intent*intent,gui_intent_policy policy,void*policy_opaque,
	gui_intent_candidate*candidates,size_t capacity,size_t*count
){
	struct intent_uri*uri;
	const gui_activity_record*explicit=NULL;
	size_t found=0;
	bool file_blocked=false,user_blocked=false;
	if(count)*count=0;
	if(!catalog||!caller||!intent||!count||(capacity&&!candidates)){errno=EINVAL;return -1;}
	if(intent_fields_valid(intent,caller)<0)return -1;
	if(!(uri=calloc(1,sizeof(*uri))))return -1;
	if(uri_parse(uri,intent->data)<0){free(uri);errno=EINVAL;return -1;}
	if(!content_granted(caller,uri)){free(uri);errno=EACCES;return -1;}
	if(caller->catalog_revision&&caller->catalog_revision!=catalog->revision){free(uri);errno=ESTALE;return -1;}
	if(intent->component[0]){
		int reason=0;
		explicit=find_mutable((gui_activity_catalog*)catalog,intent->component,true,caller->user,true);
		if(explicit&&explicit->removed){free(uri);errno=ENOENT;return -1;}
		if(!explicit){
			const gui_activity_record*other=find_mutable((gui_activity_catalog*)catalog,intent->component,false,0,false);
			free(uri);
			errno=other?EPERM:ENOENT;
			return -1;
		}
		if(authorize(explicit,intent,caller,uri,policy,policy_opaque,&reason)<0){
			free(uri);errno=reason;return -1;
		}
		if(!capacity){free(uri);errno=E2BIG;return -1;}
		candidate_store(candidates,explicit);
		*count=1;
		free(uri);
		return 0;
	}
	for(size_t i=0;i<catalog->count;i++){
		const gui_activity_record*activity=&catalog->items[i];
		int reason=0;
		if(activity->removed)continue;
		if(intent->package[0]&&strcmp(intent->package,activity->package))continue;
		if(!activity_matches(activity,intent,uri))continue;
		if(activity->user!=caller->user){user_blocked=true;continue;}
		if(authorize(activity,intent,caller,uri,policy,policy_opaque,&reason)<0){
			if(reason==EPERM&&uri->local_file)file_blocked=true;
			continue;
		}
		if(found<capacity)candidate_store(&candidates[found],activity);
		found++;
	}
	free(uri);
	if(!found&&user_blocked){errno=EPERM;return -1;}
	if(!found&&file_blocked){errno=EPERM;return -1;}
	if(found>capacity){errno=E2BIG;return -1;}
	if(found>1)qsort(candidates,found,sizeof(*candidates),candidate_order);
	*count=found;
	return 0;
}

int gui_intent_resolve(
	const gui_activity_catalog*catalog,const gui_intent_caller*caller,
	const gui_intent*intent,gui_intent_policy policy,void*policy_opaque,
	gui_intent_candidate*candidates,size_t capacity,size_t*count
){
	return resolve_at(catalog,caller,intent,policy,policy_opaque,candidates,capacity,count);
}

int gui_intent_match_for_default(
	const gui_activity_catalog*catalog,uint32_t user,const gui_intent*intent,
	gui_intent_candidate*candidates,size_t capacity,size_t*count
){
	struct intent_uri*uri;
	gui_intent_caller*caller;
	size_t found=0;
	if(count)*count=0;
	if(!catalog||!intent||!count||(capacity&&!candidates)){errno=EINVAL;return -1;}
	if(!(caller=calloc(1,sizeof(*caller))))return -1;
	caller->user=user;
	if(intent_fields_valid(intent,caller)<0){free(caller);return -1;}
	if(!(uri=calloc(1,sizeof(*uri)))){free(caller);return -1;}
	if(uri_parse(uri,intent->data)<0){free(uri);free(caller);errno=EINVAL;return -1;}
	for(size_t i=0;i<catalog->count;i++){
		const gui_activity_record*activity=&catalog->items[i];
		if(activity->removed||activity->user!=user)continue;
		if(intent->package[0]&&strcmp(intent->package,activity->package))continue;
		if(!activity_matches(activity,intent,uri))continue;
		if(found<capacity)candidate_store(&candidates[found],activity);
		found++;
	}
	free(uri);
	free(caller);
	if(found>capacity){errno=E2BIG;return -1;}
	if(found>1)qsort(candidates,found,sizeof(*candidates),candidate_order);
	*count=found;
	return 0;
}

struct json_scan{const char*p,*end;};

static void json_skip(struct json_scan*scan){
	while(scan->p<scan->end){
		char c=*scan->p;
		if(c!=' '&&c!='\t'&&c!='\n'&&c!='\r')break;
		scan->p++;
	}
}

static bool json_take(struct json_scan*scan,char expect){
	json_skip(scan);
	if(scan->p<scan->end&&*scan->p==expect){scan->p++;return true;}
	return false;
}

static int json_string(struct json_scan*scan,char*out,size_t size){
	size_t n=0;
	json_skip(scan);
	if(scan->p>=scan->end||*scan->p!='"'){errno=EINVAL;return -1;}
	scan->p++;
	while(scan->p<scan->end&&*scan->p!='"'){
		unsigned char c=(unsigned char)*scan->p++;
		if(c=='\\'){
			if(scan->p>=scan->end){errno=EINVAL;return -1;}
			c=(unsigned char)*scan->p++;
			if(c!='"'&&c!='\\'&&c!='/'){errno=EINVAL;return -1;}
		}
		if(c<' '||n+1U>=size){errno=c<' '?EINVAL:ENAMETOOLONG;return -1;}
		out[n++]=(char)c;
	}
	if(scan->p>=scan->end||*scan->p!='"'){errno=EINVAL;return -1;}
	scan->p++;
	out[n]=0;
	return 0;
}

static int json_port(struct json_scan*scan,int*port){
	int value=0;
	json_skip(scan);
	if(scan->p>=scan->end||*scan->p<'0'||*scan->p>'9'){errno=EINVAL;return -1;}
	while(scan->p<scan->end&&*scan->p>='0'&&*scan->p<='9'){
		value=value*10+(*scan->p-'0');
		if(value>65535){errno=EINVAL;return -1;}
		scan->p++;
	}
	if(value<1){errno=EINVAL;return -1;}
	*port=value;
	return 0;
}

static int json_string_list(struct json_scan*scan,char table[][GUI_INTENT_ACTION_MAX],size_t*count,size_t maximum){
	*count=0;
	if(!json_take(scan,'[')){errno=EINVAL;return -1;}
	json_skip(scan);
	if(json_take(scan,']'))return 0;
	for(;;){
		if(*count>=maximum){errno=E2BIG;return -1;}
		if(json_string(scan,table[*count],GUI_INTENT_ACTION_MAX)<0)return -1;
		(*count)++;
		if(json_take(scan,','))continue;
		if(json_take(scan,']'))return 0;
		errno=EINVAL;return -1;
	}
}

static int json_data_item(struct json_scan*scan,gui_intent_data*data){
	bool seen_mime=false,seen_scheme=false,seen_host=false,seen_port=false,seen_path=false;
	memset(data,0,sizeof(*data));
	if(!json_take(scan,'{')){errno=EINVAL;return -1;}
	json_skip(scan);
	if(json_take(scan,'}')){errno=EINVAL;return -1;}
	for(;;){
		char key[32];
		if(json_string(scan,key,sizeof(key))<0||!json_take(scan,':')){errno=EINVAL;return -1;}
		if(!strcmp(key,"mime")){
			if(seen_mime||json_string(scan,data->mime,sizeof(data->mime))<0){errno=EINVAL;return -1;}
			seen_mime=true;
		}else if(!strcmp(key,"scheme")){
			if(seen_scheme||json_string(scan,data->scheme,sizeof(data->scheme))<0){errno=EINVAL;return -1;}
			seen_scheme=true;
		}else if(!strcmp(key,"host")){
			if(seen_host||json_string(scan,data->host,sizeof(data->host))<0){errno=EINVAL;return -1;}
			seen_host=true;
		}else if(!strcmp(key,"port")){
			if(seen_port||json_port(scan,&data->port)<0){errno=EINVAL;return -1;}
			seen_port=true;
		}else if(!strcmp(key,"pathPrefix")){
			if(seen_path||json_string(scan,data->path_prefix,sizeof(data->path_prefix))<0){errno=EINVAL;return -1;}
			seen_path=true;
		}else{errno=EINVAL;return -1;}
		if(json_take(scan,','))continue;
		if(json_take(scan,'}'))return data_valid(data)?0:(errno=EINVAL,-1);
		errno=EINVAL;return -1;
	}
}

static int json_data_list(struct json_scan*scan,gui_intent_filter*filter){
	filter->data_count=0;
	if(!json_take(scan,'[')){errno=EINVAL;return -1;}
	json_skip(scan);
	if(json_take(scan,']'))return 0;
	for(;;){
		if(filter->data_count>=GUI_INTENT_DATA_MAX){errno=E2BIG;return -1;}
		if(json_data_item(scan,&filter->data[filter->data_count])<0)return -1;
		filter->data_count++;
		if(json_take(scan,','))continue;
		if(json_take(scan,']'))return 0;
		errno=EINVAL;return -1;
	}
}

static int json_filter(struct json_scan*scan,gui_intent_filter*filter){
	bool seen_actions=false,seen_categories=false,seen_data=false;
	memset(filter,0,sizeof(*filter));
	if(!json_take(scan,'{')){errno=EINVAL;return -1;}
	json_skip(scan);
	if(json_take(scan,'}')){errno=EINVAL;return -1;}
	for(;;){
		char key[32];
		if(json_string(scan,key,sizeof(key))<0||!json_take(scan,':')){errno=EINVAL;return -1;}
		if(!strcmp(key,"actions")){
			if(seen_actions||json_string_list(scan,filter->actions,&filter->action_count,GUI_INTENT_ACTION_PER_FILTER)<0)
				return -1;
			seen_actions=true;
		}else if(!strcmp(key,"categories")){
			if(seen_categories||json_string_list(scan,filter->categories,&filter->category_count,GUI_INTENT_CATEGORY_MAX)<0)
				return -1;
			seen_categories=true;
		}else if(!strcmp(key,"data")){
			if(seen_data||json_data_list(scan,filter)<0)return -1;
			seen_data=true;
		}else{errno=EINVAL;return -1;}
		if(json_take(scan,','))continue;
		if(!json_take(scan,'}')){errno=EINVAL;return -1;}
		if(!seen_actions||!filter->action_count){errno=EINVAL;return -1;}
		return 0;
	}
}

static int filters_from_json(gui_intent_filter*filters,size_t*count,const char*json){
	struct json_scan scan;
	const char*text=json?json:"";
	while(*text==' '||*text=='\t'||*text=='\n'||*text=='\r')text++;
	*count=0;
	if(!*text)return 0;
	scan.p=text;
	scan.end=text+strlen(text);
	if(!json_take(&scan,'[')){errno=EINVAL;return -1;}
	json_skip(&scan);
	if(json_take(&scan,']')){
		json_skip(&scan);
		if(scan.p!=scan.end){errno=EINVAL;return -1;}
		return 0;
	}
	for(;;){
		if(*count>=GUI_INTENT_FILTER_MAX){errno=E2BIG;return -1;}
		if(json_filter(&scan,&filters[*count])<0)return -1;
		(*count)++;
		if(json_take(&scan,','))continue;
		if(!json_take(&scan,']')){errno=EINVAL;return -1;}
		json_skip(&scan);
		if(scan.p!=scan.end){errno=EINVAL;return -1;}
		return 0;
	}
}

static unsigned manifest_instance_limit(const pkgd_manifest*manifest,const pkgd_instance_policy*policy){
	if(!manifest->supports_multiple)return 1U;
	if(!policy||policy->per_app_limit<PKGD_INSTANCE_LIMIT_MIN||policy->per_app_limit>PKGD_INSTANCE_LIMIT_MAX)return 0U;
	return policy->per_app_limit;
}

int gui_activity_catalog_import_manifest(
	gui_activity_catalog*catalog,const struct pkgd_manifest*manifest,
	uint32_t user,uint64_t generation,const struct pkgd_instance_policy*policy
){
	gui_activity_record*built=NULL;
	unsigned limit;
	int result=-1;
	if(!catalog||!manifest||!generation||!ident_ok(manifest->id,GUI_INTENT_ID_MAX)){errno=EINVAL;return -1;}
	if(manifest->activity_count>PKGD_ACTIVITY_MAX){errno=E2BIG;return -1;}
	limit=manifest_instance_limit(manifest,policy);
	if(manifest->supports_multiple&&!limit){errno=EINVAL;return -1;}
	if(manifest->activity_count&&!(built=calloc(manifest->activity_count,sizeof(*built))))return -1;
	for(size_t i=0;i<manifest->activity_count;i++){
		const pkgd_activity*activity=&manifest->activities[i];
		gui_activity_record*record=&built[i];
		if(!ident_ok(activity->id,GUI_INTENT_ID_MAX)){errno=EINVAL;goto done;}
		for(size_t j=0;j<i;j++)if(!strcmp(built[j].id,activity->id)){errno=EEXIST;goto done;}
		if(strlcpy(record->package,manifest->id,sizeof(record->package))>=sizeof(record->package)||
			strlcpy(record->id,activity->id,sizeof(record->id))>=sizeof(record->id)||
			snprintf(record->component,sizeof(record->component),"%s/%s",manifest->id,activity->id)>=(int)sizeof(record->component)){
			errno=ENAMETOOLONG;goto done;
		}
		if(activity->permission[0]&&!ident_ok(activity->permission,GUI_INTENT_PERMISSION_MAX)){errno=EINVAL;goto done;}
		if(activity->permission[0]&&strlcpy(record->permission,activity->permission,sizeof(record->permission))>=sizeof(record->permission)){
			errno=ENAMETOOLONG;goto done;
		}
		if(activity->launch_mode[0]&&strlcpy(record->launch_mode,activity->launch_mode,sizeof(record->launch_mode))>=sizeof(record->launch_mode)){
			errno=ENAMETOOLONG;goto done;
		}
		record->exported=activity->exported;
		record->user=user;
		record->instance_limit=limit;
		record->generation=generation;
		if(filters_from_json(record->filters,&record->filter_count,activity->filters_json)<0)goto done;
		if(!record_valid(record)){errno=EINVAL;goto done;}
	}
	for(size_t i=0;i<manifest->activity_count;i++)
		if(gui_activity_catalog_add(catalog,&built[i])<0)goto done;
	result=0;
done:
	free(built);
	return result;
}
