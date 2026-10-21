/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/ioctl.h>

/* The runtime efi run uses unless told otherwise. */
#define BOOTMENU_EFI_RUNTIME 1U
/* What the default runtime is created with. */
#define BOOTMENU_EFI_RESERVE_ORDER 10U
/* Pool pages of a runtime an OS loader runs in. */
#define BOOTMENU_EFI_LOADER_ORDER 12U

/*
 * Every entry starts an OS, whose loader exits boot services and leaves the
 * machine to it: it runs natively, in a runtime that claims all free RAM.
 * Where no such runtime can be made, the image runs in the kind the default
 * runtime is, which still serves a loader that returns.
 *
 * A runtime keeps the screen once an image has drawn to it, until the
 * runtime is destroyed. Each entry runs in a runtime of its own, so an image
 * that returns hands the display back to the desktop.
 */
static bool bootmenu_efi_create(int fd,aux_efi_domain_request*domain){
	static const struct{
		const char*name;
		aux_efi_execution_level execution;
		uint32_t reserve_order;
		uint32_t reserve_mib;
	}kinds[]={
		{"native",AUX_EFI_EXECUTION_NATIVE,BOOTMENU_EFI_LOADER_ORDER,AUX_EFI_RESERVE_ALL},
		{"default",AUX_EFI_EXECUTION_AUTO,BOOTMENU_EFI_RESERVE_ORDER,0},
	};
	for(size_t i=0;i<sizeof(kinds)/sizeof(*kinds);i++){
		*domain=(aux_efi_domain_request){
			.version=AUX_EFI_CONTROL_VERSION,
			.execution=kinds[i].execution,
			.reserve_order=kinds[i].reserve_order,
			.reserve_mib=kinds[i].reserve_mib,
		};
		if(ioctl(fd,AUX_EFI_CREATE,domain)==0)return true;
		fprintf(stderr,"bootmenu: create a %s EFI runtime: %s\n",kinds[i].name,strerror(errno));
	}
	fprintf(stderr,"bootmenu: using runtime %u\n",BOOTMENU_EFI_RUNTIME);
	return false;
}

static void bootmenu_efi_destroy(int fd,const aux_efi_domain_request*domain){
	aux_efi_domain_request request={
		.version=AUX_EFI_CONTROL_VERSION,
		.id=domain->info.id,
		.generation=domain->info.generation,
	};
	if(ioctl(fd,AUX_EFI_DESTROY,&request)<0)
		fprintf(stderr,"bootmenu: destroy EFI runtime %llu: %s\n",(unsigned long long)request.id,strerror(errno));
}

/*
 * Runs the entry's image and waits for it. An image that exits boot services
 * takes the machine over and this never returns; one that exits comes back
 * with its status.
 */
int bootmenu_boot_efi(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status){
	aux_efi_domain_request domain;
	aux_efi_run_request*request;
	bool owned;
	int fd,r,saved;
	if(!entry||entry->action!=BOOTMENU_ACTION_EFI||!entry->path[0]||
		entry->arguments_size>sizeof(request->arguments)){
		errno=EINVAL;
		return -1;
	}
	if(!(request=calloc(1,sizeof(*request))))return -1;
	if((fd=open("/dev/efi",O_RDWR|O_CLOEXEC))<0){
		saved=errno;
		free(request);
		errno=saved;
		return -1;
	}
	owned=bootmenu_efi_create(fd,&domain);
	request->version=AUX_EFI_CONTROL_VERSION;
	request->id=owned?domain.info.id:BOOTMENU_EFI_RUNTIME;
	request->generation=owned?domain.info.generation:0;
	strlcpy(request->path,entry->path,sizeof(request->path));
	memcpy(request->arguments,entry->arguments,entry->arguments_size);
	request->arguments_size=(uint32_t)entry->arguments_size;
	r=ioctl(fd,AUX_EFI_RUN,request);
	saved=errno;
	if(owned)bootmenu_efi_destroy(fd,&domain);
	close(fd);
	if(!r){
		if(exit_code)*exit_code=request->exit_code;
		if(status)*status=request->status_valid?request->status:0;
	}
	free(request);
	errno=saved;
	return r<0?-1:0;
}
