/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<aux/efi.h>
#include<ipcbus.h>
#include<assert.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static ipcbus_writer response;
static const uint16_t payload[]={'E','x','i','t',0};
static size_t payload_size=sizeof(payload);

static void integer(const char*key,uint64_t value){
	ipcbus_write_key(&response,key);
	ipcbus_write_int(&response,(int64_t)value);
}

int ipcbus_call_method_writer(int bus,const char*path,const char*method,ipcbus_writer*request,ipcbus_result*result){
	(void)bus;
	(void)request;
	assert(!strcmp(path,AUX_EFI_BUS_PATH)&&!strcmp(method,"Run"));
	ipcbus_writer_init(&response,NULL,0);
	ipcbus_write_map_begin(&response);
	integer("id",7);
	integer("generation",3);
	integer("status",UINT64_C(0x8000000000000015));
	integer("exit_code",1);
	ipcbus_write_key(&response,"status_valid");
	ipcbus_write_bool(&response,true);
	integer("exit_data_size",payload_size);
	ipcbus_write_key(&response,"exit_data");
	ipcbus_write_blob(&response,payload,payload_size);
	ipcbus_write_map_end(&response);
	const void*data;
	size_t length;
	assert(!ipcbus_writer_finish(&response,&data,&length));
	result->value=ipcbus_view_root(data,length,NULL);
	return 0;
}

void ipcbus_result_release(int bus,ipcbus_result*result){
	(void)bus;
	(void)result;
	ipcbus_writer_fini(&response);
}

int main(void){
	aux_efi_run_request request={.path="/efi/app.efi"};
	assert(!aux_efi_run(1,&request));
	assert(request.id==7&&request.generation==3);
	assert(request.status==UINT64_C(0x8000000000000015));
	assert(request.status_valid&&request.exit_code==1);
	assert(request.exit_data_size==sizeof(payload));
	assert(!memcmp(request.exit_data,payload,sizeof(payload)));
	payload_size=0;
	assert(!aux_efi_run(1,&request));
	assert(request.exit_data_size==0);
	puts("PASS: EFI client copies ExitData bytes and length, including empty results");
	return 0;
}
