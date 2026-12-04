/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"bootmgrd.h"
#include<aux-log.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define BOOTMGRD_BASIC_DATA_GUID "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"
#define BOOTMGRD_DRIVER_STORE "Windows/System32/DriverStore/FileRepository"
#define BOOTMGRD_DMA_UNMAP "unmap"
#define BOOTMGRD_DMA_IDENTITY "identity"

static const char*const bootmgrd_dma_packages[]={
	"qcsmmu",
};

static bool bootmgrd_dma_package_maps_streams(const char*name){
	const char*inf;
	if(!name||!(inf=strcasestr(name,".inf_")))return false;
	for(size_t i=0;i<sizeof(bootmgrd_dma_packages)/sizeof(*bootmgrd_dma_packages);i++){
		size_t len=strlen(bootmgrd_dma_packages[i]);
		if((size_t)(inf-name)>=len&&!strncasecmp(name,bootmgrd_dma_packages[i],len))return true;
	}
	return false;
}

static int bootmgrd_dma_visit(const char*name,void*opaque){
	size_t*mapping=opaque;
	if(bootmgrd_dma_package_maps_streams(name)){
		aux_log(AUX_LOG_DEBUG,"bootmgrd","driver store package %s maps DMA engine streams",name);
		(*mapping)++;
	}
	return 0;
}

int bootmgrd_dma_survey_store(const char*root,bootmgrd_dma_survey*survey){
	char path[AUX_EFI_PATH_MAX];
	size_t mapping=0;
	if(!root||!survey)return -EINVAL;
	if(snprintf(path,sizeof(path),"%s/%s",root,BOOTMGRD_DRIVER_STORE)>=(int)sizeof(path))
		return -ENAMETOOLONG;
	if(bootmenu_list_directory(path,bootmgrd_dma_visit,&mapping)<0){
		int error=errno;
		aux_log(AUX_LOG_DEBUG,"bootmgrd","cannot read driver store at %s: %s",path,strerror(error));
		if(error==ENOENT||error==ENOTDIR||error==EINVAL||error==ENODEV)return 0;
		return -error;
	}
	survey->stores++;
	if(mapping)survey->mapping++;
	aux_log(AUX_LOG_DEBUG,"bootmgrd","driver store at %s: %zu DMA mapping package(s)",path,mapping);
	return 0;
}

int bootmgrd_dma_survey_disks(bootmgrd_dma_survey*survey){
	char(*names)[BOOTMENU_DEVICE_MAX];
	size_t count;
	int r=0;
	if(!survey)return -EINVAL;
	if(bootmenu_scan_partitions(BOOTMGRD_BASIC_DATA_GUID,&names,&count)<0)return errno?-errno:-EIO;
	for(size_t index=0;index<count&&!r;index++){
		char root[BOOTMENU_DEVICE_MAX+32U];
		snprintf(root,sizeof(root),"ntfs://[block:kernel:%s]",names[index]);
		r=bootmgrd_dma_survey_store(root,survey);
	}
	free(names);
	return r;
}

static const char*bootmgrd_dma_handoff_mode(const bootmgrd_dma_survey*survey){
	if(!survey->stores)return NULL;
	if(survey->mapping==survey->stores)return BOOTMGRD_DMA_UNMAP;
	if(!survey->mapping)return BOOTMGRD_DMA_IDENTITY;
	return NULL;
}

static bool bootmgrd_windows_loader(const char*path){
	static const char suffix[]="/efi/microsoft/boot/bootmgfw.efi";
	size_t len=path?strlen(path):0;
	if(len<sizeof(suffix)-1U)return false;
	path+=len-(sizeof(suffix)-1U);
	for(size_t i=0;i<sizeof(suffix)-1U;i++){
		char ch=path[i];
		if(ch=='\\')ch='/';
		if(ch>='A'&&ch<='Z')ch+='a'-'A';
		if(ch!=suffix[i])return false;
	}
	return true;
}

static const char*bootmgrd_dma_current_mode(int bus,const char*path){
	ipcbus_result result={0};
	const char*mode,*current=NULL;
	size_t length;
	if(ipcbus_read_property(bus,path,"DmaHandoff",&result)<0)return NULL;
	mode=ipcbus_view_string(result.value,&length);
	if(mode&&length==sizeof(BOOTMGRD_DMA_UNMAP)-1U&&!memcmp(mode,BOOTMGRD_DMA_UNMAP,length))
		current=BOOTMGRD_DMA_UNMAP;
	else if(mode&&length==sizeof(BOOTMGRD_DMA_IDENTITY)-1U&&!memcmp(mode,BOOTMGRD_DMA_IDENTITY,length))
		current=BOOTMGRD_DMA_IDENTITY;
	ipcbus_result_release(bus,&result);
	return current;
}

bool bootmgrd_dma_set_mode(int bus,const char*path,const char*mode){
	ipcbus_value*value;
	int r;
	if(!(value=ipcbus_value_string(mode)))return false;
	r=ipcbus_write_property(bus,path,"DmaHandoff",value);
	if(r<0)aux_log(AUX_LOG_WARN,"bootmgrd","cannot set the DMA handoff to %s: %s",mode,strerror(errno));
	ipcbus_value_free(value);
	return r==0;
}

const char*bootmgrd_windows_dma_handoff(const bootmgrd_ops*ops,int bus,const char*path){
	bootmgrd_dma_survey survey={0};
	const char*mode,*previous;
	int r;
	if(!bootmgrd_windows_loader(path)||!ops||!ops->dma_survey||!ops->efi)return NULL;
	if((r=ops->dma_survey(&survey))<0){
		aux_log(AUX_LOG_WARN,"bootmgrd","cannot survey the Windows installs: %s",strerror(-r));
		return NULL;
	}
	if(!(mode=bootmgrd_dma_handoff_mode(&survey))){
		aux_log(AUX_LOG_DEBUG,"bootmgrd",
			"DMA handoff left at the kernel default: %zu Windows install(s), %zu mapping DMA engine streams",
			survey.stores,survey.mapping);
		return NULL;
	}
	aux_log(AUX_LOG_DEBUG,"bootmgrd","DMA handoff %s: %zu Windows install(s), %zu mapping DMA engine streams",
		mode,survey.stores,survey.mapping);
	previous=bootmgrd_dma_current_mode(bus,ops->efi);
	if(!previous||!strcmp(previous,mode))return NULL;
	return bootmgrd_dma_set_mode(bus,ops->efi,mode)?previous:NULL;
}
