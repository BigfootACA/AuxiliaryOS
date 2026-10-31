/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../bootmgrd.h"
#include<efi/efi_types.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

#define TEST_PATH "/test/bootmgr"
#define TEST_DEVICES "/test/bootmgr-devices"
#define TEST_STEPS 50U

static const uint8_t global_guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
	0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};

static unsigned failures;
/* Disks the fake scan finds, one entry each. */
static unsigned disks;
static char set_variable[32];
static bootmgrd server;
static int client=-1;
static int devices=-1;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int fake_scan(bootmenu_list*list){
	for(unsigned index=0;index<disks;index++){
		bootmenu_entry*entry=bootmenu_list_add(list);
		if(!entry)return -1;
		snprintf(entry->id,sizeof(entry->id),"disk%u",index);
		snprintf(entry->title,sizeof(entry->title),"Disk %u",index);
		snprintf(entry->detail,sizeof(entry->detail),"vd%c1 /EFI/BOOT/BOOTAA64.EFI",'a'+(char)index);
		strlcpy(entry->backend,"uefi",sizeof(entry->backend));
		strlcpy(entry->icon,"distributor-logo-debian",sizeof(entry->icon));
		snprintf(entry->path,sizeof(entry->path),"/fake/disk%u",index);
		entry->action=BOOTMENU_ACTION_EFI;
	}
	return 0;
}

/* Runs in the child: disk1 cannot be started, the others return a status. */
static int fake_boot(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status){
	if(!strcmp(entry->id,"disk1")){
		errno=EIO;
		return -1;
	}
	*exit_code=7;
	*status=UINT64_C(0x800000000000000e);
	return 0;
}

static int fake_variables(int bus,ipcbus_writer*writer){
	static const uint8_t guid[16]={0};
	(void)bus;
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Variables");
	ipcbus_write_array_begin(writer);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,"TestVar");
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,guid,sizeof(guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"Data");
	ipcbus_write_blob(writer,"test",4);
	ipcbus_write_map_end(writer);
	ipcbus_write_array_end(writer);
	ipcbus_write_key(writer,"StorageUsed");
	ipcbus_write_int(writer,4);
	ipcbus_write_map_end(writer);
	return writer->error?-1:0;
}

static int fake_set_variable(int bus,const ipcbus_message*message,ipcbus_writer*writer){
	const char*name=ipcbus_view_string(ipcbus_view_get(message->value,"Name"),NULL);
	(void)bus;(void)writer;
	if(!name)return -EINVAL;
	snprintf(set_variable,sizeof(set_variable),"%s",name);
	return 0;
}

static const bootmgrd_ops fake_ops={
	.scan=fake_scan,
	.boot=fake_boot,
	.efi_variables=fake_variables,
	.efi_set_variable=fake_set_variable,
	.devices=TEST_DEVICES,
};

static int set_devices(int64_t generation){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_int(&writer,generation);
	if(devices<0)result=devices=ipcbus_create_property_writer(
		client,TEST_DEVICES,BOOTMGRD_DEVICES_NAME,IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	else result=ipcbus_property_set_writer(devices,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-1:0;
}

/* What the daemon publishes now, read as the Boot Menu reads it. */
static int read_entries(bootmenu_list*list,uint64_t*generation){
	ipcbus_result result={0};
	int r;
	bootmenu_list_clear(list);
	if(ipcbus_read_property(client,TEST_PATH,BOOTMGR_ENTRIES,&result)<0)return -1;
	r=bootmenu_wire_read(result.value,generation,list);
	ipcbus_result_release(client,&result);
	return r;
}

/* Steps the daemon until its entries reach generation, or it gives up. */
static uint64_t wait_generation(uint64_t wanted){
	for(unsigned step=0;step<TEST_STEPS&&server.generation<wanted;step++)(void)bootmgrd_step(&server,20);
	return server.generation;
}

typedef struct call_reply{
	bool done;
	int32_t status;
	int64_t exit_code;
	int64_t efi_status;
	char variable[32];
}call_reply;

static void on_reply(int bus,int async,const ipcbus_message*message,void*userdata){
	call_reply*reply=userdata;
	(void)bus,(void)async;
	reply->done=true;
	reply->status=message->error?-message->error:message->status;
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"exit_code"),&reply->exit_code);
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"status"),&reply->efi_status);
	ipcbus_view variables=ipcbus_view_get(message->value,"Variables");
	const char*name=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(variables,0),"Name"),NULL);
	if(name)snprintf(reply->variable,sizeof(reply->variable),"%s",name);
}

/* Calls a method of the daemon and runs both ends until it answers. */
static call_reply call(const char*method,const char*id){
	call_reply reply={0};
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	if(id){
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"id");
		ipcbus_write_string(&writer,id);
		ipcbus_write_map_end(&writer);
	}
	r=ipcbus_call_method_async_writer(client,TEST_PATH,method,&writer,0,on_reply,&reply);
	ipcbus_writer_fini(&writer);
	if(r<0){
		reply.done=true,reply.status=-errno;
		return reply;
	}
	for(unsigned step=0;step<TEST_STEPS*4U&&!reply.done;step++){
		(void)bootmgrd_step(&server,20);
		(void)ipcbus_poll(client,0);
	}
	return reply;
}

typedef struct efi_write{
	const char*name;
	const void*guid;
	size_t guid_len;
	const void*data;
	size_t data_len;
	int64_t attributes;
	bool has_attributes,data_null,data_string,no_data,extra,duplicate;
}efi_write;

static call_reply set_efi(const efi_write*write){
	call_reply reply={0};
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(write->name){
		ipcbus_write_key(&writer,"Name");
		ipcbus_write_string(&writer,write->name);
	}
	if(write->guid){
		ipcbus_write_key(&writer,"Guid");
		ipcbus_write_blob(&writer,write->guid,write->guid_len);
	}
	if(write->has_attributes){
		ipcbus_write_key(&writer,"Attributes");
		ipcbus_write_int(&writer,write->attributes);
	}
	if(write->data_string){
		ipcbus_write_key(&writer,"Data");
		ipcbus_write_string(&writer,"value");
	}else if(write->data_null){
		ipcbus_write_key(&writer,"Data");
		ipcbus_write_null(&writer);
	}else if(!write->no_data){
		ipcbus_write_key(&writer,"Data");
		ipcbus_write_blob(&writer,write->data,write->data_len);
	}
	if(write->duplicate){
		ipcbus_write_key(&writer,"Name");
		ipcbus_write_string(&writer,write->name);
	}
	if(write->extra){
		ipcbus_write_key(&writer,"Extra");
		ipcbus_write_int(&writer,1);
	}
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_async_writer(client,TEST_PATH,"EfiSetVariable",&writer,0,on_reply,&reply);
	ipcbus_writer_fini(&writer);
	if(r<0)reply.done=true,reply.status=-errno;
	for(unsigned step=0;step<TEST_STEPS*4U&&!reply.done;step++){
		(void)bootmgrd_step(&server,20);
		(void)ipcbus_poll(client,0);
	}
	return reply;
}

static void rejected(const efi_write*write,int status,const char*what){
	call_reply reply;
	set_variable[0]=0;
	reply=set_efi(write);
	if(!reply.done||reply.status!=status||set_variable[0])
		printf("  %s: done %d, status %d, forwarded %s\n",what,reply.done,
			reply.status,set_variable[0]?set_variable:"nothing");
	check(reply.done&&reply.status==status&&!set_variable[0],what);
}

static void test_entries(void){
	bootmenu_list list={0};
	uint64_t generation=0;
	disks=1;
	check(set_devices(1)==0,"the test counts its own devices");
	check(bootmgrd_open(&server,TEST_PATH,&fake_ops)==0,"the daemon serves once its first scan is done");
	check(read_entries(&list,&generation)==0&&generation==1&&list.count==1,"the first scan is published");
	if(list.count==1)check(
		!strcmp(list.entries[0].id,"disk0")&&!strcmp(list.entries[0].title,"Disk 0")&&
		!strcmp(list.entries[0].icon,"distributor-logo-debian")&&!strcmp(list.entries[0].backend,"uefi")&&
		list.entries[0].action==BOOTMENU_ACTION_EFI&&!list.entries[0].path[0],
		"an entry carries what a menu shows of it, and not its image's path"
	);
	disks=2;
	check(set_devices(2)==0&&wait_generation(2)==2,"a device coming makes it scan again");
	check(read_entries(&list,&generation)==0&&generation==2&&list.count==2,"what the new scan found is published");
	check(set_devices(3)==0&&!bootmgrd_step(&server,20)&&!bootmgrd_step(&server,20)&&server.generation==2&&
		!server.rescan,"a scan that finds the same entries publishes nothing new");
	disks=0;
	check(call("Rescan",NULL).status==0&&server.generation==3&&read_entries(&list,&generation)==0&&!list.count,
		"Rescan scans when asked");
	disks=2;
	(void)call("Rescan",NULL);
	bootmenu_list_clear(&list);
}

static void test_boot(void){
	ipcbus_result result={0};
	uid_t saved;
	call_reply reply=call("Boot","disk0");
	check(reply.done&&reply.status==0&&reply.exit_code==7&&(uint64_t)reply.efi_status==UINT64_C(0x800000000000000e),
		"Boot answers with what the image returned");
	check(!server.child&&server.child_pipe<0,"the child that started it is gone");
	reply=call("Boot","disk1");
	check(reply.done&&reply.status==-EIO,"an image that cannot start answers with why");
	reply=call("Boot","missing");
	check(reply.done&&reply.status==-ENOENT,"an id nobody found is not found");
	reply=call("Boot",NULL);
	check(reply.done&&reply.status==-EINVAL,"Boot needs an id");
	check(ipcbus_read_property(client,TEST_PATH,"Runtimes",&result)==0&&
		ipcbus_view_type(result.value)==IPCBUS_TYPE_ARRAY,"bootmgrd publishes EFI runtimes for the menu");
	ipcbus_result_release(client,&result);
	saved=geteuid();
	check(!seteuid(65534),"a boot menu can run as an unprivileged user");
	reply=call("Boot","disk0");
	check(reply.done&&reply.status==0&&reply.exit_code==7,
		"an unprivileged menu starts an entry through bootmgrd");
	check(!seteuid(saved),"and the test returns to its own user");
}

static void test_efi_api(void){
	static const uint8_t other_guid[16]={1};
	static uint8_t large[64U*1024U+1U];
	static char long_name[257]={"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"};
	efi_write write={
		.name="Boot0000",.guid=global_guid,.guid_len=sizeof(global_guid),
		.data="value",.data_len=5,.attributes=7,.has_attributes=true,
	};
	call_reply reply=call("EfiVariables",NULL);
	uid_t saved;
	check(reply.done&&reply.status==0&&!strcmp(reply.variable,"TestVar"),
		"bootmgrd forwards the EFI variable inventory");
	set_variable[0]=0;
	reply=set_efi(&write);
	check(reply.done&&reply.status==0&&!strcmp(set_variable,"Boot0000"),
		"bootmgrd forwards a valid EFI boot variable write");

	write.name="ChosenVar";
	rejected(&write,-EACCES,"a variable outside the boot policy is refused");
	write.name=NULL;
	rejected(&write,-EINVAL,"a missing variable name is refused");
	write.name="";
	rejected(&write,-EINVAL,"an empty variable name is refused");
	write.name=long_name;
	rejected(&write,-EINVAL,"an oversized variable name is refused");
	write.name="Boot0001";
	write.guid_len=15;
	rejected(&write,-EINVAL,"a malformed GUID is refused");
	write.guid_len=sizeof(global_guid);
	write.guid=NULL;
	rejected(&write,-EINVAL,"a missing GUID is refused");
	write.guid=other_guid;
	rejected(&write,-EACCES,"a GUID outside the boot namespace is refused");
	write.guid=global_guid;
	write.attributes=0x80;
	rejected(&write,-EINVAL,"unknown attribute bits are refused");
	write.attributes=7|0x20;
	rejected(&write,-EACCES,"authenticated writes are refused");
	write.attributes=7;
	write.has_attributes=false;
	rejected(&write,-EINVAL,"missing attributes are refused");
	write.has_attributes=true;
	write.attributes=EFI_VARIABLE_RUNTIME_ACCESS;
	rejected(&write,-EINVAL,"runtime access without boot service access is refused");
	write.attributes=EFI_VARIABLE_NON_VOLATILE;
	rejected(&write,-EINVAL,"a non-delete write without boot service access is refused");
	write.attributes=7;
	write.data_string=true;
	rejected(&write,-EINVAL,"a non-blob value is refused");
	write.data_string=false;
	write.data=large;
	write.data_len=sizeof(large);
	rejected(&write,-EINVAL,"oversized variable data is refused");
	write.data="value";
	write.data_len=5;
	write.no_data=true;
	rejected(&write,-EINVAL,"a missing data value is refused");
	write.no_data=false;
	write.duplicate=true;
	rejected(&write,-EEXIST,"a duplicate request key is refused");
	write.duplicate=false;
	write.extra=true;
	rejected(&write,-EINVAL,"an unknown request key is refused");
	write.extra=false;

	saved=geteuid();
	check(!seteuid(65534),"a boot menu can read EFI variables as an unprivileged user");
	reply=call("EfiVariables",NULL);
	check(reply.done&&reply.status==0&&!strcmp(reply.variable,"TestVar"),
		"an unprivileged menu reads EFI variables through bootmgrd");
	write.name="Boot0001";
	set_variable[0]=0;
	reply=set_efi(&write);
	check(reply.done&&reply.status==-EACCES&&!set_variable[0],
		"only root may write EFI variables through bootmgrd");
	check(!seteuid(saved),"and the test returns to its own user");
}

int main(void){
	if((client=ipcbus_create())<0){
		printf("FAIL: open a bus: %s\n",strerror(errno));
		return 1;
	}
	test_entries();
	test_boot();
	test_efi_api();
	bootmgrd_close(&server);
	(void)ipcbus_destroy(client);
	if(failures){
		printf("bootmgrd selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("bootmgrd selftest: all checks passed");
	return 0;
}
