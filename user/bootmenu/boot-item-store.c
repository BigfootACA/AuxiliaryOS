#include"boot-item.h"
#include"bootmenu-private.h"
#include<conf.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static int item_path(const char*id,char*path,size_t size){
	size_t length;
	int written;
	if(!id||!(length=strnlen(id,BOOT_ITEM_ID_MAX))||length>=BOOT_ITEM_ID_MAX||
	   !strcmp(id,".")||!strcmp(id,".."))return -(errno=EINVAL);
	for(size_t index=0;index<length;index++){
		char ch=id[index];
		if(!((ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||
		     (ch>='0'&&ch<='9')||ch=='-'||ch=='_'||ch=='.'))return -(errno=EINVAL);
	}
	written=snprintf(path,size,"/boot/configs/%s",id);
	return written<0||(size_t)written>=size?-(errno=ENAMETOOLONG):0;
}

int boot_item_load(int bus,const char*id,boot_item*item){
	ipcbus_value*value=NULL;
	boot_item*parsed;
	char path[CONF_PATH_MAX];
	int result,saved;
	if(!item||item_path(id,path,sizeof(path))<0)return -(errno=EINVAL);
	if(conf_get(bus,BOOT_ITEM_NAMESPACE,path,&value)<0)return -errno;
	if(!(parsed=calloc(1,sizeof(*parsed)))){
		ipcbus_value_free(value);
		return -(errno=ENOMEM);
	}
	result=boot_item_decode(parsed,value);
	if(!result&&strcmp(parsed->id,id))result=-(errno=EINVAL);
	if(!result)*item=*parsed;
	saved=errno;
	free(parsed);
	ipcbus_value_free(value);
	if(result<0)errno=saved;
	return result;
}

int boot_item_save(int bus,const boot_item*item){
	ipcbus_value*args=NULL,*value=NULL;
	char path[CONF_PATH_MAX];
	int error,result;
	if(boot_item_validate(item)<0||item_path(item->id,path,sizeof(path))<0)return -errno;
	if(!(value=boot_item_encode(item)))return -errno;
	if(!(args=ipcbus_value_map()))goto fail;
	result=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!result)result=ipcbus_value_set(args,"tree",ipcbus_value_bool(true));
	if(!result)result=ipcbus_value_set(args,"save",ipcbus_value_bool(item->persist));
	if(result){errno=result;goto fail;}
	result=ipcbus_value_set(args,"value",value);
	value=NULL;
	if(result){errno=result;goto fail;}
	result=conf_request(bus,"Set",args,BOOT_ITEM_NAMESPACE,NULL);
	error=errno;
	ipcbus_value_free(args);
	if(result<0)return -(errno=error?:EIO);
	return 0;
fail:
	error=errno?:ENOMEM;
	ipcbus_value_free(args);
	ipcbus_value_free(value);
	return -(errno=error);
}

int boot_item_delete(int bus,const char*id){
	char path[CONF_PATH_MAX];
	if(item_path(id,path,sizeof(path))<0)return -errno;
	return conf_delete(bus,BOOT_ITEM_NAMESPACE,path)<0?-errno:0;
}

int boot_item_manage(int bus,const boot_item*original,const boot_item*item){
	ipcbus_value*args=NULL,*value;
	ipcbus_result reply={.timeout_ms=10000};
	int result,saved;
	if(!original&&!item)return -(errno=EINVAL);
	if(!(args=ipcbus_value_map()))return -(errno=ENOMEM);
	value=original?boot_item_encode(original):ipcbus_value_null();
	if(!value)goto fail;
	if((result=ipcbus_value_set(args,"original",value))){errno=result;goto fail;}
	value=item?boot_item_encode(item):ipcbus_value_null();
	if(!value)goto fail;
	if((result=ipcbus_value_set(args,"item",value))){errno=result;goto fail;}
	result=ipcbus_call_method(bus,BOOTMGR_BUS_PATH,"UpdateItems",args,&reply);
	saved=errno;
	ipcbus_value_free(args);
	if(result<0)return -(errno=saved?:EIO);
	result=reply.status;
	ipcbus_result_release(bus,&reply);
	if(result<0)return -(errno=-result);
	return 0;
fail:
	saved=errno?:ENOMEM;
	ipcbus_value_free(args);
	return -(errno=saved);
}
