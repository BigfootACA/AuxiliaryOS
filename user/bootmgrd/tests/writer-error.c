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

int main(void){
	static const uint8_t guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
	ipcbus_writer request,writer;
	ipcbus_message message={0};
	int r;
	bool clean;
	ipcbus_writer_init(&request,NULL,0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request,"Name");
	ipcbus_write_string(&request,"Boot0001");
	ipcbus_write_key(&request,"Guid");
	ipcbus_write_blob(&request,guid,sizeof(guid));
	ipcbus_write_key(&request,"Attributes");
	ipcbus_write_int(&request,7);
	ipcbus_write_key(&request,"Data");
	ipcbus_write_blob(&request,"entry",5);
	ipcbus_write_map_end(&request);
	if(request.error)return 1;
	message.value=ipcbus_view_root(request.buf,request.len,NULL);
	fail_write=true;
	r=bootmgrd_efi_check_variable(&message,&writer);
	fail_write=false;
	clean=r==-ENOMEM&&!writer.buf&&writer.offs==writer.inline_offs;
	ipcbus_writer_fini(&writer);
	ipcbus_writer_fini(&request);
	puts(clean?"EFI writer error: passed":"EFI writer error: FAIL");
	return clean?0:1;
}
