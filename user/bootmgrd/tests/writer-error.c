/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../bootmgrd.h"
#include<errno.h>
#include<stdio.h>

static bool fail_write;
static unsigned writes;
extern int __real_ipcbus_write_map_end(ipcbus_writer*writer);
extern int __wrap_ipcbus_write_map_end(ipcbus_writer*writer);

int __wrap_ipcbus_write_map_end(ipcbus_writer*writer){
	int r=__real_ipcbus_write_map_end(writer);
	if(fail_write)return writer->error=ENOMEM;
	return r;
}

static int fake_set_variable(int bus,ipcbus_writer*writer){
	(void)bus;
	if(!writer||writer->error)return -EINVAL;
	writes++;
	return 0;
}

static int writer_test(void){
	static const uint8_t guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
	static ipcbus_writer request,writer,batch;
	static const bootmgrd_ops ops={.efi_set_variable=fake_set_variable};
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
	{
		static const uint8_t load_option[]={
			0x01,0x00,0x00,0x00,0x04,0x00,
			'x',0x00,0x00,0x00,
			0x7f,0xff,0x04,0x00,
		};
		ipcbus_write_blob(&request,load_option,sizeof(load_option));
	}
	ipcbus_write_map_end(&request);
	if(request.error)return 1;
	message.value=ipcbus_view_root(request.buf,request.len,NULL);
	r=bootmgrd_efi_check_variable(&message,&writer);
	if(r)printf("EFI writer: valid request rejected: %d\n",r);
	clean=r==0;
	if(!r)ipcbus_writer_fini(&writer);
	r=bootmgrd_efi_set_variables_from_view(&ops,0,message.value);
	if(r!=-EINVAL||writes)printf("EFI writer: non-array: %d writes %u\n",r,writes);
	clean=clean&&r==-EINVAL&&writes==0;
	ipcbus_writer_init(&batch,NULL,0);
	ipcbus_write_array_begin(&batch);
	ipcbus_write_array_end(&batch);
	r=bootmgrd_efi_set_variables_from_view(&ops,0,
		ipcbus_view_root(batch.buf,batch.len,NULL));
	if(r!=-EINVAL||writes)printf("EFI writer: empty batch: %d writes %u\n",r,writes);
	clean=clean&&r==-EINVAL&&writes==0;
	ipcbus_writer_fini(&batch);
	ipcbus_writer_init(&batch,NULL,0);
	ipcbus_write_array_begin(&batch);
	for(size_t index=0;index<33;index++)ipcbus_write_null(&batch);
	ipcbus_write_array_end(&batch);
	r=bootmgrd_efi_set_variables_from_view(&ops,0,
		ipcbus_view_root(batch.buf,batch.len,NULL));
	if(r!=-EINVAL||writes)printf("EFI writer: oversized batch: %d writes %u\n",r,writes);
	clean=clean&&r==-EINVAL&&writes==0;
	ipcbus_writer_fini(&batch);
	ipcbus_writer_init(&batch,NULL,0);
	ipcbus_write_array_begin(&batch);
	ipcbus_write_map_begin(&batch);
	ipcbus_write_key(&batch,"Name");
	ipcbus_write_string(&batch,"Boot0001");
	ipcbus_write_map_end(&batch);
	ipcbus_write_array_end(&batch);
	r=bootmgrd_efi_set_variables_from_view(&ops,0,
		ipcbus_view_root(batch.buf,batch.len,NULL));
	if(r!=-EINVAL||writes)printf("EFI writer: malformed batch: %d writes %u\n",r,writes);
	clean=clean&&r==-EINVAL&&writes==0;
	ipcbus_writer_fini(&batch);
	ipcbus_writer_init(&batch,NULL,0);
	ipcbus_write_array_begin(&batch);
	ipcbus_write_view(&batch,message.value);
	ipcbus_write_array_end(&batch);
	fail_write=true;
	r=bootmgrd_efi_set_variables_from_view(&ops,0,
		ipcbus_view_root(batch.buf,batch.len,NULL));
	fail_write=false;
	if(r!=-ENOMEM||writes)printf("EFI writer: batch serialization: %d writes %u\n",r,writes);
	clean=clean&&r==-ENOMEM&&writes==0;
	ipcbus_writer_fini(&batch);
	fail_write=true;
	r=bootmgrd_efi_check_variable(&message,&writer);
	fail_write=false;
	if(r!=-ENOMEM||writer.buf||writer.offs!=writer.inline_offs)
		printf("EFI writer: serialization failure: %d\n",r);
	clean=clean&&r==-ENOMEM&&!writer.buf&&writer.offs==writer.inline_offs;
	ipcbus_writer_fini(&writer);
	ipcbus_writer_fini(&request);
	puts(clean?"EFI writer error: passed":"EFI writer error: FAIL");
	return clean?0:1;
}

int main(void){
	return writer_test();
}
