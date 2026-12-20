/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmgrd.h"
#include"../bootmenu/boot-item-list.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<ipcbus.h>

/* The runtime efi run uses unless told otherwise. */
#define BOOTMGRD_EFI_RUNTIME 1U
/* What the default runtime is created with. */
#define BOOTMGRD_EFI_RESERVE_ORDER 10U
/* Pool pages of a runtime an OS loader runs in. */
#define BOOTMGRD_EFI_LOADER_ORDER 12U
#define BOOTMGRD_EFI_RESET_LIMIT 8U
/* The descriptors a Windows boot library keeps room for before it has a heap. */
#define BOOTMGRD_EFI_MAP_LIMIT 512U

/*
 * Every entry starts an OS, whose loader exits boot services and leaves the
 * machine to it: it runs natively. Where no such runtime can be made, the
 * image runs in the kind the default runtime is, which still serves a loader
 * that returns.
 *
 * A runtime keeps the screen once an image has drawn to it, until the
 * runtime is destroyed. Each entry runs in a runtime of its own, so an image
 * that returns hands the display back to the desktop.
 *
 * ResetSystem normally resets the platform. A reset budget belongs to the
 * selected entry and its current boot chain; only the internal test entry
 * point returns to a runner.
 */

static char bootmgrd_reset_entry[AUX_EFI_PATH_MAX];
static unsigned bootmgrd_reset_count;

static int bootmgrd_reset_begin(const char*path,unsigned limit){
	if(!path||!*path||!limit)return -EINVAL;
	if(strcmp(bootmgrd_reset_entry,path)){
		strlcpy(bootmgrd_reset_entry,path,sizeof(bootmgrd_reset_entry));
		bootmgrd_reset_count=0;
	}
	if(bootmgrd_reset_count>=limit)return -ELOOP;
	bootmgrd_reset_count++;
	return 0;
}

static void bootmgrd_reset_clear(const char*path){
	if(path&&!strcmp(bootmgrd_reset_entry,path)){
		bootmgrd_reset_entry[0]=0;
		bootmgrd_reset_count=0;
	}
}

static bool bootmgrd_efi_create(int fd,aux_efi_domain_request*domain){
	static const struct{
		const char*name;
		aux_efi_execution_level execution;
		uint32_t reserve_order;
	}kinds[]={
		{"native",AUX_EFI_EXECUTION_NATIVE,BOOTMGRD_EFI_LOADER_ORDER},
		{"default",AUX_EFI_EXECUTION_AUTO,BOOTMGRD_EFI_RESERVE_ORDER},
	};
	for(size_t i=0;i<sizeof(kinds)/sizeof(*kinds);i++){
		*domain=(aux_efi_domain_request){
			.execution=kinds[i].execution,
			.reserve_order=kinds[i].reserve_order,
		};
		if(aux_efi_create(fd,domain)==0){
			fprintf(stderr,"bootmgrd: created %s EFI runtime\n",kinds[i].name);
			return true;
		}
		fprintf(stderr,"bootmgrd: create a %s EFI runtime: %s\n",kinds[i].name,strerror(errno));
	}
	fprintf(stderr,"bootmgrd: using runtime %u\n",BOOTMGRD_EFI_RUNTIME);
	return false;
}

static void bootmgrd_efi_destroy(int fd,const aux_efi_domain_request*domain){
	aux_efi_domain_request request={
		.id=domain->info.id,
		.generation=domain->info.generation,
	};
	if(aux_efi_destroy(fd,&request)<0)
		fprintf(stderr,"bootmgrd: destroy EFI runtime %llu: %s\n",(unsigned long long)request.id,strerror(errno));
}

/*
 * Runs the entry's image and waits for it. An image that exits boot services
 * takes the machine over and this never returns; one that exits comes back
 * with its status.
 */
static int bootmgrd_boot_efi_run(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status,
	bool reset_to_runner
){
	aux_efi_domain_request domain;
	aux_efi_run_request*request;
	bool owned;
	unsigned resets=0;
	int fd,r,saved=0;
	if(!entry||entry->action!=BOOTMENU_ACTION_EFI||!entry->path[0]||
		entry->arguments_size>sizeof(request->arguments)){
		errno=EINVAL;
		return -1;
	}
	if(!(request=calloc(1,sizeof(*request))))return -1;
	request->reset_to_runner=reset_to_runner;
	if((fd=ipcbus_create())<0){
		saved=errno;
		free(request);
		errno=saved;
		return -1;
	}
	strlcpy(request->path,entry->path,sizeof(request->path));
	memcpy(request->arguments,entry->arguments,entry->arguments_size);
	request->arguments_size=(uint32_t)entry->arguments_size;
	request->dma_handoff=bootmgrd_windows_dma_handoff(&bootmgrd_default_ops,request->path);
	request->debug_yield=bootmgrd_windows_debug_yield(request->path);
	request->memory_map_limit=BOOTMGRD_EFI_MAP_LIMIT;
	for(;;){
		if((r=bootmgrd_reset_begin(request->path,BOOTMGRD_EFI_RESET_LIMIT))<0){
			saved=-r;r=-1;break;
		}
		owned=bootmgrd_efi_create(fd,&domain);
		request->id=owned?domain.info.id:BOOTMGRD_EFI_RUNTIME;
		request->generation=owned?domain.info.generation:0;
		request->reset_requested=0;
		request->reset_data_size=0;
		r=aux_efi_run(fd,request);
		saved=errno;
		if(owned&&!(r==0&&request->reset_requested))bootmgrd_efi_destroy(fd,&domain);
		if(r<0||!request->reset_requested)break;
		if(request->reset_type==2){
			fprintf(stderr,"bootmgrd: EFI ResetSystem type %u status %#llx, shutting down domain\n",
				request->reset_type,(unsigned long long)request->reset_status);
			if(owned)bootmgrd_efi_destroy(fd,&domain);
			break;
		}
		if(++resets>=BOOTMGRD_EFI_RESET_LIMIT){
			r=-1;
			saved=ELOOP;
			break;
		}
		fprintf(stderr,"bootmgrd: EFI ResetSystem type %u status %#llx, restarting domain%s\n",
			request->reset_type,(unsigned long long)request->reset_status,
			request->reset_type==3?" (platform-specific request)":"");
	}
	if(!r||saved!=ELOOP)bootmgrd_reset_clear(request->path);
	ipcbus_destroy(fd);
	if(!r){
		if(exit_code)*exit_code=request->exit_code;
		if(status)*status=request->status_valid?request->status:0;
	}
	free(request);
	errno=saved;
	return r<0?-1:0;
}

int bootmgrd_boot_efi(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status){
	return bootmgrd_boot_efi_run(entry,exit_code,status,false);
}

int bootmgrd_boot_efi_test(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status){
	return bootmgrd_boot_efi_run(entry,exit_code,status,true);
}

int bootmgrd_boot_entry(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status){
	boot_item_list list={0};
	boot_item*item=NULL;
	bootmenu_entry*efi=NULL;
	linux_boot_config*config=NULL;
	int bus=-1,result=-1,saved;
	if(!entry)return -(errno=EINVAL);
	if(strcmp(entry->backend,"boot-item"))return bootmgrd_boot_efi(entry,exit_code,status);
	if((bus=ipcbus_create())<0)return -1;
	if(boot_item_list_load(bus,&list)<0)goto done;
	for(size_t index=0;index<list.count;index++)
		if(!strcmp(list.items[index].id,entry->path)){item=&list.items[index];break;}
	if(!item){errno=ENOENT;goto done;}
	if(!item->enabled){errno=EACCES;goto done;}
	for(const boot_item*parent=item;parent->parent[0];){
		const boot_item*next=NULL;
		for(size_t index=0;index<list.count;index++)
			if(!strcmp(list.items[index].id,parent->parent)){next=&list.items[index];break;}
		if(!next){errno=ENOENT;goto done;}
		if(!next->enabled){errno=EACCES;goto done;}
		parent=next;
	}
	if(item->mode==BOOT_ITEM_LINUX){
		if(!(config=calloc(1,sizeof(*config))))goto done;
		if(bootmgrd_item_linux_config(item,config)<0)goto done;
		result=linux_boot_run(config,NULL,0);
	}else if(item->mode==BOOT_ITEM_EFI){
		if(item->extra.efi.firmware_volume_guid[0]||item->extra.efi.options[0]){
			errno=EOPNOTSUPP;goto done;
		}
		if(!(efi=calloc(1,sizeof(*efi))))goto done;
		efi->action=BOOTMENU_ACTION_EFI;
		strlcpy(efi->path,item->extra.efi.path,sizeof(efi->path));
		result=bootmgrd_boot_efi(efi,exit_code,status);
	}else errno=EOPNOTSUPP;
done:
	saved=errno;
	free(config);
	free(efi);
	boot_item_list_clear(&list);
	ipcbus_destroy(bus);
	errno=saved;
	return result;
}
