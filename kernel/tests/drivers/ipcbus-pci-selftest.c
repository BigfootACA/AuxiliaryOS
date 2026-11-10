/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-pci-test"
#include<kernel/tests/ipcbus-wait.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/pci/pci.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;
static uint8_t property_value[8192];
static uint8_t reply[512];
static uint8_t request_data[128];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int config_call(ipcbus_kconn*conn,const char*path,int64_t offset,
	int64_t width,int64_t count,size_t*out_len){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int32_t status=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset");ipcbus_write_int(&w,offset);
	ipcbus_write_key(&w,"width");ipcbus_write_int(&w,width);
	if(count>=0){
		ipcbus_write_key(&w,"count");ipcbus_write_int(&w,count);
	}
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r&&length<=sizeof(request_data)){
		memcpy(request_data,data,length);
		data=request_data;
	}
	if(!r)r=selftest_wait_call(conn,path,"ReadConfig",data,length,reply,
		sizeof(reply),out_len,&status,0);
	ipcbus_writer_fini(&w);
	if(!r&&!status&&out_len){
		ipcbus_view v=ipcbus_view_root(reply,*out_len,NULL);
		const uint8_t*blob;
		size_t blob_len=0;
		if((blob=ipcbus_view_blob(v,&blob_len)))*out_len=blob_len;
	}
	return r?:status<0?-status:0;
}

static int claim_call(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length,out=0;
	int32_t status=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=selftest_wait_call(conn,path,"Claim",data,length,reply,
		sizeof(reply),&out,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status<0?-status:0;
}

static int ipcbus_pci_selftest(void){
	pci_dev*dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,NULL);
	ipcbus_kconn*conn=NULL;
	ipcbus_view value;
	char path[160];
	int64_t number;
	size_t length=0;
	passed=failed=0;
	if(!check(dev&&dev->bus&&dev->bus->domain,
	   "find a PCI function"))goto out;
	if(snprintf(path,sizeof(path),"/kernel/pci/%04x/%02x/%02x.%x",
	   dev->bus->domain->number,dev->bus->number,PCI_SLOT(dev->devfn),
	   PCI_FUNC(dev->devfn))>=(int)sizeof(path)){
		check(false,"format the PCI object path");
		goto out;
	}
	if(!check(!get(path,"Info",&value),"read PCI Info"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"domain"),&number)&&
		number==dev->bus->domain->number,"Info reports the domain");
	check(ipcbus_view_int(ipcbus_view_get(value,"bus"),&number)&&
		number==dev->bus->number,"Info reports the bus");
	check(ipcbus_view_int(ipcbus_view_get(value,"vendor"),&number)&&
		number==dev->vendor,"Info reports the vendor");
	check(ipcbus_view_int(ipcbus_view_get(value,"product"),&number)&&
		number==dev->device,"Info reports the product");
	if(!check(!get(path,"Bars",&value),"read PCI Bars"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"count"),&number)&&
		number>=0,"Bars reports a count");
	if(!check(!get(path,"Link",&value),"read PCI Link"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP&&
		ipcbus_view_get(value,"speed_mtps").at,
		"Link reports its speed field");
	if(!check(!get(path,"ConfigSize",&value),"read PCI ConfigSize"))goto out;
	check(ipcbus_view_int(value,&number)&&number==dev->cfg_size,
		"ConfigSize reports the configuration space size");
	if(!check(!get(path,"MarginCapabilities",&value),
	   "read PCI MarginCapabilities"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP&&
		ipcbus_view_get(value,"present").at,
		"MarginCapabilities reports presence");
	if(!check(!get(path,"Capabilities",&value),"read PCI Capabilities"))
		goto out;
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	if(!check(!config_call(conn,path,0,4,1,&length)&&length==4,
	   "ReadConfig returns one dword"))goto out;
	if(!check(!config_call(conn,path,0,1,4,&length)&&length==4,
	   "ReadConfig returns four bytes"))goto out;
	check(config_call(conn,path,0,3,1,&length)==ERANGE,
		"ReadConfig rejects an invalid width");
	check(config_call(conn,path,dev->cfg_size,1,1,&length)==ERANGE,
		"ReadConfig rejects an out-of-range offset");
	check(config_call(conn,path,1,2,1,&length)==ERANGE,
		"ReadConfig rejects a misaligned access");
	if(dev->driver||(dev->class>>16)==0x06)
		check(claim_call(conn,path)==EBUSY,
			"Claim rejects a bound or bridge function");
out:
	if(conn)ipcbus_kconn_destroy(conn);
	log_info("IPCBUS PCI self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_pci_functions,"ipcbus-pci",
	"IPCBUS PCI discovery and configuration access",
	ipcbus_pci_selftest,SELFTEST_DEFAULT);
