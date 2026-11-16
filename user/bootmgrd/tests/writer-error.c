/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../bootmgrd.h"
#include<errno.h>
#include<stdio.h>

static bool fail_write;
extern int __real_ipcbus_write_map_end(ipcbus_writer*writer);
extern int __wrap_ipcbus_write_map_end(ipcbus_writer*writer);

int __wrap_ipcbus_write_map_end(ipcbus_writer*writer){
	int r=__real_ipcbus_write_map_end(writer);
	if(fail_write)return writer->error=ENOMEM;
	return r;
}

static int writer_test(void){
	static const uint8_t guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
	static ipcbus_writer request,writer,batch;
	ipcbus_message message={0};
	const ipcbus_message*messages[]={&message};
	static ipcbus_message invalid_message={0};
	static ipcbus_writer invalid;
	int r;
	bool clean;
	ipcbus_writer_init(&request,NULL,0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request,"Name");
	ipcbus_write_string(&request,"BootNext");
	ipcbus_write_key(&request,"Guid");
	ipcbus_write_blob(&request,guid,sizeof(guid));
	ipcbus_write_key(&request,"Attributes");
	ipcbus_write_int(&request,7);
	ipcbus_write_key(&request,"Data");
	ipcbus_write_blob(&request,"\1\0",2);
	ipcbus_write_map_end(&request);
	if(request.error)return 1;
	message.value=ipcbus_view_root(request.buf,request.len,NULL);
	clean=bootmgrd_efi_set_variables_checked(messages,1)==0;
	if(!clean)puts("EFI writer error: FAIL");
	ipcbus_writer_init(&invalid,NULL,0);
	ipcbus_write_map_begin(&invalid);
	ipcbus_write_key(&invalid,"Name");
	ipcbus_write_string(&invalid,"Boot0001");
	ipcbus_write_key(&invalid,"Guid");
	ipcbus_write_blob(&invalid,guid,sizeof(guid));
	ipcbus_write_key(&invalid,"Attributes");
	ipcbus_write_int(&invalid,7);
	ipcbus_write_key(&invalid,"Data");
	ipcbus_write_blob(&invalid,"entry",5);
	ipcbus_write_map_end(&invalid);
	invalid_message.value=ipcbus_view_root(invalid.buf,invalid.len,NULL);
	clean=clean&&bootmgrd_efi_check_variable(&invalid_message,&writer)<0;
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&batch,NULL,0);
	ipcbus_write_array_begin(&batch);
	ipcbus_write_map_begin(&batch);
	ipcbus_write_key(&batch,"Name");
	ipcbus_write_string(&batch,"Boot0001");
	ipcbus_write_map_end(&batch);
	ipcbus_write_array_end(&batch);
	clean=clean&&bootmgrd_efi_set_variables_from_view(
		NULL,0,ipcbus_view_root(batch.buf,batch.len,NULL)
	)<0;
	ipcbus_writer_fini(&batch);
	ipcbus_writer_fini(&invalid);
	fail_write=true;
	r=bootmgrd_efi_check_variable(&message,&writer);
	fail_write=false;
	clean=clean&&r==-ENOMEM&&!writer.buf&&writer.offs==writer.inline_offs;
	ipcbus_writer_fini(&writer);
	ipcbus_writer_fini(&request);
	puts(clean?"EFI writer error: passed":"EFI writer error: FAIL");
	return clean?0:1;
}

int main(void){
	return writer_test();
}
