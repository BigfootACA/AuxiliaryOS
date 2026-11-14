/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "module"
#include<kernel/ns/capable.h>
#include"private.h"
#include<fnmatch.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/pci/pci.h>
#include<kernel/usb/usb.h>
#include<kernel/ipc/ipcbus.h>

static ipcbus_kchannel*alias_channel;

void module_alias_notify(const char*alias){
	uint64_t buffer[64];
	ipcbus_writer writer;
	const void*data;
	size_t size;
	if(!alias_channel||!alias)return;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_string(&writer,alias);
	if(!ipcbus_writer_finish(&writer,&data,&size))ipcbus_kchannel_send(alias_channel,data,size);
}

int module_request_alias_args(const char*alias,const char*args){
	file*f;
	char*text=NULL;
	size_t size,used;
	int r,result=ENOENT;
	if(!alias||strlen(alias)>=256)return EINVAL;
	if((r=file_open_retry(NULL,&f,"/lib/modules/modules.alias",FILE_READ)))
		return r;
	if((r=file_get_size(f,&size)))goto done;
	if(size>65536){r=E2BIG;goto done;}
	if(!(text=malloc(size+1))){r=ENOMEM;goto done;}
	if((r=file_read(f,text,size,&used)))goto done;
	text[used]=0;
	char*cursor=text,*line;
	while((line=strsep(&cursor,"\n"))){
		char*name=strpbrk(line," \t");
		if(!name)continue;
		*name++=0;
		while(*name==' '||*name=='\t')name++;
		if(fnmatch(line,alias,0))continue;
		r=module_request_args(name,args);
		if(!r)result=0;
		else{
			log_warn("autoload %s for %s: %s",name,alias,strerror(r));
			if(result)result=r;
		}
	}
	r=result;
done:
	free(text);
	file_unref(f);
	return r;
}

int module_request_alias(const char*alias){return module_request_alias_args(alias,NULL);}

static int autoload(void){
	char(*aliases)[160]=malloc(256*160);
	size_t count=0;
	if(!aliases)return ENOMEM;
	int r=pci_modalias_snapshot((char*)aliases,160,256,&count);
	if(r&&r!=ENOSPC){free(aliases);return r;}
	for(size_t i=0;i<count&&i<256;i++)module_request_alias(aliases[i]);
	r=usb_modalias_snapshot((char*)aliases,160,256,&count);
	if(r&&r!=ENOSPC){free(aliases);return r;}
	for(size_t i=0;i<count&&i<256;i++)module_request_alias(aliases[i]);
	free(aliases);
	const void*fdt=fdt_address;
	if(!fdt||fdt_check_header(fdt))return 0;
	for(int node=fdt_next_node(fdt,-1,NULL);node>=0;node=fdt_next_node(fdt,node,NULL)){
		int length;
		const char*compatible=fdt_getprop(fdt,node,"compatible",&length);
		if(!compatible||length<=0)continue;
		bool available=true;
		for(int parent=node;parent>=0;parent=of_parent_offset(fdt,parent)){
			int size;
			const char*status=fdt_getprop(fdt,parent,"status",&size);
			if(status&&(!memchr(status,0,size)||(strcmp(status,"okay")&&strcmp(status,"ok"))))available=false;
		}
		if(!available)continue;
		const char*name=fdt_get_name(fdt,node,NULL);
		int type_size;
		const char*type=fdt_getprop(fdt,node,"device_type",&type_size);
		if(!type||type_size<=0||!memchr(type,0,type_size))type="<NULL>";
		while(length>0){
			const char*end=memchr(compatible,0,length);
			if(!end)break;
			char alias[256];
			snprintf(alias,sizeof(alias),"of:N%.*sT%sC%s",(int)strcspn(name,"@"),name,type,compatible);
			module_request_alias(alias);
			length-=(int)(end-compatible)+1,compatible=end+1;
		}
	}
	return 0;
}

static int module_method(ipcbus_kcall*call,void*private){
	ipcbus_view request=ipcbus_kcall_request(call);
	uintptr_t operation=(uintptr_t)private;
	if(operation&&!ipcbus_kcall_capable(call,NS_CAP_SYS_MODULE))return -EPERM;
	if(!operation){
		uint64_t*buffer=malloc(65536);
		if(!buffer)return -ENOMEM;
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,buffer,65536);
		int r=mutex_lock(&module_lock);
		if(r){free(buffer);return -r;}
		ipcbus_write_array_begin(&writer);
		for(module*m=modules;m;m=m->next){
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,m->name);
			ipcbus_write_key(&writer,"size");ipcbus_write_int(&writer,m->size);
			uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
			unsigned refs=m->references;
			spinlock_unlock_irqrestore(&module_state_lock,flags);
			ipcbus_write_key(&writer,"refs");ipcbus_write_int(&writer,refs);
			ipcbus_write_map_end(&writer);
		}
		ipcbus_write_array_end(&writer);
		mutex_unlock(&module_lock);
		const void*data;
		size_t size;
		r=ipcbus_writer_finish(&writer,&data,&size);
		if(!r)r=ipcbus_kcall_reply(call,data,size);
		free(buffer);
		return -r;
	}
	if(operation==4)return -autoload();
	size_t size;
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),&size);
	if(!name||!size||size>=256||strlen(name)!=size)return -EINVAL;
	if(operation==1){
		const char*args=ipcbus_view_string(ipcbus_view_get(request,"args"),NULL);
		return -module_load_file(name,args);
	}
	if(operation==2)return -module_unload(name);
	const char*args=ipcbus_view_string(ipcbus_view_get(request,"args"),NULL);
	return -module_request_alias_args(name,args);
}

static void module_boot_autoload(void){
	int r=autoload();
	if(r)log_warn("initial module scan: %s",strerror(r));
}
REGISTER_PROBE_INIT(module_boot_autoload);

static void module_bus_init(void){
	static const char*names[]={"List","Load","Remove","Probe","Autoload"};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		ipcbus_kmethod*method;
		int r=ipcbus_kmethod_create_group("/kernel/modules",names[i],0,0,IPCBUS_SYSTEM_ONLY|0555,
			module_method,(void*)(uintptr_t)i,&method);
		if(r)log_error("register module method %s: %s",names[i],strerror(r));
	}
	int r=ipcbus_kchannel_create_mode("/kernel/modules","Alias",IPCBUS_SYSTEM_ONLY|0444,&alias_channel);
	if(!r)r=ipcbus_kchannel_set_perm(alias_channel,0,0,0444,NULL,0);
	if(r)log_error("register module alias channel: %s",strerror(r));
}
REGISTER_TASK_INIT(module_bus_init);
