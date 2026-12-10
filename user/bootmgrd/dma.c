/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"bootmgrd.h"
#include<aux-log.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<unistd.h>

#define BOOTMGRD_BASIC_DATA_GUID "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"
#define BOOTMGRD_DRIVER_STORE "Windows/System32/DriverStore/FileRepository"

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

static int bootmgrd_dma_mount_ntfs(const char*source,const char*target,const char*options){
	if(mount(source,target,"ntfs",MS_RDONLY|MS_NODEV|MS_NOSUID,options)<0)return -errno;
	return 0;
}

static int bootmgrd_dma_unmount(const char*target){
	if(umount(target)<0)return -errno;
	return 0;
}

static const bootmgrd_dma_disk_ops bootmgrd_dma_default_disk_ops={
	.survey_store=bootmgrd_dma_survey_store,
	.mount_ntfs=bootmgrd_dma_mount_ntfs,
	.unmount=bootmgrd_dma_unmount,
};

static int bootmgrd_dma_survey_forced_ntfs(
	const char*name,const bootmgrd_dma_disk_ops*ops,bootmgrd_dma_survey*survey
){
	char source[BOOTMENU_DEVICE_MAX+8U];
	char target[]="/tmp/bootmgrd-dma-XXXXXX";
	int r,u;
	if(snprintf(source,sizeof(source),"/dev/%s",name)>=(int)sizeof(source))
		return -ENAMETOOLONG;
	if(!mkdtemp(target))return -errno;
	aux_log(AUX_LOG_DEBUG,"bootmgrd","retrying read-only NTFS survey on %s with -o force",source);
	r=ops->mount_ntfs(source,target,"force");
	if(r<0){
		(void)rmdir(target);
		if(r==-ENOENT||r==-ENOTDIR||r==-EINVAL||r==-ENODEV)return 0;
		return r;
	}
	r=ops->survey_store(target,survey);
	u=ops->unmount(target);
	if(u<0)aux_log(AUX_LOG_WARN,"bootmgrd","cannot unmount %s: %s",target,strerror(-u));
	(void)rmdir(target);
	return r;
}

int bootmgrd_dma_survey_partition(
	const char*name,const bootmgrd_dma_disk_ops*ops,bootmgrd_dma_survey*survey
){
	char root[BOOTMENU_DEVICE_MAX+32U];
	int r;
	if(!name||!*name||!survey)return -EINVAL;
	if(!ops)ops=&bootmgrd_dma_default_disk_ops;
	if(!ops->survey_store||!ops->mount_ntfs||!ops->unmount)return -EINVAL;
	if(snprintf(root,sizeof(root),"ntfs://[block:kernel:%s]",name)>=(int)sizeof(root))
		return -ENAMETOOLONG;
	r=ops->survey_store(root,survey);
	if(r==-EROFS)return bootmgrd_dma_survey_forced_ntfs(name,ops,survey);
	return r;
}

int bootmgrd_dma_survey_disks(bootmgrd_dma_survey*survey){
	char(*names)[BOOTMENU_DEVICE_MAX];
	size_t count;
	int r=0;
	if(!survey)return -EINVAL;
	if(bootmenu_scan_partitions(BOOTMGRD_BASIC_DATA_GUID,&names,&count)<0)return errno?-errno:-EIO;
	for(size_t index=0;index<count&&!r;index++)
		r=bootmgrd_dma_survey_partition(names[index],NULL,survey);
	free(names);
	return r;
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

aux_efi_dma_handoff bootmgrd_windows_dma_handoff(const bootmgrd_ops*ops,const char*path){
	bootmgrd_dma_survey survey={0};
	int r;
	if(!bootmgrd_windows_loader(path)||!ops||!ops->dma_survey)return AUX_EFI_DMA_HANDOFF_DEFAULT;
	if((r=ops->dma_survey(&survey))<0){
		aux_log(AUX_LOG_WARN,"bootmgrd","cannot survey the Windows installs: %s",strerror(-r));
		return AUX_EFI_DMA_HANDOFF_DEFAULT;
	}
	aux_log(AUX_LOG_DEBUG,"bootmgrd","DMA handoff survey: %zu Windows install(s), %zu mapping DMA engine streams",
		survey.stores,survey.mapping);
	if(!survey.stores)return AUX_EFI_DMA_HANDOFF_DEFAULT;
	if(survey.mapping==survey.stores)return AUX_EFI_DMA_HANDOFF_UNMAP;
	if(!survey.mapping)return AUX_EFI_DMA_HANDOFF_IDENTITY;
	return AUX_EFI_DMA_HANDOFF_DEFAULT;
}
