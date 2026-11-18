#include "boot-item-list.h"
#include "bootmenu-private.h"
#include <conf.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

void boot_item_list_clear(boot_item_list*list){
	if(!list)return;
	free(list->items);
	list->items=NULL;
	list->count=0;
}

static int item_parent(const boot_item_list*list,const char*id){
	for(size_t index=0;index<list->count;index++)
		if(!strcmp(list->items[index].id,id))return (int)index;
	return -1;
}

static int item_hierarchy(const boot_item_list*list){
	for(size_t index=0;index<list->count;index++){
		const boot_item*item=&list->items[index];
		size_t depth=0;
		while(item->parent[0]){
			int parent=item_parent(list,item->parent);
			if(parent<0)return -(errno=ENOENT);
			if(item->persist&&!list->items[parent].persist)return -(errno=EINVAL);
			item=&list->items[parent];
			if(item->mode!=BOOT_ITEM_FOLDER)return -(errno=EINVAL);
			if(++depth>list->count)return -(errno=ELOOP);
		}
	}
	return 0;
}

int boot_item_list_validate(const boot_item_list*list){
	if(!list||list->count>BOOT_ITEM_LIST_MAX)return -(errno=EINVAL);
	for(size_t index=0;index<list->count;index++){
		if(boot_item_validate(&list->items[index])<0)return -errno;
		for(size_t previous=0;previous<index;previous++)
			if(!strcmp(list->items[index].id,list->items[previous].id))return -(errno=EEXIST);
	}
	return item_hierarchy(list);
}

int boot_item_list_validate_update(const boot_item_list*list,const boot_item*item){
	boot_item_list next={0};
	int at,result,error;
	if(!list||boot_item_validate(item)<0)return -(errno=EINVAL);
	at=item_parent(list,item->id);
	if(at<0&&list->count>=BOOT_ITEM_LIST_MAX)return -(errno=E2BIG);
	next.count=list->count+(at<0);
	if(!(next.items=calloc(next.count,sizeof(*next.items))))return -(errno=ENOMEM);
	if(list->count)memcpy(next.items,list->items,list->count*sizeof(*next.items));
	next.items[at<0?list->count:(size_t)at]=*item;
	result=item_hierarchy(&next);
	error=errno;
	boot_item_list_clear(&next);
	if(result<0)errno=error;
	return result;
}

int boot_item_list_validate_delete(const boot_item_list*list,const char*id){
	if(!list||!id||!id[0])return -(errno=EINVAL);
	if(item_parent(list,id)<0)return -(errno=ENOENT);
	for(size_t index=0;index<list->count;index++)
		if(!strcmp(list->items[index].parent,id))return -(errno=EBUSY);
	return 0;
}

int boot_item_list_decode(const ipcbus_value*value,boot_item_list*list){
	boot_item_list parsed={0};
	int error;
	if(!list)return -(errno=EINVAL);
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;goto fail;}
	parsed.count=ipcbus_value_count(value);
	if(parsed.count>BOOT_ITEM_LIST_MAX){errno=E2BIG;goto fail;}
	if(parsed.count&&!(parsed.items=calloc(parsed.count,sizeof(*parsed.items))))goto fail;
	for(size_t index=0;index<parsed.count;index++){
		const char*id=ipcbus_value_key_at(value,index);
		if(!id||boot_item_decode(&parsed.items[index],ipcbus_value_get(value,id))<0||
		   strcmp(parsed.items[index].id,id)){errno=EINVAL;goto fail;}
	}
	if(item_hierarchy(&parsed)<0)goto fail;
	boot_item_list_clear(list);
	*list=parsed;
	return 0;
fail:
	error=errno?:EIO;
	boot_item_list_clear(&parsed);
	return -(errno=error);
}

int boot_item_list_load(int bus,boot_item_list*list){
	ipcbus_value*value=NULL;
	int result,error;
	if(!list)return -(errno=EINVAL);
	if(conf_get(bus,BOOT_ITEM_NAMESPACE,"/boot/configs",&value)<0){
		if(errno!=ENOENT)return -errno;
		boot_item_list_clear(list);
		return 0;
	}
	result=boot_item_list_decode(value,list);
	error=errno;
	ipcbus_value_free(value);
	if(result<0)errno=error;
	return result;
}

int boot_item_manage_list(int bus,boot_item_list*list){
	ipcbus_result reply={.timeout_ms=10000};
	ipcbus_value*value;
	int result,saved;
	if(!list)return -(errno=EINVAL);
	if(ipcbus_call_method(bus,BOOTMGR_BUS_PATH,"ReadItems",NULL,&reply)<0)return -errno;
	if(reply.status<0){saved=-reply.status;ipcbus_result_release(bus,&reply);return -(errno=saved);}
	value=ipcbus_value_from_view(reply.value);
	saved=errno;ipcbus_result_release(bus,&reply);
	if(!value)return -(errno=saved?:EIO);
	result=boot_item_list_decode(value,list);
	saved=errno;ipcbus_value_free(value);
	if(result<0)errno=saved;
	return result;
}
