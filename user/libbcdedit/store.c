/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"
#include<ctype.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>

static void bcd_object_uncache(bcd_store*store,bcd_object*object);

static int copy_tree(
	bcd_store*store,hive_node_h source,hive_node_h destination
){
	hive_value_h*values;
	hive_node_h*children;
	if(!(values=hivex_node_values(store->hive,source)))return -1;
	{
		for(size_t i=0;values[i];i++){
			char*name=hivex_value_key(store->hive,values[i]);
			hive_type type;
			size_t length;
			char*data=hivex_value_value(store->hive,values[i],&type,&length);
			int result=name&&data?bcd_set_value(store,destination,name,type,data,length):-1;
			free(name),free(data);
			if(result<0){free(values);return -1;}
		}
		free(values);
	}
	if(!(children=hivex_node_children(store->hive,source)))return -1;
	{
		for(size_t i=0;children[i];i++){
			char*name=hivex_node_name(store->hive,children[i]);
			hive_node_h child=name?hivex_node_add_child(
				store->hive,destination,name
			):0;
			free(name);
			if(!child||copy_tree(store,children[i],child)<0){
				free(children);
				return -1;
			}
			store->dirty=true;
		}
		free(children);
	}
	return 0;
}

bcd_store*bcd_store_open(const char*path,bool write){
	bcd_store*store;
	if(!path||!path[0])return errno=EINVAL,NULL;
	if(!(store=calloc(1,sizeof(*store))))return NULL;
	if(!(store->path=strdup(path)))goto fail;
	if(user_file_stamp(path,store->stamp,sizeof(store->stamp))<0)goto fail;
	if(!(store->hive=hivex_open(path,write?HIVEX_OPEN_WRITE:0)))goto fail;
	store->write=write;
	if(!(store->root=hivex_root(store->hive)))goto fail;
	if(!(store->objects=hivex_node_get_child(
		store->hive,store->root,"Objects"
	)))goto fail;
	return store;
	fail:
	bcd_store_close(store);
	return NULL;
}

void bcd_store_close(bcd_store*store){
	if(!store)return;
	if(store->hive)hivex_close(store->hive);
	while(store->object_list){
		bcd_object*object=store->object_list;
		store->object_list=object->next;
		while(object->element_list){
			bcd_element*element=object->element_list;
			object->element_list=element->next;
			free(element);
		}
		free(object);
	}
	free(store->path),free(store);
}

int bcd_store_commit(bcd_store*store){
	if(!store||!store->write)return -(errno=EACCES);
	if(store->failed)return -(errno=EIO);
	return bcd_replace_file(store);
}

const char*bcd_store_path(bcd_store*store){
	return store?store->path:NULL;
}

bool bcd_store_dirty(bcd_store*store){
	return store&&store->dirty;
}

void bcd_store_test_fail_writes_after(bcd_store*store,unsigned count){
	if(!store)return;
	store->test_fail_after=count,store->test_write_count=0;
}

bcd_object*bcd_object_from_node(bcd_store*store,hive_node_h node){
	char*name;
	bcd_object*object;
	hive_value_h type;
	hive_type value_type;
	unsigned long object_type;
	if(!store||!node)return errno=EINVAL,NULL;
	for(object=store->object_list;object;object=object->next)
		if(object->node==node)return object;
	if(!(name=hivex_node_name(store->hive,node)))return NULL;
	if(strlen(name)!=38||name[0]!='{'||name[37]!='}')goto invalid;
	if(!(object=calloc(1,sizeof(*object)))){free(name);return NULL;}
	strlcpy(object->key,name,sizeof(object->key));
	if(!bcd_guid_parse(name,&object->guid))goto fail;
	free(name),name=NULL;
	object->store=store,object->node=node;
	if(!(object->description=hivex_node_get_child(
		store->hive,node,"Description"
	)))goto fail;
	if(!(object->elements=hivex_node_get_child(
		store->hive,node,"Elements"
	)))goto fail;
	if(!(type=hivex_node_get_value(store->hive,object->description,"Type")))
		goto fail;
	if(hivex_value_type(store->hive,type,&value_type,NULL)<0||
		value_type!=hive_t_REG_DWORD)goto fail;
	object_type=hivex_value_dword(store->hive,type);
	object->type=(uint32_t)object_type;
	object->next=store->object_list,store->object_list=object;
	return object;
	invalid:
	free(name),errno=EINVAL;
	return NULL;
	fail:
	free(name),free(object);
	return NULL;
}

bcd_object**bcd_store_objects(bcd_store*store){
	hive_node_h*children;
	size_t count=0,used=0;
	bcd_object**objects;
	if(!store)return errno=EINVAL,NULL;
	if(!(children=hivex_node_children(store->hive,store->objects)))return NULL;
	while(children[count])count++;
	if(!(objects=calloc(count+1,sizeof(*objects)))){free(children);return NULL;}
	for(size_t i=0;i<count;i++){
		bcd_object*object=bcd_object_from_node(store,children[i]);
		if(!object){free(children),free(objects);return NULL;}
		objects[used++]=object;
	}
	free(children);
	return objects;
}

bool bcd_object_is_app_item(bcd_object*object){
	uint32_t type=bcd_object_type(object);
	return object&&(((type>>20)&0xf)==BCD_CLASS_APPLICATION||
		(type&0xf0000000)==BCD_OBJECT_INHERIT);
}

bcd_object**bcd_store_app_items(bcd_store*store){
	bcd_object**all;
	bcd_object**items;
	size_t used=0;
	if(!(all=bcd_store_objects(store)))return NULL;
	if(!(items=calloc(1,sizeof(*items)))){free(all);return NULL;}
	for(size_t index=0;all[index];index++){
		bcd_object**next;
		if(!bcd_object_is_app_item(all[index]))continue;
		if(!(next=realloc(items,(used+2)*sizeof(*next)))){
			free(items),free(all);
			return NULL;
		}
		items=next,items[used++]=all[index],items[used]=NULL;
	}
	free(all);
	return items;
}

bcd_object*bcd_store_boot_manager(bcd_store*store){
	return bcd_store_object(store,"{bootmgr}");
}

bcd_object*bcd_store_default_object(bcd_store*store){
	bcd_object*bootmgr;
	bcd_element*element;
	bcd_guid guid;
	char text[40];
	if(!store)return errno=EINVAL,NULL;
	if(!(bootmgr=bcd_store_object(store,"{bootmgr}")))return NULL;
	if(!(element=bcd_object_element_by_type(bootmgr,0x23000003)))
		return errno=ENOENT,NULL;
	if(!bcd_element_guid(element,&guid))return errno=EINVAL,NULL;
	bcd_guid_format(&guid,text,sizeof(text));
	return bcd_store_object(store,text);
}

bcd_object*bcd_store_object(bcd_store*store,const char*identifier){
	bcd_guid guid;
	const bcd_guid_entry*entry;
	char key[40];
	if(!store||!identifier)return errno=EINVAL,NULL;
	while(*identifier==' '||*identifier=='\t')identifier++;
	if(!strcasecmp(identifier,"{current}")||!strcasecmp(identifier,"current"))
		return errno=ENOTSUP,NULL;
	if(!strcasecmp(identifier,"{default}")||!strcasecmp(identifier,"default"))
		return bcd_store_default_object(store);
	entry=bcd_guid_find_name(identifier);
	if(entry)guid=entry->guid;
	else if(!bcd_guid_parse(identifier,&guid))return errno=EINVAL,NULL;
	bcd_guid_format(&guid,key,sizeof(key));
	errno=0;
	hive_node_h node=hivex_node_get_child(store->hive,store->objects,key);
	if(!node){if(!errno)errno=ENOENT;return NULL;}
	return bcd_object_from_node(store,node);
}

bcd_object*bcd_store_create_object(
	bcd_store*store,const bcd_guid*guid,uint32_t type,const char*description
){
	bcd_guid generated;
	char key[40];
	hive_node_h node,desc,elements;
	bcd_object*object=NULL;
	bool dirty=store&&store->dirty;
	bool failed=store&&store->failed;
	uint32_t stored=type;
	if(!store||!store->write)return errno=EACCES,NULL;
	if(!type)return errno=EINVAL,NULL;
	if(guid)generated=*guid;
	else if(!bcd_guid_generate(&generated))return NULL;
	bcd_guid_format(&generated,key,sizeof(key));
	if(hivex_node_get_child(store->hive,store->objects,key))
		return errno=EEXIST,NULL;
	if(!(node=hivex_node_add_child(store->hive,store->objects,key))){store->failed=true;return NULL;}
	if(!(desc=hivex_node_add_child(store->hive,node,"Description"))||
		!(elements=hivex_node_add_child(store->hive,node,"Elements"))||
		bcd_set_value(store,desc,"Type",hive_t_REG_DWORD,&stored,4)<0)goto fail;
	store->dirty=true;
	if(!(object=bcd_object_from_node(store,node)))goto fail;
	if(description&&bcd_object_set_description(object,description)<0)goto fail;
	return object;
	fail:
	{
		int saved=errno;
		if(object)bcd_object_uncache(store,object);
		if(hivex_node_delete_child(store->hive,node)<0)store->failed=true;
		else store->failed=failed;
		store->dirty=dirty,errno=saved;
	}
	return NULL;
}

bcd_object*bcd_store_copy_object(
	bcd_store*store,bcd_object*source,const bcd_guid*guid,const char*description
){
	bcd_guid generated;
	char key[40];
	hive_node_h node,desc,elements;
	bcd_object*object=NULL;
	bool dirty=store&&store->dirty;
	bool failed=store&&store->failed;
	if(!store||!source||!store->write)return errno=EACCES,NULL;
	if(source->store!=store)return errno=EINVAL,NULL;
	if(guid)generated=*guid;
	else if(!bcd_guid_generate(&generated))return NULL;
	bcd_guid_format(&generated,key,sizeof(key));
	if(hivex_node_get_child(store->hive,store->objects,key))
		return errno=EEXIST,NULL;
	if(!(node=hivex_node_add_child(store->hive,store->objects,key))){store->failed=true;return NULL;}
	if(!(desc=hivex_node_add_child(store->hive,node,"Description"))||
		!(elements=hivex_node_add_child(store->hive,node,"Elements"))||
		copy_tree(store,source->description,desc)<0||
		copy_tree(store,source->elements,elements)<0)goto fail;
	store->dirty=true;
	if(!(object=bcd_object_from_node(store,node)))goto fail;
	if(description&&bcd_object_set_description(object,description)<0)goto fail;
	return object;
	fail:
	{
		int saved=errno;
		if(object)bcd_object_uncache(store,object);
		if(hivex_node_delete_child(store->hive,node)<0)store->failed=true;
		else store->failed=failed;
		store->dirty=dirty,errno=saved;
	}
	return NULL;
}

static void bcd_object_uncache(bcd_store*store,bcd_object*object){
	bcd_object**link;
	for(link=&store->object_list;*link;link=&(*link)->next)
		if(*link==object){*link=object->next;break;}
	while(object->element_list){
		bcd_element*element=object->element_list;
		object->element_list=element->next;
		free(element);
	}
	free(object);
}

static int remove_references(bcd_store*store,bcd_object*target){
	bcd_object**objects=bcd_store_objects(store);
	int result=-1;
	if(!objects)return -1;
	for(size_t index=0;objects[index];index++){
		bcd_object*object=objects[index];
		bcd_element**elements;
		if(object==target)continue;
		if(!(elements=bcd_object_elements(object)))goto done;
		for(size_t entry=0;elements[entry];entry++){
			bcd_element*element=elements[entry];
			if(element->format==BCD_FORMAT_OBJECT){
				bcd_guid guid;
				if(!bcd_element_guid(element,&guid)){free(elements);goto done;}
				if(bcd_guid_equal(&guid,&target->guid)&&
					bcd_object_delete_element(object,element)<0){free(elements);goto done;}
			}else if(element->format==BCD_FORMAT_OBJECT_LIST){
				char**strings=bcd_element_strings(element);
				size_t used=0,count=0;
				bool changed=false;
				if(!strings){free(elements);goto done;}
				while(strings[count])count++;
				for(size_t part=0;part<count;part++){
					bcd_guid guid;
					if(bcd_guid_parse(strings[part],&guid)&&bcd_guid_equal(&guid,&target->guid))
						free(strings[part]),changed=true;
					else strings[used++]=strings[part];
				}
				strings[used]=NULL;
				int status=changed?bcd_element_set_strings(element,(const char*const*)strings,used):0;
				for(size_t part=0;part<used;part++)free(strings[part]);
				free(strings);
				if(status<0){free(elements);goto done;}
			}
		}
		free(elements);
	}
	result=0;
	done:
	free(objects);
	return result;
}

int bcd_store_delete_object(bcd_store*store,bcd_object*object){
	if(!store||!object||!store->write)return -(errno=EACCES);
	if(object->store!=store||object->node==store->objects)return -(errno=EINVAL);
	if(remove_references(store,object)<0||
		hivex_node_delete_child(store->hive,object->node)<0){
		store->failed=true;
		return -1;
	}
	bcd_object_uncache(store,object);
	store->dirty=true;
	return 0;
}

bcd_object**bcd_object_array_from_strings(
	bcd_store*store,char*const*strings,size_t count
){
	bcd_object**objects=calloc(count+1,sizeof(*objects));
	size_t used=0;
	if(!objects)return NULL;
	for(size_t i=0;i<count;i++){
		bcd_object*object=bcd_store_object(store,strings[i]);
		if(!object&&errno!=ENOENT){
			free(objects);
			return NULL;
		}
		if(object)objects[used++]=object;
	}
	return objects;
}

static bcd_object*bootmgr_object(bcd_store*store){
	return bcd_store_object(store,"{bootmgr}");
}

int bcd_set_object_strings(
	bcd_object*bootmgr,const char*name,bcd_object*const*objects,size_t count
){
	char**strings;
	uint32_t type;
	int result;
	if(!bootmgr||!name)return -(errno=EINVAL);
	if(count&&!objects)return -(errno=EINVAL);
	if(!(strings=calloc(count+1,sizeof(*strings))))return -1;
	for(size_t i=0;i<count;i++){
		char text[40];
		bcd_guid_format(bcd_object_guid(objects[i]),text,sizeof(text));
		if(!(strings[i]=strdup(text))){result=-1;goto done;}
	}
	type=!strcasecmp(name,"BootSequence")?0x24000002:0x24000001;
	result=bcd_object_set_strings(bootmgr,type,(const char*const*)strings,count);
	done:
	for(size_t i=0;i<count;i++)free(strings[i]);
	free(strings);
	return result;
}

bcd_object**bcd_store_display_order(bcd_store*store){
	bcd_object*bootmgr;
	bcd_element*element;
	char**strings;
	size_t count=0;
	bcd_object**objects;
	if(!store)return errno=EINVAL,NULL;
	if(!(bootmgr=bootmgr_object(store)))return NULL;
	if(!(element=bcd_object_element_by_type(bootmgr,0x24000001)))
		return errno=ENOENT,NULL;
	if(!(strings=bcd_element_strings(element)))return NULL;
	while(strings[count])count++;
	objects=bcd_object_array_from_strings(store,(char*const*)strings,count);
	for(size_t i=0;i<count;i++)free(strings[i]);
	free(strings);
	return objects;
}

int bcd_store_set_display_order(
	bcd_store*store,bcd_object*const*objects,size_t count
){
	bcd_object*bootmgr;
	if(!store||!store->write)return -(errno=EACCES);
	if(!(bootmgr=bootmgr_object(store)))return -1;
	return bcd_set_object_strings(bootmgr,"DisplayOrder",objects,count);
}

bcd_object**bcd_store_boot_sequence(bcd_store*store){
	bcd_object*bootmgr;
	bcd_element*element;
	char**strings;
	size_t count=0;
	bcd_object**objects;
	if(!store)return errno=EINVAL,NULL;
	if(!(bootmgr=bootmgr_object(store)))return NULL;
	if(!(element=bcd_object_element_by_type(bootmgr,0x24000002)))
		return errno=ENOENT,NULL;
	if(!(strings=bcd_element_strings(element)))return NULL;
	while(strings[count])count++;
	objects=bcd_object_array_from_strings(store,(char*const*)strings,count);
	for(size_t i=0;i<count;i++)free(strings[i]);
	free(strings);
	return objects;
}

int bcd_store_set_boot_sequence(
	bcd_store*store,bcd_object*const*objects,size_t count
){
	bcd_object*bootmgr;
	if(!store||!store->write)return -(errno=EACCES);
	if(!(bootmgr=bootmgr_object(store)))return -1;
	return bcd_set_object_strings(bootmgr,"BootSequence",objects,count);
}

int bcd_store_set_default(bcd_store*store,bcd_object*object){
	bcd_object*bootmgr;
	char text[40];
	if(!store||!object||!store->write)return -(errno=EACCES);
	if(!(bootmgr=bootmgr_object(store)))return -1;
	bcd_guid_format(bcd_object_guid(object),text,sizeof(text));
	return bcd_object_set_string(bootmgr,0x23000003,text);
}

int bcd_store_timeout(bcd_store*store,uint32_t*value){
	bcd_object*bootmgr;
	bcd_element*element;
	if(!store||!value)return -(errno=EINVAL);
	if(!(bootmgr=bootmgr_object(store)))return -1;
	if(!(element=bcd_object_element_by_type(bootmgr,0x25000004)))
		return -(errno=ENOENT);
	*value=(uint32_t)bcd_element_number(element,0);
	return 0;
}

int bcd_store_set_timeout(bcd_store*store,uint32_t value){
	bcd_object*bootmgr;
	bcd_element*element;
	if(!store||!store->write)return -(errno=EACCES);
	if(!(bootmgr=bootmgr_object(store)))return -1;
	if(!(element=bcd_object_element_by_type(bootmgr,0x25000004))&&
		!(element=bcd_object_create_element(bootmgr,0x25000004)))return -1;
	return bcd_element_set_number(element,value);
}
