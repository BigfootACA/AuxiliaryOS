/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../bootmgrd.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

static int bootmgrd_reset_result(int error){
	FILE*file=fopen("/run/bootmgrd-reset-result","w");
	if(file){
		(void)fprintf(file,"%d\n",error);
		(void)fclose(file);
	}
	return 1;
}

int bootmgrd_shutdown_test(void){
	static bootmenu_entry entry={.action=BOOTMENU_ACTION_EFI};
	char type[16]={0};
	FILE*file=fopen("/run/bootmgrd-reset-selftest","r");
	if(!file||!fgets(type,sizeof(type),file)){
		if(file)fclose(file);
		return bootmgrd_reset_result(EIO);
	}
	fclose(file);
	unlink("/run/bootmgrd-reset-selftest");
	type[strcspn(type,"\n")]=0;
	const char*fixture=!strcmp(type,"Warm")?"reset":!strcmp(type,"Cold")?"cold":
		!strcmp(type,"Shutdown")?"shutdown":NULL;
	if(!fixture){
		return bootmgrd_reset_result(EINVAL);
	}
	snprintf(entry.path,sizeof(entry.path),"/efi/%s.efi",fixture);
	(void)bootmgrd_boot_efi(&entry,NULL,NULL);
	return bootmgrd_reset_result(errno);
}
