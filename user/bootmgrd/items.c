#include "bootmgrd.h"
#include "../bootmenu/boot-item-list.h"
#include <conf.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int item_put(ipcbus_value*map,const char*key,ipcbus_value*value){
	int result;
	if(!value)return -(errno=ENOMEM);
	result=ipcbus_value_set(map,key,value);
	return result?-(errno=result):0;
}

static int item_namespace(int bus){
	ipcbus_value*info=NULL;
	int64_t owner,group,mode;
	bool readonly;
	int result,saved;
	result=conf_namespace_info(bus,BOOT_ITEM_NAMESPACE,&info);
	if(result<0&&errno==ENOENT){
		result=conf_namespace_create(bus,BOOT_ITEM_NAMESPACE,0,0,0700,
			CONF_NAMESPACE_MAX_QUOTA,NULL,0,false);
		if(result<0&&errno!=EEXIST)return -errno;
		result=conf_namespace_info(bus,BOOT_ITEM_NAMESPACE,&info);
	}
	if(result<0)return -errno;
	result=ipcbus_value_as_int(ipcbus_value_get(info,"owner"),&owner)&&owner==0&&
		ipcbus_value_as_int(ipcbus_value_get(info,"group"),&group)&&group==0&&
		ipcbus_value_as_int(ipcbus_value_get(info,"mode"),&mode)&&mode==0700&&
		ipcbus_value_as_bool(ipcbus_value_get(info,"readonly"),&readonly)&&!readonly&&
		ipcbus_value_type(ipcbus_value_get(info,"parents"))==IPCBUS_TYPE_ARRAY&&
		!ipcbus_value_count(ipcbus_value_get(info,"parents"))?0:-1;
	saved=result<0?EACCES:0;
	ipcbus_value_free(info);
	if(saved)return -(errno=saved);
	return 0;
}

static int append_change(ipcbus_value*operations,const char*id,const boot_item*item){
	ipcbus_value*op=ipcbus_value_map();
	char path[CONF_PATH_MAX];
	int length,result;
	if(!op)return -(errno=ENOMEM);
	length=snprintf(path,sizeof(path),"/boot/configs/%s",id);
	if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;goto fail;}
	if(item_put(op,"path",ipcbus_value_string(path))<0)goto fail;
	if(item){
		if(item_put(op,"value",boot_item_encode(item))<0||
		   item_put(op,"tree",ipcbus_value_bool(true))<0||
		   item_put(op,"save",ipcbus_value_bool(item->persist))<0)goto fail;
	}else if(item_put(op,"delete",ipcbus_value_bool(true))<0)goto fail;
	result=ipcbus_value_append(operations,op);
	return result?-(errno=result):0;
fail:
	ipcbus_value_free(op);
	return -errno;
}

int bootmgrd_read_items(int bus,ipcbus_writer*writer){
	ipcbus_value*value=NULL;
	int result,saved;
	if(item_namespace(bus)<0)return -errno;
	if(conf_get(bus,BOOT_ITEM_NAMESPACE,"/boot/configs",&value)<0){
		if(errno!=ENOENT)return -errno;
		if(!(value=ipcbus_value_map()))return -(errno=ENOMEM);
	}
	result=ipcbus_value_write(value,writer);
	saved=result?:writer->error;
	ipcbus_value_free(value);
	return saved?-(errno=saved):0;
}

int bootmgrd_scan_items(int bus,bootmenu_list*entries){
	boot_item_list list={0};
	size_t original;
	int result=-1,saved;
	if(!entries)return -(errno=EINVAL);
	original=entries->count;
	if(item_namespace(bus)<0||boot_item_list_load(bus,&list)<0)goto done;
	for(size_t index=0;index<list.count;index++){
		const boot_item*item=&list.items[index],*parent=item;
		bootmenu_entry*entry;
		bool visible=true;
		for(;;){
			const boot_item*next=NULL;
			if(!parent->enabled||!parent->shown){visible=false;break;}
			if(!parent->parent[0])break;
			for(size_t at=0;at<list.count;at++)
				if(!strcmp(list.items[at].id,parent->parent)){next=&list.items[at];break;}
			if(!next){errno=ENOENT;goto done;}
			parent=next;
		}
		if(!visible)continue;
		if(!(entry=bootmenu_list_add(entries))){
			if(errno==E2BIG)continue;
			goto done;
		}
		if(snprintf(entry->id,sizeof(entry->id),"item:%s",item->id)>=(int)sizeof(entry->id)||
		   (item->parent[0]&&snprintf(entry->parent,sizeof(entry->parent),"item:%s",item->parent)>=(int)sizeof(entry->parent))){
			errno=ENAMETOOLONG;goto done;
		}
		strlcpy(entry->title,item->name,sizeof(entry->title));
		strlcpy(entry->detail,item->description,sizeof(entry->detail));
		strlcpy(entry->icon,item->icon,sizeof(entry->icon));
		strlcpy(entry->backend,"boot-item",sizeof(entry->backend));
		strlcpy(entry->path,item->id,sizeof(entry->path));
		entry->action=item->mode==BOOT_ITEM_FOLDER?BOOTMENU_ACTION_FOLDER:BOOTMENU_ACTION_EFI;
	}
	result=0;
done:
	saved=errno;
	if(result<0)entries->count=original;
	boot_item_list_clear(&list);
	errno=saved;
	return result;
}

int bootmgrd_update_items(int bus,ipcbus_view request){
	ipcbus_value*before=NULL,*value=NULL,*args=NULL,*operations=NULL;
	ipcbus_view old_view=ipcbus_view_get(request,"original"),new_view=ipcbus_view_get(request,"item");
	boot_item_list list={0};
	boot_item*old=NULL,*item=NULL;
	bool exists=true,changed[BOOT_ITEM_LIST_MAX]={0};
	int old_index=-1,result=-1,saved;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request)!=2||
	   !old_view.at||!new_view.at||
	   (ipcbus_view_type(old_view)==IPCBUS_TYPE_NULL&&ipcbus_view_type(new_view)==IPCBUS_TYPE_NULL))
		return -(errno=EINVAL);
	if(item_namespace(bus)<0)return -errno;
	if(ipcbus_view_type(old_view)!=IPCBUS_TYPE_NULL){
		if(!(old=calloc(1,sizeof(*old)))||!(value=ipcbus_value_from_view(old_view)))goto done;
		if(boot_item_decode(old,value)<0)goto done;
		ipcbus_value_free(value);value=NULL;
	}
	if(ipcbus_view_type(new_view)!=IPCBUS_TYPE_NULL){
		if(!(item=calloc(1,sizeof(*item)))||!(value=ipcbus_value_from_view(new_view)))goto done;
		if(boot_item_decode(item,value)<0)goto done;
		ipcbus_value_free(value);value=NULL;
	}
	if(conf_get(bus,BOOT_ITEM_NAMESPACE,"/boot/configs",&before)<0){
		if(errno!=ENOENT)goto done;
		exists=false;
	}else if(boot_item_list_decode(before,&list)<0)goto done;
	for(size_t index=0;index<list.count;index++)
		if(old&&!strcmp(list.items[index].id,old->id))old_index=(int)index;
	if(old&&(old_index<0||memcmp(&list.items[old_index],old,sizeof(*old)))){errno=EAGAIN;goto done;}
	for(size_t index=0;item&&index<list.count;index++)
		if(!strcmp(list.items[index].id,item->id)&&(int)index!=old_index){errno=EEXIST;goto done;}
	if(old&&!item){
		if(boot_item_list_validate_delete(&list,old->id)<0)goto done;
		memmove(&list.items[old_index],&list.items[old_index+1],
			(list.count-(size_t)old_index-1)*sizeof(*list.items));
		list.count--;
	}else if(item){
		if(!old){
			boot_item*grown;
			if(list.count>=BOOT_ITEM_LIST_MAX){errno=E2BIG;goto done;}
			if(!(grown=realloc(list.items,(list.count+1)*sizeof(*grown))))goto done;
			list.items=grown;old_index=(int)list.count++;
		}
		list.items[old_index]=*item;
		changed[old_index]=true;
		if(old&&strcmp(old->id,item->id))
			for(size_t index=0;index<list.count;index++)
				if(!strcmp(list.items[index].parent,old->id)){
					strlcpy(list.items[index].parent,item->id,sizeof(list.items[index].parent));
					changed[index]=true;
				}
	}
	if(boot_item_list_validate(&list)<0)goto done;
	if(!(args=ipcbus_value_map())||!(operations=ipcbus_value_array()))goto done;
	for(size_t index=0;index<list.count;index++)
		if(changed[index]&&append_change(operations,list.items[index].id,&list.items[index])<0)goto done;
	if(old&&(!item||strcmp(old->id,item->id))&&append_change(operations,old->id,NULL)<0)goto done;
	if(item_put(args,"path",ipcbus_value_string("/boot/configs"))<0||
	   item_put(args,"exists",ipcbus_value_bool(exists))<0)goto done;
	if(exists){
		int status=ipcbus_value_set(args,"expected",before);
		before=NULL;
		if(status){errno=status;goto done;}
	}
	{
		int status=ipcbus_value_set(args,"operations",operations);
		operations=NULL;
		if(status){errno=status;goto done;}
	}
	result=conf_request(bus,"Transaction",args,BOOT_ITEM_NAMESPACE,NULL);
	if(!result&&conf_namespace_flush(bus)<0)result=-(errno=ENOTRECOVERABLE);
done:
	saved=errno?:EIO;
	free(old);free(item);boot_item_list_clear(&list);
	ipcbus_value_free(before);ipcbus_value_free(value);ipcbus_value_free(args);ipcbus_value_free(operations);
	if(result<0)return -(errno=saved);
	return 0;
}
