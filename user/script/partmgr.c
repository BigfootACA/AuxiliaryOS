/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <gpt.h>
#include <ipcbus-value.h>
#include "../libpartmgr/manager.h"
#include "script.h"

#define PARTMGR_SCRIPT_MAGIC UINT64_C(0x706172746d677231)

typedef struct partmgr_script_object {
	uint64_t magic;
	struct partmgr_manager *manager;
} partmgr_script_object;

static int number(const ipcbus_value *value,uint64_t *out){
	int64_t number;
	if(!value||!ipcbus_value_as_int(value,&number)||number<0||
		(uint64_t)number>UINT64_MAX){errno=EINVAL;return -1;}
	*out=(uint64_t)number;
	return 0;
}

static int guid(const ipcbus_value *value,uint8_t out[16]){
	const char *text;
	size_t length;
	char copy[INSTALL_PARTITION_GUID_TEXT_SIZE+2U];
	text=ipcbus_value_as_string(value,&length);
	if(!text||length>=sizeof(copy)){errno=EINVAL;return -1;}
	memcpy(copy,text,length);copy[length]=0;
	if(!install_protected_partition_guid_parse(copy,out)){errno=EINVAL;return -1;}
	return 0;
}

static int guid_text(const uint8_t guid[16],char *text,size_t size){
	static const unsigned order[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
	static const char hex[]="0123456789abcdef";
	unsigned at=0;
	if(size<37)return EINVAL;
	for(unsigned index=0;index<16;index++){
		if(index==4||index==6||index==8||index==10)text[at++]='-';
		text[at++]=hex[guid[order[index]]>>4];
		text[at++]=hex[guid[order[index]]&15];
	}
	text[at]=0;
	return 0;
}

static partmgr_script_object *get_object(script_value *value){
	partmgr_script_object *object;
	if(!value->object||(object=script_object_native_data(value->object))==NULL||
		object->magic!=PARTMGR_SCRIPT_MAGIC||!object->manager){errno=EINVAL;return NULL;}
	return object;
}

static void object_release(void *data){
	partmgr_script_object *object=data;
	if(object){partmgr_manager_close(object->manager);free(object);}
}

static int map_set_int(ipcbus_value *map,const char *key,uint64_t value){
	return ipcbus_value_set(map,key,ipcbus_value_int((int64_t)value));
}

static int map_set_guid(ipcbus_value *map,const char *key,const uint8_t guid[16]){
	char text[37];
	if(guid_text(guid,text,sizeof(text)))return -1;
	return ipcbus_value_set(map,key,ipcbus_value_string(text));
}

static int status_value(struct partmgr_manager *manager,ipcbus_value **out){
	ipcbus_value *value;
	gpt *table=partmgr_manager_gpt(manager);
	if(!(value=ipcbus_value_map()))return ENOMEM;
	if(ipcbus_value_set(value,"format",ipcbus_value_string(table?"gpt":
		partmgr_manager_mbr(manager)?"mbr":"none"))<0||
		ipcbus_value_set(value,"committed",ipcbus_value_bool(
			partmgr_manager_committed(manager)))<0){
		ipcbus_value_free(value);return ENOMEM;
	}
	if(table){
		unsigned status=0;
		(void)status;
		if(map_set_int(value,"entries",gpt_count(table))<0){ipcbus_value_free(value);return ENOMEM;}
	}
	*out=value;
	return 0;
}

static int partmgr_open(script *script,script_value *args,size_t count,script_value *result){
	const char *device,*block=NULL;
	partmgr_script_object *object;
	struct partmgr_manager *manager=NULL;
	size_t length;
	int error;
	(void)count;
	device=ipcbus_value_as_string(args[0].value,&length);
	if(!device||strlen(device)!=length)return (errno=EINVAL),-1;
	if(args[1].value){
		block=ipcbus_value_as_string(args[1].value,&length);
		if(!block||strlen(block)!=length)return (errno=EINVAL),-1;
	}
	if((error=partmgr_manager_open(device,block,&manager))){errno=error;return -1;}
	if(!(object=calloc(1,sizeof(*object)))){partmgr_manager_close(manager);return -1;}
	object->magic=PARTMGR_SCRIPT_MAGIC;object->manager=manager;
	result->object=script_object_native(script,object,object_release);
	if(!result->object){object_release(object);return -1;}
	return 0;
}

static int partmgr_gpt_load(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);
	uint64_t flags=0;
	unsigned status;
	int error;
	(void)script;
	if(!object)return -1;
	if(count>1&&number(args[1].value,&flags)<0)return -1;
	if(flags>UINT_MAX){errno=EINVAL;return -1;}
	if((error=partmgr_manager_load_gpt(object->manager,(unsigned)flags,&status))){errno=error;return -1;}
	if(!(result->value=ipcbus_value_map()))return -1;
	if(map_set_int(result->value,"status",status)<0||
		map_set_int(result->value,"primary_valid",status&GPT_STATUS_PRIMARY_VALID)<0||
		map_set_int(result->value,"backup_valid",status&GPT_STATUS_BACKUP_VALID)<0||
		map_set_int(result->value,"diverged",status&GPT_STATUS_DIVERGED)<0){
		script_result_discard(result);return -1;
	}
	return 0;
}

static int partmgr_gpt_create(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);
	uint8_t disk_guid[16];
	int error;
	(void)script;(void)count;(void)result;
	if(!object||guid(args[1].value,disk_guid)<0)return -1;
	if((error=partmgr_manager_create_gpt(object->manager,disk_guid))){errno=error;return -1;}
	return 0;
}

static int partmgr_mbr_load(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);
	int error;
	(void)script;(void)count;(void)result;
	if(!object)return -1;
	if((error=partmgr_manager_load_mbr(object->manager,0))){errno=error;return -1;}
	return 0;
}

static int partmgr_gpt_repair(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);
	uint64_t source;
	int error;
	(void)script;(void)count;(void)result;
	if(!object||number(args[1].value,&source)<0||source>GPT_COPY_BACKUP)return -1;
	if((error=partmgr_manager_repair(object->manager,(unsigned)source))){errno=error;return -1;}
	return 0;
}

static int partmgr_list(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);
	gpt *table;
	struct partmgr_mbr *mbr;
	ipcbus_value *list;
	(void)script;(void)count;
	if(!object)return -1;
	if(!(list=ipcbus_value_array()))return -1;
	if((table=partmgr_manager_gpt(object->manager))){
		for(size_t index=0;index<gpt_count(table);index++){
			gpt_entry entry;
			ipcbus_value *item;
			if(gpt_get(table,index,&entry))continue;
			if(!(item=ipcbus_value_map())){script_tree_free(list);return -1;}
			if(map_set_int(item,"index",index)<0||
				map_set_int(item,"first_lba",entry.first_lba)<0||
				map_set_int(item,"last_lba",entry.last_lba)<0||
				map_set_int(item,"attributes",entry.attributes)<0||
				script_tree_set(item,"name",ipcbus_value_string(entry.name))<0||
				map_set_guid(item,"type_guid",entry.type)<0||map_set_guid(item,"unique_guid",entry.guid)<0){
				script_tree_free(item);script_tree_free(list);return -1;
			}
			if(ipcbus_value_append(list,item)<0){script_tree_free(list);return -1;}
		}
	}else if((mbr=partmgr_manager_mbr(object->manager))){
		for(size_t index=0;index<mbr->count;index++){
			struct partmgr_mbr_partition *entry=&mbr->partitions[index];
			ipcbus_value *item=ipcbus_value_map();
			if(!item){script_tree_free(list);return -1;}
			if(map_set_int(item,"index",entry->number)<0||
				map_set_int(item,"start",entry->start)<0||map_set_int(item,"count",entry->count)<0||
				map_set_int(item,"type",entry->type)<0||
				script_tree_set(item,"bootable",ipcbus_value_bool(entry->bootable))<0){
				script_tree_free(item);script_tree_free(list);return -1;
			}
			if(ipcbus_value_append(list,item)<0){script_tree_free(list);return -1;}
		}
	}else{script_tree_free(list);errno=EINVAL;return -1;}
	result->value=list;
	return 0;
}

static int gpt_entry_from_value(const ipcbus_value *value,gpt_entry *entry){
	const ipcbus_value *item;
	const char *name;
	size_t length;
	uint64_t number_value;
	if(!value||ipcbus_value_type(value)!=IPCBUS_TYPE_MAP)return EINVAL;
	memset(entry,0,sizeof(*entry));
	number_value=0;
	item=ipcbus_value_get(value,"first_lba");if(number(item,&entry->first_lba))return EINVAL;
	item=ipcbus_value_get(value,"last_lba");if(number(item,&entry->last_lba))return EINVAL;
	if(guid(ipcbus_value_get(value,"type_guid"),entry->type)||
		guid(ipcbus_value_get(value,"unique_guid"),entry->guid))return EINVAL;
	item=ipcbus_value_get(value,"attributes");
	if(item&&ipcbus_value_type(item)!=IPCBUS_TYPE_NULL&&number(item,&number_value))return EINVAL;
	entry->attributes=number_value;
	name=ipcbus_value_as_string(ipcbus_value_get(value,"name"),&length);
	if(!name||length>=sizeof(entry->name))return EINVAL;
	memcpy(entry->name,name,length);entry->name[length]=0;
	return 0;
}

static int partmgr_gpt_set(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);
	gpt_entry entry;
	uint64_t index;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||number(args[1].value,&index)||
		gpt_entry_from_value(args[2].value,&entry)||index>SIZE_MAX)return (errno=EINVAL),-1;
	if(!partmgr_manager_gpt(object->manager)||gpt_set_entry(partmgr_manager_gpt(object->manager),index,&entry)<0)return -1;
	return 0;
}

enum gpt_edit_field { GPT_EDIT_NAME, GPT_EDIT_TYPE, GPT_EDIT_GUID,
	GPT_EDIT_LAST, GPT_EDIT_FIRST };

static int gpt_edit_value(struct partmgr_manager *manager,uint64_t index,
	const ipcbus_value *value,enum gpt_edit_field field){
	gpt_entry entry;
	const char *text;
	size_t length;
	uint64_t number_value;
	gpt *table=partmgr_manager_gpt(manager);
	if(!table||index>SIZE_MAX)return EINVAL;
	if(gpt_get(table,index,&entry)<0)return errno;
	switch(field){
	case GPT_EDIT_NAME:
		text=ipcbus_value_as_string(value,&length);
		if(!text||length>=sizeof(entry.name))return EINVAL;
		memset(entry.name,0,sizeof(entry.name));
		memcpy(entry.name,text,length);
		break;
	case GPT_EDIT_TYPE:
		if(guid(value,entry.type))return errno;
		break;
	case GPT_EDIT_GUID:
		if(guid(value,entry.guid))return errno;
		break;
	case GPT_EDIT_LAST:
		if(number(value,&number_value))return errno;
		entry.last_lba=number_value;
		break;
	case GPT_EDIT_FIRST:
		if(number(value,&number_value))return errno;
		entry.first_lba=number_value;
		break;
	}
	return gpt_set_entry(table,index,&entry)<0?errno:0;
}

static int partmgr_gpt_new(script *script,script_value *args,size_t count,script_value *result){
	return partmgr_gpt_set(script,args,count,result);
}

static int partmgr_gpt_field(script *script,script_value *args,size_t count,
	script_value *result,enum gpt_edit_field field){
	partmgr_script_object *object=get_object(args);
	uint64_t index;
	int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||number(args[1].value,&index))
		return (errno=EINVAL),-1;
	if((error=gpt_edit_value(object->manager,index,args[2].value,field))){errno=error;return -1;}
	return 0;
}

static int partmgr_gpt_set_name(script *script,script_value *args,size_t count,script_value *result){
	return partmgr_gpt_field(script,args,count,result,GPT_EDIT_NAME);
}

static int partmgr_gpt_set_type(script *script,script_value *args,size_t count,script_value *result){
	return partmgr_gpt_field(script,args,count,result,GPT_EDIT_TYPE);
}

static int partmgr_gpt_set_guid(script *script,script_value *args,size_t count,script_value *result){
	return partmgr_gpt_field(script,args,count,result,GPT_EDIT_GUID);
}

static int partmgr_gpt_resize(script *script,script_value *args,size_t count,script_value *result){
	return partmgr_gpt_field(script,args,count,result,GPT_EDIT_LAST);
}

static int partmgr_gpt_move(script *script,script_value *args,size_t count,script_value *result){
	return partmgr_gpt_field(script,args,count,result,GPT_EDIT_FIRST);
}

static int partmgr_gpt_delete(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);uint64_t index;int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||number(args[1].value,&index)||index>SIZE_MAX)return (errno=EINVAL),-1;
	if(!partmgr_manager_gpt(object->manager)){errno=EINVAL;return -1;}
	error=gpt_delete_entry(partmgr_manager_gpt(object->manager),index);
	if(error)errno=errno?:error;
	return error?-1:0;
}

static int partmgr_gpt_attributes(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);uint64_t index,attributes;int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||number(args[1].value,&index)||
		number(args[2].value,&attributes)||index>SIZE_MAX)return (errno=EINVAL),-1;
	if(!partmgr_manager_gpt(object->manager)){errno=EINVAL;return -1;}
	error=gpt_set_attributes(partmgr_manager_gpt(object->manager),index,attributes);
	if(error)errno=errno?:error;
	return error?-1:0;
}

static int partmgr_gpt_alignment(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);uint64_t alignment;int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||number(args[1].value,&alignment))return (errno=EINVAL),-1;
	if(!partmgr_manager_gpt(object->manager)){errno=EINVAL;return -1;}
	error=gpt_set_alignment(partmgr_manager_gpt(object->manager),alignment);
	if(error)errno=errno?:error;
	return error?-1:0;
}

static int mbr_number(script_value *args,size_t index,uint64_t *value){
	if(number(args[index].value,value)||*value>UINT_MAX){errno=EINVAL;return -1;}
	return 0;
}

static int script_mbr_set(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);uint64_t number_value,start,count_value,type;int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||mbr_number(args,1,&number_value)||
		number(args[2].value,&start)||number(args[3].value,&count_value)||mbr_number(args,4,&type)||type>255)return (errno=EINVAL),-1;
	if(!partmgr_manager_mbr(object->manager)){errno=EINVAL;return -1;}
	error=partmgr_mbr_set(partmgr_manager_mbr(object->manager),number_value,start,count_value,(uint8_t)type);
	if(error)errno=error;
	return error?-1:0;
}

static int script_mbr_delete(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);uint64_t number_value;int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||mbr_number(args,1,&number_value))return (errno=EINVAL),-1;
	if(!partmgr_manager_mbr(object->manager)){errno=EINVAL;return -1;}
	error=partmgr_mbr_delete(partmgr_manager_mbr(object->manager),number_value);
	if(error)errno=error;
	return error?-1:0;
}

static int partmgr_mbr_extended(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);uint64_t number_value,start,count_value,type;int error;
	(void)script;(void)count;(void)result;
	if(!object||partmgr_manager_committed(object->manager)||mbr_number(args,1,&number_value)||
		number(args[2].value,&start)||number(args[3].value,&count_value)||mbr_number(args,4,&type)||type>255)return (errno=EINVAL),-1;
	if(!partmgr_manager_mbr(object->manager)){errno=EINVAL;return -1;}
	error=partmgr_mbr_set_extended(partmgr_manager_mbr(object->manager),number_value,start,count_value,(uint8_t)type);
	if(error)errno=error;
	return error?-1:0;
}

static int partmgr_commit(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);int error;
	(void)script;(void)count;
	if(!object)return -1;
	if((error=partmgr_manager_commit(object->manager))){errno=error;return -1;}
	return status_value(object->manager,&result->value);
}

static int partmgr_rollback(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);int error;
	(void)script;(void)count;(void)result;
	if(!object)return -1;
	if((error=partmgr_manager_rollback(object->manager))){errno=error;return -1;}
	return 0;
}

static int partmgr_rescan(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);int error;
	(void)script;(void)count;(void)result;
	if(!object)return -1;
	if((error=partmgr_manager_rescan(object->manager))){errno=error;return -1;}
	return 0;
}

static int partmgr_status(script *script,script_value *args,size_t count,script_value *result){
	partmgr_script_object *object=get_object(args);int error;
	(void)script;(void)count;
	if(!object)return -1;
	if((error=status_value(object->manager,&result->value)))errno=error;
	return error?-1:0;
}

static const script_api apis[]={
	{"partmgr.open","ss?",'o',partmgr_open},
	{"partmgr.gpt.load","oi?",'v',partmgr_gpt_load},
	{"partmgr.gpt.create","os",'-',partmgr_gpt_create},
	{"partmgr.gpt.repair","oi",'-',partmgr_gpt_repair},
	{"partmgr.gpt.set","oiv",'-',partmgr_gpt_set},
	{"partmgr.gpt.new","oiv",'-',partmgr_gpt_new},
	{"partmgr.gpt.set-name","ois",'-',partmgr_gpt_set_name},
	{"partmgr.gpt.set-type","ois",'-',partmgr_gpt_set_type},
	{"partmgr.gpt.set-guid","ois",'-',partmgr_gpt_set_guid},
	{"partmgr.gpt.resize","oii",'-',partmgr_gpt_resize},
	{"partmgr.gpt.move","oii",'-',partmgr_gpt_move},
	{"partmgr.gpt.delete","oi",'-',partmgr_gpt_delete},
	{"partmgr.gpt.attributes","oii",'-',partmgr_gpt_attributes},
	{"partmgr.gpt.alignment","oi",'-',partmgr_gpt_alignment},
	{"partmgr.mbr.load","o",'-',partmgr_mbr_load},
	{"partmgr.mbr.set","oiiii",'-',script_mbr_set},
	{"partmgr.mbr.delete","oi",'-',script_mbr_delete},
	{"partmgr.mbr.extended","oiiii",'-',partmgr_mbr_extended},
	{"partmgr.list","o",'v',partmgr_list},
	{"partmgr.commit","o",'v',partmgr_commit},
	{"partmgr.rollback","o",'-',partmgr_rollback},
	{"partmgr.rescan","o",'-',partmgr_rescan},
	{"partmgr.status","o",'v',partmgr_status},
};

REGISTER_SCRIPT_API(partmgr_open,apis[0]);
REGISTER_SCRIPT_API(partmgr_gpt_load,apis[1]);
REGISTER_SCRIPT_API(partmgr_gpt_create,apis[2]);
REGISTER_SCRIPT_API(partmgr_gpt_repair,apis[3]);
REGISTER_SCRIPT_API(partmgr_gpt_set,apis[4]);
REGISTER_SCRIPT_API(partmgr_gpt_new,apis[5]);
REGISTER_SCRIPT_API(partmgr_gpt_set_name,apis[6]);
REGISTER_SCRIPT_API(partmgr_gpt_set_type,apis[7]);
REGISTER_SCRIPT_API(partmgr_gpt_set_guid,apis[8]);
REGISTER_SCRIPT_API(partmgr_gpt_resize,apis[9]);
REGISTER_SCRIPT_API(partmgr_gpt_move,apis[10]);
REGISTER_SCRIPT_API(partmgr_gpt_delete,apis[11]);
REGISTER_SCRIPT_API(partmgr_gpt_attributes,apis[12]);
REGISTER_SCRIPT_API(partmgr_gpt_alignment,apis[13]);
REGISTER_SCRIPT_API(partmgr_mbr_load,apis[14]);
REGISTER_SCRIPT_API(partmgr_mbr_set,apis[15]);
REGISTER_SCRIPT_API(partmgr_mbr_delete,apis[16]);
REGISTER_SCRIPT_API(partmgr_mbr_extended,apis[17]);
REGISTER_SCRIPT_API(partmgr_list,apis[18]);
REGISTER_SCRIPT_API(partmgr_commit,apis[19]);
REGISTER_SCRIPT_API(partmgr_rollback,apis[20]);
REGISTER_SCRIPT_API(partmgr_rescan,apis[21]);
REGISTER_SCRIPT_API(partmgr_status,apis[22]);
