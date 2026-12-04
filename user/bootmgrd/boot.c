/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmgrd.h"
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

/*
 * Every entry starts an OS, whose loader exits boot services and leaves the
 * machine to it: it runs natively. Where no such runtime can be made, the
 * image runs in the kind the default runtime is, which still serves a loader
 * that returns.
 *
 * A runtime keeps the screen once an image has drawn to it, until the
 * runtime is destroyed. Each entry runs in a runtime of its own, so an image
 * that returns hands the display back to the desktop.
 */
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
		if(aux_efi_create(fd,domain)==0)return true;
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
int bootmgrd_boot_efi(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status){
	aux_efi_domain_request domain;
	aux_efi_run_request*request;
	const char*previous_dma_mode;
	bool owned;
	int fd,r,saved;
	if(!entry||entry->action!=BOOTMENU_ACTION_EFI||!entry->path[0]||
		entry->arguments_size>sizeof(request->arguments)){
		errno=EINVAL;
		return -1;
	}
	if(!(request=calloc(1,sizeof(*request))))return -1;
	if((fd=ipcbus_create())<0){
		saved=errno;
		free(request);
		errno=saved;
		return -1;
	}
	owned=bootmgrd_efi_create(fd,&domain);
	request->id=owned?domain.info.id:BOOTMGRD_EFI_RUNTIME;
	request->generation=owned?domain.info.generation:0;
	strlcpy(request->path,entry->path,sizeof(request->path));
	memcpy(request->arguments,entry->arguments,entry->arguments_size);
	request->arguments_size=(uint32_t)entry->arguments_size;
	previous_dma_mode=bootmgrd_windows_dma_handoff(&bootmgrd_default_ops,fd,request->path);
	r=aux_efi_run(fd,request);
	saved=errno;
	if(previous_dma_mode)bootmgrd_dma_set_mode(fd,bootmgrd_default_ops.efi,previous_dma_mode);
	if(owned)bootmgrd_efi_destroy(fd,&domain);
	ipcbus_destroy(fd);
	if(!r){
		if(exit_code)*exit_code=request->exit_code;
		if(status)*status=request->status_valid?request->status:0;
	}
	free(request);
	errno=saved;
	return r<0?-1:0;
}
