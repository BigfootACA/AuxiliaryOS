/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"../bootmgrd.h"
#include<efi/efi_types.h>
#include<efi/boot-variable.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<unistd.h>

#define TEST_PATH "/test/bootmgr"
#define TEST_DEVICES "/test/bootmgr-devices"
#define TEST_EFI "/test/bootmgr-efi"

static const uint8_t global_guid[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
	0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
static const uint8_t load_option[]={1,0,0,0,4,0,0,0,0x7f,0xff,4,0};

static unsigned failures;
/* Disks the fake scan finds, one entry each. */
static unsigned disks;
/* The backend runs in the daemon's child, so its calls are counted across the fork. */
static unsigned*boot_calls;
static char set_variable[32];
static int64_t set_attributes;
static char set_data[16];
static size_t set_data_len;
static unsigned set_calls;
static unsigned set_failure;
static char set_names[32][16];
static unsigned set_names_count;
static bootmgrd server;
static int client=-1;
static int devices=-1;
static int runtimes=-1;
static int efi_changed=-1;

static void check(bool condition,const char*message){
	if(condition){printf("PASS: %s\n",message);return;}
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
	(*boot_calls)++;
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
	ipcbus_write_string(writer,"Boot0000");
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,global_guid,sizeof(global_guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"Data");
	ipcbus_write_blob(writer,"secret",6);
	ipcbus_write_map_end(writer);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,"BootOrder");
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,global_guid,sizeof(global_guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"Data");
	ipcbus_write_blob(writer,"0000",4);
	ipcbus_write_map_end(writer);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,"VendorVar");
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,global_guid,sizeof(global_guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"Data");
	ipcbus_write_blob(writer,"vendorsecret",12);
	ipcbus_write_map_end(writer);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,"Boot0001");
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,guid,sizeof(guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"Data");
	ipcbus_write_blob(writer,"othersecret",11);
	ipcbus_write_map_end(writer);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"Name");
	ipcbus_write_string(writer,"TestVar");
	ipcbus_write_key(writer,"Guid");
	ipcbus_write_blob(writer,guid,sizeof(guid));
	ipcbus_write_key(writer,"Attributes");
	ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"Data");
	ipcbus_write_blob(writer,"vendorsecret",12);
	ipcbus_write_map_end(writer);
	ipcbus_write_array_end(writer);
	ipcbus_write_key(writer,"StorageUsed");
	ipcbus_write_int(writer,4);
	ipcbus_write_map_end(writer);
	return writer->error?-1:0;
}

static int fake_set_variable(int bus,ipcbus_writer*writer){
	const void*data;
	ipcbus_view value=ipcbus_view_root(writer->buf,writer->len,NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(value,"Name"),NULL);
	(void)bus;(void)writer;
	set_calls++;
	if(set_calls==set_failure)return -EIO;
	if(!name)return -EINVAL;
	if(set_names_count<32U)
		snprintf(set_names[set_names_count++],sizeof(set_names[0]),"%s",name);
	snprintf(set_variable,sizeof(set_variable),"%s",name);
	(void)ipcbus_view_int(ipcbus_view_get(value,"Attributes"),&set_attributes);
	data=ipcbus_view_blob(ipcbus_view_get(value,"Data"),&set_data_len);
	if(data)memcpy(set_data,data,MIN(set_data_len,sizeof(set_data)));
	return 0;
}

static const bootmgrd_ops fake_ops={
	.scan=fake_scan,
	.boot=fake_boot,
	.efi_variables=fake_variables,
	.efi_set_variable=fake_set_variable,
	.efi=TEST_EFI,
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

static int set_runtimes(int64_t state){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,2);
	ipcbus_write_key(&writer,"physical_start");
	ipcbus_write_int(&writer,0x100000);
	ipcbus_write_key(&writer,"pages");
	ipcbus_write_int(&writer,8);
	ipcbus_write_key(&writer,"free_pages");
	ipcbus_write_int(&writer,4);
	ipcbus_write_key(&writer,"memory_generation");
	ipcbus_write_int(&writer,3);
	ipcbus_write_key(&writer,"state");
	ipcbus_write_int(&writer,state);
	ipcbus_write_key(&writer,"execution");
	ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	if(runtimes<0)result=runtimes=ipcbus_create_property_writer(
		client,TEST_EFI,"Runtimes",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	else result=ipcbus_property_set_writer(runtimes,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-1:0;
}

/* The runtime list bootmgrd shares with the menu, without the kernel's private fields. */
static bool runtime_summary(int64_t *state,ipcbus_result *result){
	ipcbus_view item;
	int64_t id,generation,execution;
	if(ipcbus_read_property(client,TEST_PATH,"Runtimes",result)<0)return false;
	if(ipcbus_view_type(result->value)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(result->value)!=1)return false;
	item=ipcbus_view_at(result->value,0);
	if(!ipcbus_view_int(ipcbus_view_get(item,"id"),&id)||
	   !ipcbus_view_int(ipcbus_view_get(item,"generation"),&generation)||
	   !ipcbus_view_int(ipcbus_view_get(item,"execution"),&execution)||
	   !ipcbus_view_int(ipcbus_view_get(item,"state"),state))return false;
	return !ipcbus_view_get(item,"physical_start").at&&!ipcbus_view_get(item,"pages").at&&
		!ipcbus_view_get(item,"free_pages").at&&!ipcbus_view_get(item,"memory_generation").at;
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

/* Steps the daemon until its entries reach generation. */
static uint64_t wait_generation(uint64_t wanted){
	test_wait_while(server.generation<wanted)if(bootmgrd_step(&server,-1)<0)break;
	return server.generation;
}

typedef struct call_reply{
	bool done;
	int32_t status;
	int64_t exit_code;
	int64_t efi_status;
	char variable[32];
	size_t variable_count;
	bool variable_data;
	bool vendor_variable;
	bool partial_write;
}call_reply;

static void on_reply(int bus,int async,const ipcbus_message*message,void*userdata){
	call_reply*reply=userdata;
	(void)bus,(void)async;
	reply->done=true;
	reply->status=message->error?-message->error:message->status;
	const char*error_name=ipcbus_error_name(message->value,message->flags,NULL);
	reply->partial_write=error_name&&
		!strcmp(error_name,"org.auxiliaryos.bootmgr.Error.PartialWrite");
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"exit_code"),&reply->exit_code);
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"status"),&reply->efi_status);
	ipcbus_view variables=ipcbus_view_get(message->value,"Variables");
	const char*name=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(variables,0),"Name"),NULL);
	if(name)snprintf(reply->variable,sizeof(reply->variable),"%s",name);
	reply->variable_count=ipcbus_view_count(variables);
	for(size_t i=0;i<ipcbus_view_count(variables);i++){
		ipcbus_view item=ipcbus_view_at(variables,i);
		const char*item_name=ipcbus_view_string(ipcbus_view_get(item,"Name"),NULL);
		if(ipcbus_view_get(item,"Data").at)reply->variable_data=true;
		if(item_name&&(!strcmp(item_name,"TestVar")||!strcmp(item_name,"VendorVar")))
			reply->vendor_variable=true;
	}
}

static bool drop_to(gid_t gid,bool group_member){
	gid_t groups[1]={gid};
	return !setgroups(group_member?1U:0U,groups)&&
		!setgid(group_member?gid:(gid_t)65534)&&!seteuid(65534);
}

static bool restore_root(void){
	return !seteuid(0)&&!setgid(0)&&!setgroups(0,NULL);
}

static bool read_dma_handoff(const char*path,char mode[9]){
	ipcbus_result result={0};
	const char*text;
	size_t length;
	if(ipcbus_read_property(client,path,"DmaHandoff",&result)<0)return false;
	text=ipcbus_view_string(result.value,&length);
	bool valid=text&&length<9;
	if(valid){
		memcpy(mode,text,length);
		mode[length]=0;
	}
	ipcbus_result_release(client,&result);
	return valid;
}

static int write_dma_handoff(const char*path,const char*mode){
	ipcbus_value*value=mode?ipcbus_value_string(mode):ipcbus_value_int(1);
	if(!value)return -1;
	int r=ipcbus_write_property(client,path,"DmaHandoff",value);
	int saved=errno;
	ipcbus_value_free(value);
	errno=saved;
	return r;
}

static void test_kernel_dma_handoff(void){
	const char*path="/kernel/efi";
	char initial[9],mode[9];
	if(!read_dma_handoff(path,initial)){
		check(false,"read the kernel DMA handoff mode");
		return;
	}
	check(!strcmp(initial,"unmap")||!strcmp(initial,"identity"),"read a valid initial DMA handoff mode");
	printf("bootmgrd selftest: initial DMA handoff %s\n",initial);
	aux_efi_run_request request={
		.id=1,.path="/no-such-dma-handoff-test.efi",
		.dma_handoff=!strcmp(initial,"identity")?AUX_EFI_DMA_HANDOFF_UNMAP:AUX_EFI_DMA_HANDOFF_IDENTITY,
	};
	check(aux_efi_run(client,&request)<0&&errno==ENOENT,"an EFI run accepts the scoped DMA mode");
	check(read_dma_handoff(path,mode)&&!strcmp(mode,initial),"a failed EFI run keeps the global DMA mode");
	check(write_dma_handoff(path,"identity")==0&&read_dma_handoff(path,mode)&&!strcmp(mode,"identity"),
		"root can select identity DMA handoff");
	check(write_dma_handoff(path,"unmapped")<0&&errno==EINVAL,"reject an unknown DMA handoff mode");
	check(write_dma_handoff(path,NULL)<0&&errno==EINVAL,"reject a nonstring DMA handoff mode");
	check(read_dma_handoff(path,mode)&&!strcmp(mode,"identity"),"rejected writes leave the mode intact");
	bool dropped=drop_to(BOOTMGRD_BOOT_GID,true);
	check(dropped,"drop to the boot group for the DMA handoff permission test");
	if(dropped){
		check(read_dma_handoff(path,mode)&&!strcmp(mode,"identity"),"unprivileged callers can read the DMA mode");
		check(write_dma_handoff(path,"unmap")<0&&errno==EACCES,"only root can change the DMA mode");
	}
	check(restore_root(),"restore root after testing DMA handoff permissions");
	check(write_dma_handoff(path,"unmap")==0&&read_dma_handoff(path,mode)&&!strcmp(mode,"unmap"),
		"root can select unmapped DMA handoff");
}

static bool group_identity(bool primary,bool supplementary){
	gid_t group=BOOTMGRD_BOOT_GID;
	return !setgroups(supplementary?1U:0U,&group)&&
		!setgid(primary?group:(gid_t)65534)&&!seteuid(65534);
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
	test_wait_while(!reply.done){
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
	test_wait_while(!reply.done){
		(void)bootmgrd_step(&server,20);
		(void)ipcbus_poll(client,0);
	}
	return reply;
}

static call_reply set_efi_batch(const efi_write*first,const efi_write*second){
	call_reply reply={0};
	const efi_write*writes[]={first,second};
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"Variables");
	ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<2;index++){
		const efi_write*write=writes[index];
		if(!write)continue;
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"Name");
		ipcbus_write_string(&writer,write->name);
		ipcbus_write_key(&writer,"Guid");
		ipcbus_write_blob(&writer,write->guid,write->guid_len);
		ipcbus_write_key(&writer,"Attributes");
		ipcbus_write_int(&writer,write->attributes);
		ipcbus_write_key(&writer,"Data");
		ipcbus_write_blob(&writer,write->data,write->data_len);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_async_writer(client,TEST_PATH,"EfiSetVariables",&writer,0,on_reply,&reply);
	ipcbus_writer_fini(&writer);
	if(r<0)reply.done=true,reply.status=-errno;
	test_wait_while(!reply.done){
		(void)bootmgrd_step(&server,20);
		(void)ipcbus_poll(client,0);
	}
	return reply;
}

static call_reply set_efi_batch_invalid(bool missing,size_t count){
	call_reply reply={0};
	ipcbus_writer writer;
	const uint8_t next[]={0,0};
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(!missing){
		ipcbus_write_key(&writer,"Variables");
		ipcbus_write_array_begin(&writer);
		for(size_t index=0;index<count;index++){
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"Name");
			ipcbus_write_string(&writer,"BootNext");
			ipcbus_write_key(&writer,"Guid");
			ipcbus_write_blob(&writer,global_guid,sizeof(global_guid));
			ipcbus_write_key(&writer,"Attributes");
			ipcbus_write_int(&writer,7);
			ipcbus_write_key(&writer,"Data");
			ipcbus_write_blob(&writer,next,sizeof(next));
			ipcbus_write_map_end(&writer);
		}
		ipcbus_write_array_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_async_writer(client,TEST_PATH,"EfiSetVariables",&writer,0,on_reply,&reply);
	ipcbus_writer_fini(&writer);
	if(r<0)reply.done=true,reply.status=-errno;
	test_wait_while(!reply.done){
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
	{
		ipcbus_result result={0};
		check(drop_to(BOOTMGRD_BOOT_GID,false),"an unprivileged process at startup");
		check(ipcbus_read_property(client,TEST_PATH,"Runtimes",&result)<0&&errno==EACCES,
			"the initial runtime summary already has the boot group permission");
		ipcbus_result_release(client,&result);
		check(restore_root(),"restore root after checking the initial permission");
	}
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
	int64_t state=0;
	uid_t saved;
	unsigned calls;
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
	check(runtime_summary(&state,&result)&&state==1,
		"bootmgrd publishes only the EFI runtime fields the menu may use");
	ipcbus_result_release(client,&result);
	check(set_runtimes(2)==0,"a runtime changes in the kernel");
	ipcbus_value*event=ipcbus_value_int(1);
	check(event&&ipcbus_send_channel(efi_changed,event)==0,"the kernel announces it");
	ipcbus_value_free(event);
	test_wait_while(state==1){
		if(bootmgrd_step(&server,0)<0)break;
		if(!runtime_summary(&state,&result))break;
		ipcbus_result_release(client,&result);
	}
	state=0;
	check(runtime_summary(&state,&result)&&state==2,"and bootmgrd refreshes what it publishes");
	ipcbus_result_release(client,&result);
	saved=geteuid();
	check(drop_to(BOOTMGRD_BOOT_GID,false),"a process outside the boot group");
	calls=*boot_calls;
	reply=call("Boot","disk0");
	check(reply.done&&reply.status==-EACCES,"cannot hand the machine to another OS");
	check(*boot_calls==calls,"and never starts an image for it");
	check(ipcbus_read_property(client,TEST_PATH,"Runtimes",&result)<0&&errno==EACCES,
		"nor read where the EFI runtime is in memory");
	check(restore_root(),"the test restores its own user");
	check(drop_to(BOOTMGRD_BOOT_GID,true),"a member of the boot group");
	reply=call("Boot","disk0");
	check(reply.done&&reply.status==0&&reply.exit_code==7,
		"starts an entry through bootmgrd without /kernel/efi");
	check(*boot_calls==calls+1,"and starts it exactly once");
	check(runtime_summary(&state,&result)&&state==2,"and sees the runtimes it may use");
	ipcbus_result_release(client,&result);
	check(restore_root(),"the test returns to its own user");
	(void)saved;
}

static void test_malformed_runtime(void){
	ipcbus_writer raw,filtered;
	ipcbus_writer_init(&raw,NULL,0);
	ipcbus_write_array_begin(&raw);
	for(unsigned i=0;i<2;i++){
		ipcbus_write_map_begin(&raw);
		ipcbus_write_key(&raw,"id");ipcbus_write_int(&raw,i);
		if(!i){
			ipcbus_write_key(&raw,"generation");ipcbus_write_int(&raw,1);
			ipcbus_write_key(&raw,"state");ipcbus_write_int(&raw,1);
			ipcbus_write_key(&raw,"execution");ipcbus_write_int(&raw,1);
		}
		ipcbus_write_map_end(&raw);
	}
	ipcbus_write_array_end(&raw);
	check(!ipcbus_property_set_writer(runtimes,&raw),
		"publish a malformed runtime after a valid entry");
	ipcbus_writer_fini(&raw);
	ipcbus_writer_init(&filtered,NULL,0);
	check(bootmgrd_efi_runtimes_at(client,TEST_EFI,&filtered)==-EPROTO,
		"a malformed runtime fails the entire list instead of returning a prefix");
	ipcbus_writer_fini(&filtered);
	check(!set_runtimes(1),"restore the runtime fixture");
}

static void test_efi_api(void){
	test_malformed_runtime();
	static const uint8_t load_option[]={
		0x01,0x00,0x00,0x00,0x04,0x00,
		'X',0,0,0,
		0x7f,0xff,0x04,0x00,
	};
	static const uint8_t invalid_load_option[]={
		0x01,0x00,0x00,0x00,0x04,0x00,
		'X',0,0,0,
	};
	static const uint8_t invalid_end_node[]={
		0x01,0x00,0x00,0x00,0x04,0x00,
		'X',0,0,0,0x04,0x00,0x04,0x00,
	};
	static const uint8_t invalid_option_attributes[]={
		0x01,0x00,0x01,0x00,0x04,0x00,
		'X',0,0,0,0x7f,0xff,0x04,0x00,
	};
	static const uint8_t missing_description_end[]={
		0x01,0x00,0x00,0x00,0x04,0x00,'X',0,
	};
	static const uint8_t invalid_node_length[]={
		0x01,0x00,0x00,0x00,0x04,0x00,
		'X',0,0,0,0x7f,0xff,0xff,0xff,
	};
	static const uint8_t invalid_path_length[]={
		0x01,0x00,0x00,0x00,0xff,0xff,
		'X',0,0,0,0x7f,0xff,0x04,0x00,
	};
	static const uint8_t option_with_data[]={
		0x01,0x00,0x00,0x00,0x04,0x00,
		'X',0,0,0,0x7f,0xff,0x04,0x00,0xaa,0xbb,
	};
	static const uint8_t other_guid[16]={1};
	static uint8_t large[64U*1024U+1U];
	static char long_name[257]={"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"};
	efi_write write={
		.name="Boot0000",.guid=global_guid,.guid_len=sizeof(global_guid),
		.data=load_option,.data_len=sizeof(load_option),.attributes=7,.has_attributes=true,
	};
	call_reply reply=call("EfiVariables",NULL);
	uid_t saved;
	check(reply.done&&reply.status==0&&reply.variable_count==2&&!strcmp(reply.variable,"Boot0000")&&
		!reply.variable_data&&!reply.vendor_variable,
		"the menu sees boot variables, without vendor data or payloads");
	set_variable[0]=0;
	reply=set_efi(&write);
	if(!reply.done||reply.status||strcmp(set_variable,"Boot0000")||
	   set_attributes!=7||set_data_len!=sizeof(load_option)||
	   memcmp(set_data,load_option,sizeof(load_option)))
		printf("EFI write: done %d status %d name %s attributes %lld length %zu\n",
			reply.done,reply.status,set_variable,(long long)set_attributes,set_data_len);
	check(reply.done&&reply.status==0&&!strcmp(set_variable,"Boot0000")&&
		set_attributes==7&&set_data_len==sizeof(load_option)&&
		!memcmp(set_data,load_option,sizeof(load_option)),
		"bootmgrd forwards the validated EFI boot variable write");
	write.name="Boot0001";
	write.data=invalid_load_option;
	write.data_len=sizeof(invalid_load_option);
	rejected(&write,-EINVAL,"truncated load options are refused");
	write.data=invalid_end_node;
	write.data_len=sizeof(invalid_end_node);
	rejected(&write,-EINVAL,"a device path without an End Entire node is refused");
	write.data=invalid_option_attributes;
	write.data_len=sizeof(invalid_option_attributes);
	rejected(&write,-EINVAL,"reserved load-option attribute bits are refused");
	write.data=load_option;
	write.data_len=5;
	rejected(&write,-EINVAL,"a truncated load-option header is refused");
	write.data=missing_description_end;
	write.data_len=sizeof(missing_description_end);
	rejected(&write,-EINVAL,"an unterminated load-option description is refused");
	write.data=invalid_node_length;
	write.data_len=sizeof(invalid_node_length);
	rejected(&write,-EINVAL,"an out-of-bounds device-path node is refused");
	write.data=invalid_path_length;
	write.data_len=sizeof(invalid_path_length);
	rejected(&write,-EINVAL,"an out-of-bounds device-path list is refused");
	write.data=option_with_data;
	write.data_len=sizeof(option_with_data);
	set_calls=0;
	reply=set_efi(&write);
	check(reply.done&&reply.status==0&&set_calls==1&&
		set_data_len==sizeof(option_with_data)&&
		!memcmp(set_data,option_with_data,sizeof(option_with_data)),
		"optional data after the complete device path is preserved");
	{
		efi_write first={.name="Boot0001",.guid=global_guid,
			.guid_len=sizeof(global_guid),.data=load_option,
			.data_len=sizeof(load_option),.attributes=7,.has_attributes=true};
		efi_write second={.name="Boot0002",.guid=global_guid,
			.guid_len=sizeof(global_guid),.data="bad",.data_len=3,
			.attributes=7,.has_attributes=true};
		set_calls=0;
		reply=set_efi_batch(&first,&second);
		check(reply.done&&reply.status==-EINVAL&&set_calls==0,
			"malformed batch fails before forwarding");
		reply=set_efi_batch_invalid(true,0);
		check(reply.done&&reply.status==-EINVAL&&set_calls==0,
			"a batch without Variables is refused through IPC");
		reply=set_efi_batch_invalid(false,33);
		check(reply.done&&reply.status==-EINVAL&&set_calls==0,
			"an oversized batch is refused through IPC");
		second=first;
		second.guid=other_guid;
		reply=set_efi_batch(&first,&second);
		check(reply.done&&reply.status==-EACCES&&set_calls==0,
			"a batch preserves the policy error and writes nothing");
	}
	write.name="Boot0003";
	write.data=load_option;
	write.data_len=sizeof(load_option);
	{
		efi_write second=write;
		second.name="Boot0004";
		set_calls=0;
		set_names_count=0;
		reply=set_efi_batch(&write,&second);
		check(reply.done&&reply.status==0&&set_calls==2&&set_names_count==2&&
			!strcmp(set_names[0],"Boot0003")&&!strcmp(set_names[1],"Boot0004"),
			"valid batch writes use the same guarded backend");
		set_calls=0,set_failure=1;
		set_names_count=0;
		reply=set_efi_batch(&write,&second);
		check(reply.done&&reply.status==-EIO&&set_calls==1&&set_names_count==0,
			"failure before any batch write reports the backend error");
		set_calls=0,set_failure=2;
		set_names_count=0;
		reply=set_efi_batch(&write,&second);
		check(reply.done&&reply.status==-ENOTRECOVERABLE&&reply.partial_write&&set_calls==2&&
			set_names_count==1&&!strcmp(set_names[0],"Boot0003"),
			"backend failure after a partial batch is reported");
		set_failure=0;
	}
	write.data="bad";
	write.data_len=3;
	write.name="BootOrder";
	rejected(&write,-EINVAL,"an odd BootOrder length is refused");
	write.name="DriverOrder";
	rejected(&write,-EINVAL,"an odd DriverOrder length is refused");
	write.name="BootNext";
	rejected(&write,-EINVAL,"an invalid BootNext length is refused");
	write.name="Timeout";
	rejected(&write,-EINVAL,"an invalid Timeout length is refused");
	write.name="OsIndications";
	rejected(&write,-EINVAL,"an invalid OsIndications length is refused");
	write.name="Boot0001";
	write.data=load_option;
	write.data_len=sizeof(load_option);
	write.attributes=0;
	rejected(&write,-EINVAL,"zero attributes with nonempty data are refused");
	write.attributes=7|EFI_VARIABLE_APPEND_WRITE;
	rejected(&write,-EINVAL,"append writes bypassing payload validation are refused");
	write.attributes=7;

	write.name="ChosenVar";
	rejected(&write,-EACCES,"a variable outside the boot policy is refused");
	write.name=NULL;
	rejected(&write,-EINVAL,"a missing variable name is refused");
	write.name="";
	rejected(&write,-EINVAL,"an empty variable name is refused");
	write.name=long_name;
	rejected(&write,-EINVAL,"an oversized variable name is refused");
	write.name="Boot0001";
	write.attributes=7;
	write.name="Boot000a";
	rejected(&write,-EINVAL,"a lower-case boot variable index is refused");
	write.name="Driver00ff";
	rejected(&write,-EINVAL,"a lower-case driver variable index is refused");
	write.name="Boot0001";
	write.attributes=EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|
		EFI_VARIABLE_HARDWARE_ERROR_RECORD;
	rejected(&write,-EACCES,"hardware error records are refused");
	write.attributes=7;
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
	write.data=load_option;
	write.data_len=sizeof(load_option);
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
	check(drop_to(BOOTMGRD_BOOT_GID,false),"a process outside the boot group");
	reply=call("EfiVariables",NULL);
	check(reply.done&&reply.status==-EACCES,"cannot read the firmware variable database");
	{
		ipcbus_result direct={0};
		int r=ipcbus_call_method(client,"/kernel/efi/variables","List",NULL,&direct);
		check(r<0&&(errno==EACCES||errno==ENOENT),"and cannot reach it in the kernel itself");
		if(r>=0)ipcbus_result_release(client,&direct);
	}
	check(restore_root(),"the test restores its own user");
	check(drop_to(BOOTMGRD_BOOT_GID,true),"a member of the boot group");
	reply=call("EfiVariables",NULL);
	check(reply.done&&reply.status==0&&reply.variable_count==2&&!reply.variable_data,
		"reads the boot namespace without the variable payloads");
	write.name="Boot0001";
	set_variable[0]=0;
	set_calls=0;
	reply=set_efi_batch(&write,&write);
	check(reply.done&&reply.status==-EACCES&&!set_calls,
		"only root may write an EFI batch through bootmgrd");
	reply=set_efi(&write);
	check(reply.done&&reply.status==0&&!strcmp(set_variable,"Boot0001")&&
		set_data_len==sizeof(load_option)&&!memcmp(set_data,load_option,sizeof(load_option)),
		"the bootadmin group writes boot variables");
	check(restore_root(),"and the test returns to its own user");
	(void)saved;
}

static void test_payloads(void){
	uint8_t bytes[32];
	efi_write write={.name="Boot1234",.guid=global_guid,.guid_len=16,
		.data=bytes,.attributes=7,.has_attributes=true};
	for(size_t size=1;size<sizeof(load_option);size++){
		memcpy(bytes,load_option,sizeof(load_option));
		write.data_len=size;
		rejected(&write,-EINVAL,"every truncated load option is refused");
	}
	write.data_len=sizeof(load_option);
	memcpy(bytes,load_option,sizeof(load_option));
	bytes[4]=5;
	rejected(&write,-EINVAL,"a path longer than the payload is refused");
	bytes[4]=0;
	rejected(&write,-EINVAL,"an absent path is refused");
	memcpy(bytes,load_option,sizeof(load_option));
	bytes[6]=1;
	rejected(&write,-EINVAL,"a description without its terminator is refused");
	memcpy(bytes,load_option,sizeof(load_option));
	bytes[10]=0;
	rejected(&write,-EINVAL,"a zero-length device path node is refused");
	bytes[10]=3;
	rejected(&write,-EINVAL,"a short device path node is refused");
	memcpy(bytes,load_option,sizeof(load_option));
	bytes[9]=1;
	rejected(&write,-EINVAL,"a path without an entire terminator is refused");
	memcpy(bytes,load_option,sizeof(load_option));
	bytes[4]=8;
	memcpy(bytes+12,bytes+8,4);
	write.data_len=16;
	rejected(&write,-EINVAL,"bytes after the entire path terminator are refused");
	write.name="Driver1234";
	write.data_len=sizeof(load_option);
	memcpy(bytes,load_option,sizeof(load_option));
	check(set_efi(&write).status==0,"a complete driver option is accepted");
	write.name="Boot1234";
	bytes[12]=0xa5;
	write.data_len=13;
	check(set_efi(&write).status==0,"load option optional data is accepted");
	const char*names[]={"BootOrder","DriverOrder","BootNext","Timeout","OsIndications"};
	for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++){
		write.name=names[i];
		for(size_t size=1;size<=9;size++){
			bool valid=i<2?size%2==0:i<4?size==2:size==8;
			write.data_len=size;
			if(valid)check(set_efi(&write).status==0,"the variable's exact payload length is accepted");
			else rejected(&write,-EINVAL,"the variable's invalid payload length is refused");
		}
	}
	write.name="Boot1234";
	write.data_len=0;
	write.data_null=true;
	check(set_efi(&write).status==0,"zero data explicitly deletes a boot option");
	write.attributes=0;
	check(set_efi(&write).status==0,"zero attributes and null data explicitly delete");
	write.data_null=false;
	write.data_len=12;
	rejected(&write,-EINVAL,"zero attributes cannot disguise a malformed nonempty write");
}

static void test_boot_group(void){
	ipcbus_result result={0};
	call_reply reply;
	unsigned calls;
	efi_write write={
		.name="Boot0001",.guid=global_guid,.guid_len=sizeof(global_guid),
		.data=load_option,.data_len=sizeof(load_option),.attributes=7,.has_attributes=true,
	};
	check(drop_to(BOOTMGRD_BOOT_GID,false),"an unprivileged boot-menu uid");
	reply=call("EfiVariables",NULL);
	check(reply.done&&reply.status==-EACCES,"EfiVariables remains private");
	reply=call("EfiSetVariable",NULL);
	check(reply.done&&reply.status==-EACCES,"EfiSetVariable remains private");
	calls=*boot_calls;
	reply=call("Boot","disk0");
	if(!reply.done||reply.status!=-EACCES)
		printf("Boot deny: done %d status %d boot %u\n",reply.done,reply.status,*boot_calls);
	check(reply.done&&reply.status==-EACCES&&*boot_calls==calls,"Boot remains private");
	check(restore_root(),"restore the test identity");
	check(drop_to(BOOTMGRD_BOOT_GID,true),"the bootadmin group");
	reply=call("EfiVariables",NULL);
	check(reply.done&&reply.status==0&&!reply.variable_data,"bootadmin reads filtered variables");
	write.name="Boot0001";
	set_variable[0]=0;
	reply=set_efi(&write);
	check(reply.done&&reply.status==0&&!strcmp(set_variable,"Boot0001"),
		"bootadmin can call EfiSetVariable");
	reply=call("Boot","disk0");
	check(reply.done&&reply.status==0&&*boot_calls>0,"bootadmin boots an entry");
	check(restore_root(),"restore the test identity");
	ipcbus_result_release(client,&result);
}

static void test_read_boot_groups(void){
	for(unsigned mode=0;mode<3;mode++){
		bool allowed=mode!=0;
		check(group_identity(mode==1,mode==2),"set a distinct boot group membership");
		call_reply reply=call("EfiVariables",NULL);
		check(reply.done&&reply.status==(allowed?0:-EACCES),
			"EFI reads use primary or supplementary membership");
		reply=call("Boot","missing");
		check(reply.done&&reply.status==(allowed?-ENOENT:-EACCES),
			"Boot uses primary or supplementary membership");
		efi_write write={.name="BootNext",.guid=global_guid,.guid_len=16,
			.data="\1\0",.data_len=2,.attributes=7,.has_attributes=true};
		set_variable[0]=0;
		reply=set_efi(&write);
		check(reply.done&&reply.status==(allowed?0:-EACCES)&&
			(allowed?!strcmp(set_variable,"BootNext"):!set_variable[0]),
			"EFI writes use primary or supplementary membership");
		if(!allowed){
			gid_t forged=BOOTMGRD_BOOT_GID;
			check(setgroups(1,&forged)<0&&errno==EPERM,"a caller cannot forge supplementary groups");
			check(setegid(forged)<0&&errno==EPERM,"a caller cannot forge its primary group");
			reply=call("Boot","missing");
			check(reply.done&&reply.status==-EACCES,"forged membership never reaches Boot");
			reply=set_efi(&write);
			check(reply.done&&reply.status==-EACCES&&!set_variable[0],
				"forged membership never reaches the EFI writer");
		}
		check(restore_root(),"restore identity after each membership case");
	}
}

static int32_t hijack(int bus,ipcbus_call*call,const ipcbus_message*message,void*data){
	(void)bus;(void)call;(void)message;(void)data;
	return 0;
}

static void test_namespace(void){
	int method,error;
	bootmgrd_close(&server);
	check(drop_to(BOOTMGRD_BOOT_GID,false),"an unprivileged process during a restart");
	method=ipcbus_create_method(client,TEST_PATH,"Boot",hijack,NULL);
	error=errno;
	check(method<0&&error==EACCES,"cannot replace the privileged Boot method");
	if(method>=0)ipcbus_close(method);
	method=ipcbus_create_method(client,TEST_PATH,"EfiVariables",hijack,NULL);
	error=errno;
	check(method<0&&error==EACCES,"cannot replace the EFI variable view");
	if(method>=0)ipcbus_close(method);
	check(restore_root(),"restore root after the restart boundary");
}

static void test_missing_watch(void){
	int64_t state=0;
	ipcbus_result result={0};
	ipcbus_close(efi_changed);
	check(set_runtimes(3)==0,"the kernel changes before Changed exists");
	check(bootmgrd_open(&server,TEST_PATH,&fake_ops)==0,"start without Changed");
	ipcbus_close(server.runtimes_watch);
	server.runtimes_watch=-1;
	check(set_runtimes(4)==0,"the kernel changes without a subscription");
	(void)bootmgrd_step(&server,0);
	check(runtime_summary(&state,&result)&&state==4,
		"a missing Changed subscription still refreshes runtimes");
	ipcbus_result_release(client,&result);
	efi_changed=ipcbus_create_channel(client,TEST_EFI,"Changed");
	(void)bootmgrd_step(&server,0);
	check(server.runtimes_watch>=0,"bootmgrd retries the Changed subscription");
}

static const char*dma_roots[2];

static int fake_dma_survey(bootmgrd_dma_survey*survey){
	for(size_t i=0;i<sizeof(dma_roots)/sizeof(*dma_roots);i++){
		int r=bootmgrd_dma_survey_store(dma_roots[i],survey);
		if(r)return r;
	}
	return 0;
}

static bool make_driver_store(const char*root,const char*package){
	char path[256];
	snprintf(path,sizeof(path),"%s/Windows/System32/DriverStore/FileRepository/%s",root,package);
	for(char*at=path+1;*at;at++){
		if(*at!='/')continue;
		*at=0;
		if(mkdir(path,0700)<0&&errno!=EEXIST)return false;
		*at='/';
	}
	return mkdir(path,0700)==0;
}

static void test_windows_dma_handoff(void){
	static const char windows[]="fat://[block:partlabel:esp]/EFI/Microsoft/Boot/bootmgfw.efi";
	static const char other[]="fat://[block:partlabel:esp]/EFI/BOOT/BOOTAA64.EFI";
	bootmgrd_ops ops={.dma_survey=fake_dma_survey};
	char first[]="/tmp/bootmgrd-dma-XXXXXX",second[]="/tmp/bootmgrd-dma-XXXXXX";
	dma_roots[0]=mkdtemp(first);
	dma_roots[1]=mkdtemp(second);
	check(dma_roots[0]&&dma_roots[1],"make two scratch volumes for the DriverStore survey");
	if(!dma_roots[0]||!dma_roots[1])return;
	check(bootmgrd_windows_dma_handoff(&ops,windows)==AUX_EFI_DMA_HANDOFF_DEFAULT,
		"no DriverStore uses the kernel DMA mode");
	check(make_driver_store(first,"qcspi8750.inf_arm64_1"),"create a DriverStore without a mapping driver");
	check(make_driver_store(second,"qcsmmu8750.cat"),"create a DriverStore with a non-INF entry");
	check(bootmgrd_windows_dma_handoff(&ops,windows)==AUX_EFI_DMA_HANDOFF_IDENTITY,
		"Windows installs without a mapping driver select identity DMA handoff");
	check(bootmgrd_windows_dma_handoff(&ops,other)==AUX_EFI_DMA_HANDOFF_DEFAULT,
		"a non-Windows loader uses the kernel DMA mode");
	check(make_driver_store(first,"QCSMMU8750.INF_ARM64_1"),"add an uppercase mapping package");
	check(bootmgrd_windows_dma_handoff(&ops,windows)==AUX_EFI_DMA_HANDOFF_DEFAULT,
		"mixed Windows installs use the kernel DMA mode");
	check(make_driver_store(second,"qcsmmu8750.inf_arm64_2"),"add another mapping package");
	check(bootmgrd_windows_dma_handoff(&ops,windows)==AUX_EFI_DMA_HANDOFF_UNMAP,
		"Windows installs with mapping drivers select explicit unmap");
}

int main(void){
	boot_calls=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(boot_calls==MAP_FAILED){
		printf("FAIL: share the backend call count: %s\n",strerror(errno));
		return 1;
	}
	if((client=ipcbus_create())<0){
		printf("FAIL: open a bus: %s\n",strerror(errno));
		return 1;
	}
	test_kernel_dma_handoff();
	efi_changed=ipcbus_create_channel(client,TEST_EFI,"Changed");
	if(efi_changed<0)printf("FAIL: create the kernel's EFI channel: %s\n",strerror(errno));
	if(set_runtimes(1)<0)printf("FAIL: publish the kernel's EFI runtimes: %s\n",strerror(errno));
	test_entries();
	test_boot();
	test_efi_api();
	test_payloads();
	test_boot_group();
	test_read_boot_groups();
	test_namespace();
	test_missing_watch();
	test_windows_dma_handoff();
	bootmgrd_close(&server);
	(void)ipcbus_destroy(client);
	if(failures){
		printf("bootmgrd selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("bootmgrd selftest: all checks passed");
	return 0;
}
