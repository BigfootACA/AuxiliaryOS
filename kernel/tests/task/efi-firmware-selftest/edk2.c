/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"firmware-test-private.h"
#include"../../../uefi/execution/execution-private.h"
#include<kernel/fs/filesystem.h>

static int section_read(void*context,uint64_t offset,void*data,size_t size){
	efi_fv_section*section=context;
	if(offset>section->size||size>section->size-offset)return EIO;
	memcpy(data,(uint8_t*)section->data+offset,size);
	return 0;
}

static void release(void*data){
	efi_domain_unref(data);
}

static void execute_section(efi_fv_section*section){
	const char*path="/efi-fv-extracted.efi";
	file*writer=NULL,*f=NULL;
	efi_domain*domain=NULL;
	if(!efi_firmware_check(
		!file_open_mode(NULL,&writer,path,FILE_RW|FILE_CREATE|FILE_EXCL,0700),
		"create exclusive guest file for the actual extracted PE bytes"
	))return;
	if(!efi_firmware_check(!file_pwrite(writer,0,section->data,section->size),"write the extracted section rather than reopening the original EFI fixture"))goto done;
	if(!efi_firmware_check(!file_open(NULL,&f,path,FILE_ROX),"reopen the extracted PE without write access"))goto done;
	/* Like Linux, exec returns ETXTBSY while any writer is open. */
	file_unref(writer);
	writer=NULL;
	domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_firmware_check(domain&&!efi_execution_tables_create(domain),"prepare an isolated Runtime for an extracted FV application"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-fv-child",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!efi_firmware_check(child!=NULL,"load extracted native EFI through the ordinary execution handler"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		efi_firmware_check(false,"start extracted native EFI");
		user_task_discard(child);
	}else{
		int code=-1;
		efi_firmware_check(
			!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"extracted PE executes real BootServices and console stubs then returns successfully"
		);
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	efi_firmware_check(before.free_pages==after.free_pages,"extracted App return restores exact Runtime allocation baseline");
done:
	if(domain){
		(void)efi_domain_terminate(domain);
		efi_domain_info info={0};
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&info);
				if(info.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		efi_firmware_check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"extracted fixture Runtime teardown releases all physical backing");
		efi_domain_unref(domain);
	}
	efi_firmware_check(!file_remove(f?:writer),"remove only the fixture file created by this test");
	file_unref(f);
	file_unref(writer);
}

void efi_firmware_edk2_tests(void){
	file*f=NULL;
	void*data=NULL;
	size_t size=0;
	efi_fv_view view={0};
	efi_fv_section section={0};
	if(!efi_firmware_check(!file_open(NULL,&f,"/efi/fv-sample.fv",FILE_READ),"open actual EDK2 GenFv firmware volume"))goto done;
	if(!efi_firmware_check(!file_get_size(f,&size)&&size<=EFI_FV_BYTES_LIMIT,"bound the generated FV fixture size"))goto done;
	data=malloc(size);
	if(!efi_firmware_check(data&&!file_pread(f,0,data,size),"read actual packed FV fixture without substituting handcrafted data"))goto done;
	if(!efi_firmware_check(
		efi_fv_view_create(data,size,&view)==EFI_SUCCESS&&view.count==1&&view.named,
		"parse real GenSec/GenFfs/GenFv output and extension header"
	))goto done;
	const efi_fv_file*entry=efi_fv_file_find(&view,&efi_firmware_fixture_guid);
	if(!efi_firmware_check(entry&&entry->type==EFI_FV_FILE_APPLICATION,"discover the actual application FFS file by GUID"))goto done;
	if(!efi_firmware_check(
		efi_fv_section_find(&view,entry,EFI_SECTION_USER_INTERFACE,0,NULL,NULL,&section)==EFI_SUCCESS&&
		section.size==sizeof(L"Firmware volume fixture")&&!memcmp(section.data,L"Firmware volume fixture",section.size),
		"read real upstream-generated UTF16 UI section after nested PE encapsulation"
	))goto done;
	efi_fv_section_free(&section);
	if(!efi_firmware_check(
		efi_fv_section_find(&view,entry,EFI_SECTION_PE32,0,NULL,NULL,&section)==EFI_SUCCESS,
		"extract a real executable through an upstream PI_NONE compression section"
	))goto done;
	pe_reader reader={.read=section_read,.context=&section,.size=section.size};
	pe_image image={0};
	bool valid=!pe_image_parse(&reader,&image);
	efi_firmware_check(valid&&image.subsystem==SUBSYS_EFI_APP,"extracted section has the correct ARM64 EFI PE/COFF ABI");
	pe_image_close(&image);
	efi_fv_view_free(&view);
	free(data);
	data=NULL;
	if(valid)execute_section(&section);
done:
	efi_fv_section_free(&section);
	efi_fv_view_free(&view);
	free(data);
	file_unref(f);
}
