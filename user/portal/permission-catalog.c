/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<portal-permission.h>
#include<conf.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<unistd.h>

static const char*const session_scopes[]={"once","while-in-use"};
static const char*const location_scopes[]={"once","while-in-use","always"};
static const char*const file_scopes[]={"once"};

static const portal_permission_catalog_entry catalog[]={
	{"camera","camera","session",session_scopes,2},
	{"microphone","microphone","session",session_scopes,2},
	{"location","location","session",location_scopes,3},
	{"location.approximate","location","session",location_scopes,3},
	{"files","files","session",file_scopes,1},
};

_Static_assert(sizeof(catalog)/sizeof(*catalog)<=PORTAL_PERMISSION_CATALOG_MAX,
	"permission catalog exceeds its bound");

size_t portal_permission_catalog_count(void){
	return sizeof(catalog)/sizeof(*catalog);
}

static bool catalog_text_valid(const char*text,size_t length,size_t max,bool dotted){
	if(!text||!length||length>max||memchr(text,0,length))return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if(dotted&&c=='.'){
			if(!i||i+1U==length||text[i-1]=='.')return false;
			continue;
		}
		if((c>='a'&&c<='z')||(c>='0'&&c<='9')||
		   (!dotted&&(c=='-'||c=='_')))continue;
		return false;
	}
	return true;
}

static bool catalog_entry_valid(const portal_permission_catalog_entry*entry){
	if(!entry||!entry->name||!catalog_text_valid(entry->name,strlen(entry->name),PORTAL_PERMISSION_STRING_MAX,true)||
	   !entry->group||!catalog_text_valid(entry->group,strlen(entry->group),PORTAL_PERMISSION_STRING_MAX,true)||
	   !entry->revoke||!catalog_text_valid(entry->revoke,strlen(entry->revoke),PORTAL_PERMISSION_STRING_MAX,true)||
	   !entry->scopes||!entry->scope_count||entry->scope_count>PORTAL_PERMISSION_SCOPE_MAX)
		return false;
	for(size_t i=0;i<entry->scope_count;i++){
		if(!entry->scopes[i]||!catalog_text_valid(entry->scopes[i],strlen(entry->scopes[i]),PORTAL_PERMISSION_STRING_MAX,false))return false;
		for(size_t j=0;j<i;j++)if(!strcmp(entry->scopes[i],entry->scopes[j]))return false;
	}
	return true;
}

static bool catalog_static_valid(void){
	if(!portal_permission_catalog_count()||portal_permission_catalog_count()>PORTAL_PERMISSION_CATALOG_MAX)
		return false;
	for(size_t i=0;i<portal_permission_catalog_count();i++){
		if(!catalog_entry_valid(catalog+i))return false;
		for(size_t j=0;j<i;j++)if(!strcmp(catalog[i].name,catalog[j].name))return false;
	}
	return true;
}

const portal_permission_catalog_entry*portal_permission_catalog_find(const char*name){
	size_t length;
	if(!name||!catalog_static_valid())return NULL;
	length=strlen(name);
	for(size_t i=0;i<portal_permission_catalog_count();i++)
		if(strlen(catalog[i].name)==length&&!memcmp(catalog[i].name,name,length))return catalog+i;
	return NULL;
}

static const portal_permission_catalog_entry*catalog_find_counted(const char*name,size_t length){
	if(!name||!catalog_static_valid()||!catalog_text_valid(name,length,PORTAL_PERMISSION_STRING_MAX,true))return NULL;
	for(size_t i=0;i<portal_permission_catalog_count();i++)
		if(strlen(catalog[i].name)==length&&!memcmp(catalog[i].name,name,length))return catalog+i;
	return NULL;
}

static bool catalog_text_equal(const char*text,size_t length,const char*expected){
	size_t expected_length;
	if(!text||!expected)return false;
	expected_length=strlen(expected);
	return length==expected_length&&!memcmp(text,expected,length);
}

int portal_permission_catalog_write(ipcbus_writer*w){
	if(!w){errno=EINVAL;return -1;}
	if(!catalog_static_valid()){errno=EINVAL;return -1;}
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<portal_permission_catalog_count();i++){
		const portal_permission_catalog_entry*entry=catalog+i;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"name");ipcbus_write_string(w,entry->name);
		ipcbus_write_key(w,"group");ipcbus_write_string(w,entry->group);
		ipcbus_write_key(w,"revoke");ipcbus_write_string(w,entry->revoke);
		ipcbus_write_key(w,"scopes");ipcbus_write_array_begin(w);
		for(size_t j=0;j<entry->scope_count;j++)ipcbus_write_string(w,entry->scopes[j]);
		ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error?-1:0;
}

bool portal_permission_catalog_validate(const ipcbus_value*value){
	ipcbus_writer writer;
	uint8_t*encoded=malloc(PORTAL_PERMISSION_CATALOG_BYTES_MAX);
	if(!encoded)return false;
	ipcbus_writer_init(&writer,encoded,PORTAL_PERMISSION_CATALOG_BYTES_MAX);
	if(!value||!catalog_static_valid()||ipcbus_value_write(value,&writer)<0){
		ipcbus_writer_fini(&writer);free(encoded);return false;
	}
	ipcbus_writer_fini(&writer);free(encoded);
	if(!value||ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY||
	   ipcbus_value_count(value)!=portal_permission_catalog_count()||
	   ipcbus_value_count(value)>PORTAL_PERMISSION_CATALOG_MAX)
		return false;
	for(size_t i=0;i<ipcbus_value_count(value);i++){
		const ipcbus_value*item=ipcbus_value_at(value,i);
		const ipcbus_value*scopes;
		const char*name,*group,*revoke;
		size_t name_length,group_length,revoke_length,scope_length,scope_count;
		const portal_permission_catalog_entry*entry;
		if(!item||ipcbus_value_type(item)!=IPCBUS_TYPE_MAP||ipcbus_value_count(item)!=4||
		   !(name=ipcbus_value_as_string(ipcbus_value_get(item,"name"),&name_length))||
		   !(entry=catalog_find_counted(name,name_length))||
		   !(group=ipcbus_value_as_string(ipcbus_value_get(item,"group"),&group_length))||
		   !catalog_text_valid(group,group_length,PORTAL_PERMISSION_STRING_MAX,true)||
		   !catalog_text_equal(group,group_length,entry->group)||
		   !(revoke=ipcbus_value_as_string(ipcbus_value_get(item,"revoke"),&revoke_length))||
		   !catalog_text_valid(revoke,revoke_length,PORTAL_PERMISSION_STRING_MAX,true)||
		   !catalog_text_equal(revoke,revoke_length,entry->revoke)||
		   !(scopes=ipcbus_value_get(item,"scopes"))||
		   ipcbus_value_type(scopes)!=IPCBUS_TYPE_ARRAY||
		   (scope_count=ipcbus_value_count(scopes))!=entry->scope_count||
		   scope_count>PORTAL_PERMISSION_SCOPE_MAX)return false;
		for(size_t j=0;j<scope_count;j++){
			const char*scope=ipcbus_value_as_string(ipcbus_value_at(scopes,j),&scope_length);
			if(!scope||!catalog_text_valid(scope,scope_length,PORTAL_PERMISSION_STRING_MAX,false)||
			   !catalog_text_equal(scope,scope_length,entry->scopes[j]))return false;
		}
		for(size_t j=0;j<i;j++){
			const ipcbus_value*previous=ipcbus_value_at(value,j);
			size_t previous_length;
			const char*previous_name=ipcbus_value_as_string(ipcbus_value_get(previous,"name"),&previous_length);
			if(previous_name&&previous_length==name_length&&!memcmp(name,previous_name,name_length))return false;
		}
	}
	return true;
}

int portal_permission_catalog_publish(int bus){
	ipcbus_writer writer;
	int property;
	if(bus<0){errno=EINVAL;return -1;}
	if(ipcbus_set_policy(bus,PORTAL_PERMISSION_PATH,0,-1)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	if(portal_permission_catalog_write(&writer)<0){
		int saved=writer.error?:ENOMEM;ipcbus_writer_fini(&writer);errno=saved;return -1;
	}
	property=ipcbus_create_property_writer(bus,PORTAL_PERMISSION_PATH,"Catalog",
		IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	int saved=errno;
	ipcbus_writer_fini(&writer);
	if(property<0){errno=saved;return -1;}
	if(ipcbus_chown(property,0,0)<0||ipcbus_chmod(property,0444)<0){
		saved=errno;close(property);errno=saved;return -1;
	}
	return property;
}

bool portal_permission_policy_valid(const ipcbus_value*info){
	int64_t owner,mode;
	ipcbus_value*parents;
	if(!info||ipcbus_value_type(info)!=IPCBUS_TYPE_MAP||
		!ipcbus_value_as_int(ipcbus_value_get(info,"owner"),&owner)||owner!=0||
		!ipcbus_value_as_int(ipcbus_value_get(info,"mode"),&mode)||mode!=0700||
		!(parents=ipcbus_value_get(info,"parents"))||
		ipcbus_value_type(parents)!=IPCBUS_TYPE_ARRAY||ipcbus_value_count(parents))return false;
	return true;
}

int portal_permission_namespace_ensure(int bus){
	ipcbus_value*info=NULL;
	int saved;
	if(conf_namespace_create(bus,PORTAL_PERMISSION_NAMESPACE,0,0,0700,
		CONF_NAMESPACE_DEFAULT_QUOTA,NULL,0,false)<0&&errno!=EEXIST)return -1;
	if(conf_namespace_info(bus,PORTAL_PERMISSION_NAMESPACE,&info)<0)return -1;
	if(!portal_permission_policy_valid(info)){saved=EACCES;ipcbus_value_free(info);errno=saved;return -1;}
	ipcbus_value_free(info);
	return 0;
}
