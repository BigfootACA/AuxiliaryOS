/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The privileged side of the EFI API. bootmgrd alone talks to the kernel's
 * EFI variable interface; callers of its methods never need /kernel.
 */
#include"bootmgrd.h"
#include<errno.h>
#include<string.h>

#define EFI_VARIABLES_PATH "/kernel/efi/variables"

static int efi_error(const ipcbus_result*result){
	if(result->status<0)return (int)-result->status;
	return result->status>0?result->status:EIO;
}

int bootmgrd_efi_variables(int bus,ipcbus_writer*writer){
	ipcbus_result result={0};
	int r;
	if(ipcbus_call_method(bus,EFI_VARIABLES_PATH,"List",NULL,&result)<0)
		return errno?-errno:-EIO;
	if(result.status){
		r=-efi_error(&result);
		ipcbus_result_release(bus,&result);
		return r;
	}
	r=ipcbus_write_view(writer,result.value);
	ipcbus_result_release(bus,&result);
	return r<0?-ENOBUFS:0;
}

int bootmgrd_efi_set_variable(int bus,const ipcbus_message*message){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	(void)ipcbus_write_view(&writer,message->value);
	if(writer.error){
		r=-writer.error;
		ipcbus_writer_fini(&writer);
		return r;
	}
	r=ipcbus_call_method_writer(bus,EFI_VARIABLES_PATH,"Set",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return errno?-errno:-EIO;
	if(result.status){
		r=-efi_error(&result);
		ipcbus_result_release(bus,&result);
		return r;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}
