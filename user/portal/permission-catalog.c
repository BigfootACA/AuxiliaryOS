/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<portal-permission.h>
#include<conf.h>
#include<errno.h>
#include<string.h>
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

const portal_permission_catalog_entry*portal_permission_catalog_find(const char*name){
	if(!name)return NULL;
	for(size_t i=0;i<portal_permission_catalog_count();i++)
		if(!strcmp(catalog[i].name,name))return catalog+i;
	return NULL;
}

int portal_permission_catalog_write(ipcbus_writer*w){
	if(!w){errno=EINVAL;return -1;}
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
