/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<bcdedit.h>
#include<hivex.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

#ifndef TEST_DIRECTORY
#define TEST_DIRECTORY "/tmp"
#endif
#ifndef TEST_BINDIR
#define TEST_BINDIR "/bin"
#endif
#define TEST_STORE TEST_DIRECTORY "/bcdedit-selftest.hive"
#define TEST_OUTPUT TEST_DIRECTORY "/bcdedit-selftest.out"
#define LOADER_GUID "{11111111-2222-3333-4444-555555555555}"
#define SECOND_GUID "{22222222-3333-4444-5555-666666666666}"
#define CLI_GUID "{77777777-8888-9999-aaaa-bbbbbbbbbbbb}"
#define UNKNOWN_ELEMENT 0x01234567

static unsigned passed,failed;

extern unsigned bcdedit_unit_selftest(const char*path);

static void check(bool condition,const char*message){
	printf("bcdedit selftest: %s: %s\n",condition?"ok":"FAIL",message);
	if(condition)passed++;else failed++;
}

static void put16(uint8_t*data,size_t offset,uint16_t value){
	data[offset]=(uint8_t)value,data[offset+1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*data,size_t offset,uint32_t value){
	for(size_t i=0;i<4;i++)data[offset+i]=(uint8_t)(value>>(i*8));
}

static int make_hive(const char*path){
	static uint8_t hive[0x2000];
	FILE*file;
	uint32_t checksum=0;
	memset(hive,0,sizeof(hive));
	memcpy(hive,"regf",4);
	put32(hive,4,1),put32(hive,8,1);
	put32(hive,0x14,1),put32(hive,0x18,5),put32(hive,0x20,1);
	put32(hive,0x24,0x20),put32(hive,0x28,0x1000),put32(hive,0x2c,1);
	for(size_t offset=0;offset<0x1fc;offset+=4){
		uint32_t value=0;
		memcpy(&value,hive+offset,4);
		checksum^=value;
	}
	put32(hive,0x1fc,checksum);
	memcpy(hive+0x1000,"hbin",4);
	put32(hive,0x1008,0x1000);
	put32(hive,0x1020,(uint32_t)-(int32_t)0x54);
	memcpy(hive+0x1024,"nk",2);
	put16(hive,0x1026,0x2c);
	put32(hive,0x1034,0xffffffff);
	put32(hive,0x1040,0xffffffff),put32(hive,0x1044,0xffffffff);
	put32(hive,0x104c,0xffffffff),put32(hive,0x1050,0x74);
	put32(hive,0x1054,0xffffffff);
	put16(hive,0x106c,4),put16(hive,0x106e,0);
	memcpy(hive+0x1070,"ROOT",4);
	put32(hive,0x1074,(uint32_t)-(int32_t)0x20);
	memcpy(hive+0x1078,"sk",2);
	put16(hive,0x107a,0);
	put32(hive,0x107c,0x74),put32(hive,0x1080,0x74);
	put32(hive,0x1084,1),put32(hive,0x1088,0);
	put32(hive,0x1094,(uint32_t)-(int32_t)0xf6c);
	if(!(file=fopen(path,"wb")))return -1;
	if(fwrite(hive,1,sizeof(hive),file)!=sizeof(hive)){fclose(file);return -1;}
	return fclose(file);
}

static int prepare_store(const char*path){
	hive_h*hive;
	hive_node_h root;
	char temp[512];
	if(make_hive(path)<0)return -1;
	if(!(hive=hivex_open(path,HIVEX_OPEN_WRITE)))return -1;
	snprintf(temp,sizeof(temp),"%s.tmp",path);
	if(!(root=hivex_root(hive))||
		!hivex_node_add_child(hive,root,"Objects")||
		hivex_commit(hive,temp,0)<0||rename(temp,path)<0){
		unlink(temp);
		hivex_close(hive);
		return -1;
	}
	hivex_close(hive);
	return 0;
}

static uint8_t*read_file(const char*path,size_t*length){
	FILE*file;
	long size;
	uint8_t*data;
	if(!(file=fopen(path,"rb")))return NULL;
	if(fseek(file,0,SEEK_END)<0||(size=ftell(file))<0||fseek(file,0,SEEK_SET)<0){
		fclose(file);
		return NULL;
	}
	if(!(data=malloc((size_t)size))){fclose(file);return NULL;}
	if(fread(data,1,(size_t)size,file)!=(size_t)size){free(data);fclose(file);return NULL;}
	fclose(file),*length=(size_t)size;
	return data;
}

static int run(char*const argv[]){
	pid_t child=fork();
	int status=0;
	if(child<0)return -1;
	if(!child){execv(argv[0],argv);_exit(127);}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-1;
}

static int run_capture(char*const argv[]){
	pid_t child=fork();
	int status=0,descriptor;
	if(child<0)return -1;
	if(!child){
		if((descriptor=open(TEST_OUTPUT,O_WRONLY|O_CREAT|O_TRUNC,0600))<0)_exit(126);
		if(dup2(descriptor,STDOUT_FILENO)<0)_exit(126);
		close(descriptor);
		execv(argv[0],argv);
		_exit(127);
	}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-1;
}

static bool file_contains(const char*path,const char*text){
	size_t length;
	uint8_t*data=read_file(path,&length);
	char*saved;
	bool found=false;
	if(!data)return false;
	if(!(saved=malloc(length+1))){free(data);return false;}
	memcpy(saved,data,length),saved[length]=0;
	found=strstr(saved,text)!=NULL;
	free(saved),free(data);
	return found;
}

static bcd_object*make_loader(
	bcd_store*store,const char*guid,uint32_t type,const char*description
){
	bcd_guid identifier;
	bcd_object*object;
	bcd_element*element;
	bcd_device device;
	bcd_guid partition,disk;
	static const uint8_t unknown[]={0xde,0xad,0xbe,0xef,0x00,0x7f};
	if(!bcd_guid_parse(guid,&identifier))return NULL;
	if(!(object=bcd_store_create_object(
		store,&identifier,type,description
	)))return NULL;
	if(!(element=bcd_object_create_element(object,0x12000002))||
		bcd_element_set_string(element,"\\Windows\\System32\\winload.efi")<0)
		return NULL;
	if(!bcd_guid_parse("{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",&partition)||
		!bcd_guid_parse("{01234567-89ab-cdef-0123-456789abcdef}",&disk))
		return NULL;
	bcd_device_init(&device,BCD_DEVICE_PARTITION);
	if(bcd_device_set_partition(&device,&partition,&disk)<0)return NULL;
	if(!(element=bcd_object_create_element(object,0x11000001))||
		bcd_element_set_device(element,&device)<0)return NULL;
	if(!(element=bcd_object_create_element(object,UNKNOWN_ELEMENT))||
		bcd_element_set_binary(element,unknown,sizeof(unknown))<0)return NULL;
	return object;
}

static bool unknown_equals(bcd_object*object,const uint8_t*expected,size_t length){
	bcd_element*element=bcd_object_element_by_type(object,UNKNOWN_ELEMENT);
	uint8_t*data;
	size_t actual_length;
	bool same;
	if(!element||!(data=bcd_element_data(element,&actual_length)))return false;
	same=actual_length==length&&!memcmp(data,expected,length);
	free(data);
	return same;
}

static void test_model(void){
	bcd_store*store;
	bcd_object*bootmgr,*loader,*second,*copy,*selected[2];
	bcd_element*element;
	bcd_device*device=NULL;
	static const uint8_t unknown[]={0xde,0xad,0xbe,0xef,0x00,0x7f};
	char*description;
	bcd_guid partition_expected,partition_actual;
	uint32_t timeout=0;
	char deleted_key[40];
	check(prepare_store(TEST_STORE)==0,"generate a BCD store fixture");
	check((store=bcd_store_open(TEST_STORE,true))!=NULL,"open the BCD store for writing");
	check((bootmgr=make_loader(
		store,"{9dea862c-5cdd-4e70-acc1-f32b344d4795}",
		0x10100002,"Windows Boot Manager"
	))!=NULL,"create the boot manager object");
	check((loader=make_loader(store,LOADER_GUID,0x10200003,"Test Loader"))!=NULL,
		"create an OS loader with device, path and an unknown element");
	check((second=make_loader(store,SECOND_GUID,0x10200003,"Second Loader"))!=NULL,
		"create a second OS loader");
	selected[0]=loader,selected[1]=second;
	check(bcd_store_set_default(store,loader)==0,"set DefaultObject");
	check(bcd_store_set_timeout(store,30)==0,"set the boot manager timeout");
	check(bcd_store_set_display_order(store,selected,2)==0,"set DisplayOrder");
	check(bcd_store_set_boot_sequence(store,selected,2)==0,"set BootSequence");
	check(bcd_store_commit(store)==0,"commit the generated BCD store");
	bcd_store_close(store);

	check((store=bcd_store_open(TEST_STORE,true))!=NULL,"reopen the BCD store");
	check((bootmgr=bcd_store_object(store,"{bootmgr}"))!=NULL,
		"resolve the fixed {bootmgr} alias");
	check((loader=bcd_store_object(store,LOADER_GUID))!=NULL,
		"resolve an object by GUID");
	check((copy=bcd_store_default_object(store))==loader,
		"the default object is the saved loader");
	check(bcd_store_timeout(store,&timeout)==0&&timeout==30,
		"timeout round trips");
	check((description=bcd_object_description(loader))&&
		!strcmp(description,"Test Loader"),"description round trips");
	free(description);
	check((element=bcd_object_element_by_type(loader,0x11000001))!=NULL&&
		(device=bcd_element_device(element))!=NULL&&
		device->type==BCD_DEVICE_PARTITION,"partition device round trips");
	if(device){
		bcd_guid_parse("{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",&partition_expected);
		partition_actual=device->partition;
		bcd_device_free(device);
		check(bcd_guid_equal(&partition_expected,&partition_actual),
			"partition GUID retains GUID byte order");
	}
	check(unknown_equals(loader,unknown,sizeof(unknown)),
		"unknown element data is preserved after commit");
	check((copy=bcd_store_copy_object(store,loader,NULL,"Copied Loader"))!=NULL,
		"copy an object");
	check(unknown_equals(copy,unknown,sizeof(unknown)),
		"unknown element is copied byte for byte");
	check((description=bcd_object_description(copy))&&
		!strcmp(description,"Copied Loader"),"copy overrides its description");
	free(description);
	check(bcd_store_commit(store)==0,"commit the copied object");
	strlcpy(deleted_key,bcd_object_key(copy),sizeof(deleted_key));
	check(bcd_store_delete_object(store,copy)==0,"delete the copied object");
	check(bcd_store_commit(store)==0,"commit the deletion");
	check(!bcd_store_object(store,deleted_key),
		"deleted object cannot be resolved");
	bcd_store_close(store);
}

static void test_dry_run(void){
	bcd_store*store;
	uint8_t*before;
	size_t before_length,after_length;
	uint8_t*after;
	check((before=read_file(TEST_STORE,&before_length))!=NULL,
		"read store before an uncommitted edit");
	check((store=bcd_store_open(TEST_STORE,true))!=NULL,
		"open a store for an uncommitted edit");
	check(bcd_store_set_timeout(store,99)==0&&bcd_store_dirty(store),
		"an edit marks the store dirty in memory");
	bcd_store_close(store);
	after=read_file(TEST_STORE,&after_length);
	check(after&&after_length==before_length&&!memcmp(after,before,before_length),
		"closing without commit leaves bytes unchanged");
	free(after),free(before);
}

static void test_guid_and_device(void){
	bcd_guid guid,parsed;
	char text[40];
	bcd_device device;
	bcd_device parsed_device;
	bcd_guid partition,disk;
	check(bcd_guid_parse("{01234567-89ab-cdef-0123-456789abcdef}",&guid),
		"parse a GUID with braces");
	check(bcd_guid_format(&guid,text,sizeof(text))&&
		!strcmp(text,"{01234567-89ab-cdef-0123-456789abcdef}")&&
		bcd_guid_parse(text,&parsed)&&bcd_guid_equal(&guid,&parsed),
		"GUID text round trips");
	bcd_guid_parse("{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",&partition);
	bcd_device_init(&device,BCD_DEVICE_LOCATE);
	bcd_device_set_locate(&device,BCD_LOCAL_RAMDISK);
	check(device.type==BCD_DEVICE_LOCATE&&device.local_type==BCD_LOCAL_RAMDISK&&
		bcd_device_parse(device.raw,sizeof(device.raw),&parsed_device)&&
		parsed_device.type==BCD_DEVICE_LOCATE,
		"ramdisk locate device round trips");
	bcd_guid_parse("{01234567-89ab-cdef-0123-456789abcdef}",&disk);
	check(bcd_device_set_partition(&device,&partition,&disk)==0&&
		bcd_guid_equal(&device.partition,&partition)&&
		bcd_guid_equal(&device.disk,&disk),
		"partition device stores both GUIDs");
}

static void test_cli(void){
	char*enum_argv[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/enum",NULL};
	char*set_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/set",LOADER_GUID,
		"description","Command","Loader",NULL
	};
	char*timeout_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/timeout","12",NULL
	};
	char*order_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/displayorder",LOADER_GUID,
		SECOND_GUID,"/addfirst",NULL
	};
	char*default_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/default",SECOND_GUID,NULL
	};
	char*sequence_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/bootsequence",SECOND_GUID,NULL
	};
	char*create_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/create",CLI_GUID,
		"/d","Command entry","/application","OSLOADER",NULL
	};
	char*copy_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/copy",LOADER_GUID,
		"/d","Copied from command",NULL
	};
	char*delete_argv[]={
		TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/delete",CLI_GUID,"/f",NULL
	};
	bcd_store*store;
	bcd_object*object;
	uint32_t timeout;
	check(run_capture(enum_argv)==0&&file_contains(TEST_OUTPUT,"Windows Boot Manager"),
		"bcdedit /enum prints Windows-compatible entry headings");
	check(run(set_argv)==0,"bcdedit /set changes a description");
	check(run(timeout_argv)==0,"bcdedit /timeout changes the timeout");
	check(run(order_argv)==0,"bcdedit /displayorder adds entries first");
	check(run(default_argv)==0,"bcdedit /default selects an entry");
	check(run(sequence_argv)==0,"bcdedit /bootsequence replaces the sequence");
	check(run(create_argv)==0,"bcdedit /create makes a fixed-GUID entry");
	check(run(copy_argv)==0,"bcdedit /copy duplicates an entry");
	check(run(delete_argv)==0,"bcdedit /delete removes an entry");
	check((store=bcd_store_open(TEST_STORE,false))!=NULL,"open after command edits");
	check((object=bcd_store_object(store,LOADER_GUID))!=NULL,
		"edited loader still resolves");
	if(object){
		char*description=bcd_object_description(object);
		check(description&&!strcmp(description,"Command Loader"),
			"command description is committed");
		free(description);
	}
	check(bcd_store_timeout(store,&timeout)==0&&timeout==12,
		"command timeout is committed");
	check(!bcd_store_object(store,CLI_GUID),"command deletion is committed");
	bcd_store_close(store);
}

static bool order_is(bool sequence,const char*const*expected,size_t count){
	bcd_store*store=bcd_store_open(TEST_STORE,false);
	bcd_object**objects=store?(sequence?bcd_store_boot_sequence(store):
		bcd_store_display_order(store)):NULL;
	bool match=objects!=NULL;
	size_t actual=0;
	while(objects&&objects[actual])actual++;
	if(actual!=count)match=false;
	for(size_t index=0;match&&index<count;index++)
		if(strcmp(bcd_object_key(objects[index]),expected[index]))match=false;
	free(objects),bcd_store_close(store);
	return match;
}

static void test_review_regressions(void){
	static const uint8_t guid_bytes[]={
		0x67,0x45,0x23,0x01,0xab,0x89,0xef,0xcd,0x01,0x23,0x45,0x67,0x89,0xab,0xcd,0xef,
	};
	bcd_guid guid,disk;
	bcd_device device;
	bcd_store*store;
	bcd_object*manager,*loader,*second,*order[2];
	uint32_t type;
	bcd_guid_parse("{01234567-89ab-cdef-0123-456789abcdef}",&guid);
	bcd_guid_parse("{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",&disk);
	bcd_device_init(&device,BCD_DEVICE_PARTITION);
	bcd_device_set_partition(&device,&guid,&disk);
	check(!memcmp(device.raw+0x20,guid_bytes,16)&&device.raw[0x10]==6&&
		device.raw[0x18]==0x48,"GPT device uses independent Windows GUID and header bytes");
	check(prepare_store(TEST_STORE)==0,"prepare clean review BCD fixture");
	store=bcd_store_open(TEST_STORE,true);
	bcd_guid_parse("{9dea862c-5cdd-4e70-acc1-f32b344d4795}",&guid);
	manager=bcd_store_create_object(store,&guid,0x10100002,"Review manager");
	loader=make_loader(store,LOADER_GUID,0x10200003,"Review first");
	second=make_loader(store,SECOND_GUID,0x10200003,"Review second");
	check(manager&&loader&&second,"create the review object set");
	if(!manager||!loader||!second){bcd_store_close(store);return;}
	check(bcd_object_element_type_parse(manager,"EmsEnabled",&type)&&type==0x16000020,
		"wildcard element names remain available to other objects");
	check(bcd_object_element_type_parse(loader,"EmsEnabled",&type)&&type==0x260000b0,
		"object-specific element names win over wildcard names");
	check(bcd_object_element_type_parse(manager,"AllowPrereleaseSignatures",&type)&&type==0x16000049,
		"wildcard boolean names remain available to other objects");
	check(bcd_object_element_type_parse(loader,"AllowPrereleaseSignatures",&type)&&type==0x26000027,
		"object-specific boolean names win over wildcard names");
	check(bcd_store_set_default(store,loader)==0&&
		!bcd_store_object(store,"{current}")&&errno==ENOTSUP,
		"offline current is never silently mapped to the default object");
	order[0]=loader,order[1]=second;
	check(bcd_store_set_display_order(store,order,2)==0&&
		bcd_store_set_boot_sequence(store,order,2)==0&&bcd_store_commit(store)==0,
		"commit initial ordered lists");
	bcd_store_close(store);
	{
		char*all[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/enum","all",NULL};
		char*filter[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/enum","OSLOADER",NULL};
		check(run_capture(all)==0&&file_contains(TEST_OUTPUT,"Review manager")&&
			file_contains(TEST_OUTPUT,"Review first")&&file_contains(TEST_OUTPUT,"Review second"),
			"enum all prints manager and both loaders");
		check(run_capture(filter)==0&&file_contains(TEST_OUTPUT,"Review first")&&
			!file_contains(TEST_OUTPUT,"Review manager"),"enum accepts the OSLOADER type alias");
		char*manager_ems[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,
			"/set","{bootmgr}","EmsEnabled","yes",NULL};
		char*loader_ems[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,
			"/set",LOADER_GUID,"EmsEnabled","yes",NULL};
		check(run(manager_ems)==0&&run(loader_ems)==0,"set same-named flags on two object types");
		store=bcd_store_open(TEST_STORE,false);
		manager=bcd_store_object(store,"{bootmgr}"),loader=bcd_store_object(store,LOADER_GUID);
		bcd_element*common=bcd_object_element_by_type(manager,0x16000020);
		bcd_element*specific=bcd_object_element_by_type(loader,0x260000b0);
		check(common&&specific&&bcd_element_number(common,0)==1&&bcd_element_number(specific,0)==1&&
			!bcd_object_element_by_type(manager,0x260000b0),
			"reopened flags have the right element numbers and true values");
		bcd_store_close(store);
	}
	for(unsigned sequence=0;sequence<2;sequence++){
		char*operation=sequence?"/bootsequence":"/displayorder";
		const char*single[]={SECOND_GUID};
		const char*first[]={LOADER_GUID,SECOND_GUID};
		const char*last[]={SECOND_GUID,LOADER_GUID};
		char*replace[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,operation,SECOND_GUID,NULL};
		char*addfirst[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,operation,LOADER_GUID,"/addfirst",NULL};
		char*addlast[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,operation,LOADER_GUID,"/addlast",NULL};
		char*remove[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,operation,LOADER_GUID,"/remove",NULL};
		char*empty[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,operation,SECOND_GUID,"/remove",NULL};
		check(run(replace)==0&&order_is(sequence,single,1),"replace persists exactly the requested ordered list");
		check(run(addfirst)==0&&order_is(sequence,first,2),"addfirst persists the complete ordered list");
		check(run(addlast)==0&&order_is(sequence,last,2),"addlast moves an existing entry without duplicates");
		check(run(remove)==0&&order_is(sequence,single,1),"remove preserves other ordered entries");
		check(run(empty)==0&&order_is(sequence,NULL,0),"remove the final entry with target zero-allocation semantics");
	}
	{
		static const char*const forms[]={"ramdisk","cdrom","floppy","file","virtualdisk"};
		for(size_t index=0;index<sizeof(forms)/sizeof(forms[0]);index++){
			char value[48];
			snprintf(value,sizeof(value),"locate=%s",forms[index]);
			char*arguments[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/set",LOADER_GUID,"device",value,NULL};
			check(run(arguments)==0,"CLI sets a locate device");
			store=bcd_store_open(TEST_STORE,false);
			loader=bcd_store_object(store,LOADER_GUID);
			bcd_device*parsed=bcd_element_device(bcd_object_element_by_type(loader,0x11000001));
			check(parsed&&parsed->type==BCD_DEVICE_LOCATE&&parsed->length==BCD_DEVICE_SIZE,
				"locate device is persisted as a nonempty binary element");
			bcd_device_free(parsed),bcd_store_close(store);
		}
	}
	{
		char*arguments[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/set",LOADER_GUID,"device",
			"ramdisk=[boot]\\sources\\boot.wim," SECOND_GUID,NULL};
		check(run(arguments)==0,"CLI writes a ramdisk with a path, container and options object");
		store=bcd_store_open(TEST_STORE,false);
		loader=bcd_store_object(store,LOADER_GUID);
		bcd_device*parsed=bcd_element_device(bcd_object_element_by_type(loader,0x11000001));
		char*path=parsed?bcd_device_path(parsed):NULL;
		check(parsed&&path&&!strcmp(path,"\\sources\\boot.wim")&&
			parsed->payload[0x44]==BCD_DEVICE_BOOT&&
			bcd_guid_equal(&parsed->parent,bcd_object_guid(bcd_store_object(store,SECOND_GUID))),
			"reopened ramdisk retains its nested boot device, UTF-16 path and parent GUID");
		free(path),bcd_device_free(parsed),bcd_store_close(store);
	}
	store=bcd_store_open(TEST_STORE,true);
	loader=bcd_store_object(store,LOADER_GUID),second=bcd_store_object(store,SECOND_GUID);
	manager=bcd_store_object(store,"{bootmgr}");
	order[0]=loader,order[1]=second;
	check(bcd_store_set_display_order(store,order,2)==0&&
		bcd_store_set_boot_sequence(store,order,2)==0&&bcd_store_set_default(store,loader)==0,
		"prepare multiply referenced default object");
	check(bcd_store_delete_object(store,loader)==0&&bcd_store_commit(store)==0,
		"delete the default object and commit reference cleanup once");
	bcd_store_close(store);
	const char*remaining[]={SECOND_GUID};
	check(order_is(false,remaining,1)&&order_is(true,remaining,1),
		"deleted default and first entry is removed from both persisted lists");
	store=bcd_store_open(TEST_STORE,true);
	check(!bcd_store_default_object(store),"deleted default reference is cleared");
	second=bcd_store_object(store,SECOND_GUID);
	check(bcd_store_delete_object(store,second)==0&&bcd_store_commit(store)==0,
		"delete the only remaining entry");
	bcd_store_close(store);
	check(order_is(false,NULL,0)&&order_is(true,NULL,0),"only-entry deletion persists empty lists");
}

static bool element_bytes(bcd_element*element,const void*expected,size_t length){
	size_t actual_length;
	void*actual=bcd_element_data(element,&actual_length);
	bool same=actual&&actual_length==length&&!memcmp(actual,expected,length);
	free(actual);
	return same;
}

static void test_mbr_and_integers(void){
	static uint8_t mbr[BCD_DEVICE_SIZE],expected[BCD_DEVICE_SIZE];
	bcd_store*store;
	bcd_object*loader,*manager;
	bcd_element*element;
	bcd_guid guid;
	bcd_device*device;
	char*text;
	check(prepare_store(TEST_STORE)==0,"prepare MBR and integer fixture");
	store=bcd_store_open(TEST_STORE,true);
	bcd_guid_parse(LOADER_GUID,&guid);
	loader=bcd_store_create_object(store,&guid,0x10200003,"MBR Loader");
	bcd_guid_parse("{9dea862c-5cdd-4e70-acc1-f32b344d4795}",&guid);
	manager=bcd_store_create_object(store,&guid,0x10100002,"Manager");
	mbr[0x10]=6,mbr[0x18]=0x48,mbr[0x34]=1;
	put32(mbr,0x20,0x55667788),put32(mbr,0x24,0x11223344);
	put32(mbr,0x38,0x78563412);
	mbr[0]=0x42,mbr[0x14]=0x20,mbr[0x28]=0xab,mbr[0x30]=0x5a;
	mbr[0x3c]=0xcd,mbr[0x54]=0xa5;
	element=bcd_object_create_element(loader,0x11000001);
	check(element&&bcd_element_set_binary(element,mbr,sizeof(mbr))==0&&bcd_store_commit(store)==0,
		"store independent MBR bytes including opaque fields");
	device=bcd_element_device(element);
	check(device&&device->partition_style==1&&device->disk_signature==0x78563412&&
		device->partition_offset==UINT64_C(0x1122334455667788),
		"MBR partition style, signature and byte offset decode independently");
	text=device?bcd_device_text(device):NULL;
	check(text&&!strcmp(text,"partition=mbr:78563412:1122334455667788")&&
		bcd_element_set_device_text(element,text)==0&&element_bytes(element,mbr,sizeof(mbr))&&
		!bcd_store_dirty(store),"unchanged MBR text save preserves every byte and clean state");
	free(text),bcd_device_free(device);
	check(bcd_element_set_device_text(element,
		"partition={aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}")<0&&
		element_bytes(element,mbr,sizeof(mbr))&&!bcd_store_dirty(store),
		"reject partition-style changes that cannot retain opaque union fields safely");
	memcpy(expected,mbr,sizeof(expected));
	put32(expected,0x20,0x2000),put32(expected,0x24,0),put32(expected,0x38,0xdeadbeef);
	check(bcd_element_set_device_text(element,"partition=mbr:deadbeef:0000000000002000")==0&&
		element_bytes(element,expected,sizeof(expected)),
		"changing MBR identities preserves options, flags and unexpressed bytes");
	{
		bcd_device container,ramdisk;
		bcd_device_init(&ramdisk,BCD_DEVICE_BOOT);
		bcd_guid_parse(SECOND_GUID,&guid);
		check(bcd_device_parse(mbr,sizeof(mbr),&container)&&
			bcd_device_set_ramdisk(&ramdisk,&guid,&container,"\\sources\\boot.wim")==0,
			"construct a ramdisk around the independent MBR record");
		ramdisk.payload[0x3c]=0x78;
		check(bcd_element_set_device(element,&ramdisk)==0&&bcd_store_commit(store)==0,
			"commit a ramdisk with a nested MBR and opaque header fields");
		device=bcd_element_device(element);
		text=device?bcd_device_text(device):NULL;
		check(text&&strstr(text,"[mbr:78563412:1122334455667788]")&&
			bcd_element_set_device_text(element,text)==0&&
			element_bytes(element,ramdisk.payload,ramdisk.length),
			"nested MBR and ramdisk metadata survive unchanged text save");
		free(text),bcd_device_free(device),bcd_device_clear(&container),bcd_device_clear(&ramdisk);
	}
	check(!bcd_object_element_by_type(loader,0x21000001)&&
		bcd_object_set_device_text(loader,0x21000001,"invalid device")<0&&
		bcd_object_set_description(loader,"Unrelated change")==0&&bcd_store_commit(store)==0,
		"invalid new device edit can be followed by an unrelated successful save");
	check(bcd_store_set_timeout(store,37)==0,"set timeout using the integer format");
	static const uint8_t integer[]={37,0,0,0,0,0,0,0};
	element=bcd_object_element_by_type(manager,0x25000004);
	check(element_bytes(element,integer,sizeof(integer)),"timeout writes an eight-byte little-endian integer");
	element=bcd_object_create_element(loader,0x15000004);
	check(element&&bcd_element_set_number(element,37)==0&&element_bytes(element,integer,sizeof(integer)),
		"another integer with subtype four uses the same binary encoding");
	check(bcd_store_commit(store)==0,"commit MBR and integer regression data");
	bcd_store_close(store);
	store=bcd_store_open(TEST_STORE,false);
	loader=bcd_store_object(store,LOADER_GUID);
	check(loader&&!bcd_object_element_by_type(loader,0x21000001),
		"failed device creation never persists an empty element");
	bcd_store_close(store);
	hive_h*hive=hivex_open(TEST_STORE,0);
	hive_node_h objects=hive?hivex_node_get_child(hive,hivex_root(hive),"Objects"):0;
	hive_node_h bootmgr=objects?hivex_node_get_child(hive,objects,"{9dea862c-5cdd-4e70-acc1-f32b344d4795}"):0;
	hive_node_h elements=bootmgr?hivex_node_get_child(hive,bootmgr,"Elements"):0;
	hive_node_h timeout=elements?hivex_node_get_child(hive,elements,"25000004"):0;
	hive_value_h value=timeout?hivex_node_get_value(hive,timeout,"Element"):0;
	hive_type type;
	size_t length;
	char*data=value?hivex_value_value(hive,value,&type,&length):NULL;
	check(data&&type==hive_t_REG_BINARY&&length==8&&!memcmp(data,integer,8),
		"independent hivex reads a binary timeout with exact canonical bytes");
	free(data);
	if(hive)hivex_close(hive);
}

static void*raw_element(const char*object,const char*element,hive_type*type,size_t*length){
	hive_h*hive=hivex_open(TEST_STORE,0);
	hive_node_h node=hive?hivex_root(hive):0;
	const char*parts[]={"Objects",object,"Elements",element};
	for(size_t index=0;node&&index<4;index++)node=hivex_node_get_child(hive,node,parts[index]);
	hive_value_h value=node?hivex_node_get_value(hive,node,"Element"):0;
	void*data=value?hivex_value_value(hive,value,type,length):NULL;
	if(hive)hivex_close(hive);
	return data;
}

static bool raw_guids_equal(const char*object,const char*element,const char*first,const char*second){
	hive_type type;
	size_t length=0,offset=0;
	uint8_t*data=raw_element(object,element,&type,&length);
	const char*guids[]={first,second};
	bool same=data&&type==hive_t_REG_MULTI_SZ&&length==158;
	for(size_t index=0;same&&index<2;index++)
		for(size_t character=0;character<=38;character++,offset+=2)
			if(data[offset]!=(uint8_t)guids[index][character]||data[offset+1]){same=false;break;}
	if(same)same=!data[156]&&!data[157];
	free(data);
	return same;
}

static bool output_value(const char*name,const char*value){
	char line[256];
	snprintf(line,sizeof(line),"%-23s %s\n",name,value);
	return file_contains(TEST_OUTPUT,line);
}

static void test_lists_and_enum(void){
	check(prepare_store(TEST_STORE)==0,"prepare independent list and enumeration fixture");
	bcd_store*store=bcd_store_open(TEST_STORE,true);
	check(make_loader(store,"{9dea862c-5cdd-4e70-acc1-f32b344d4795}",0x10100002,"Manager")&&
		make_loader(store,LOADER_GUID,0x10200003,"First")&&
		make_loader(store,SECOND_GUID,0x10200003,"Second")&&bcd_store_commit(store)==0,
		"commit the manager and both list targets");
	bcd_store_close(store);
	static const uint8_t expected[]={
		0x45,0x23,0x01,0,0,0,0,0,0x89,0x67,0,0,0,0,0,0,
		0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	};
	char*integers[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/set",LOADER_GUID,
		"BadMemoryList","0x12345","0x6789","18446744073709551615",NULL};
	check(run(integers)==0,"CLI sets multiple uint64 integers including the maximum");
	hive_type type;
	size_t length=0;
	uint8_t*data=raw_element(LOADER_GUID,"1700000a",&type,&length);
	check(data&&type==hive_t_REG_BINARY&&length==sizeof(expected)&&!memcmp(data,expected,length),
		"independent hivex sees eight little-endian bytes per integer");
	free(data);
	static const char*const invalid[]={"18446744073709551616","-1"," -1","xyz","0x12z",""};
	for(size_t index=0;index<sizeof(invalid)/sizeof(invalid[0]);index++){
		size_t before_length=0,after_length=0;
		uint8_t*before=read_file(TEST_STORE,&before_length);
		integers[8]=(char*)invalid[index];
		check(run(integers)!=0,"CLI rejects invalid or overflowing integer-list items");
		uint8_t*after=read_file(TEST_STORE,&after_length);
		check(before&&after&&before_length==after_length&&!memcmp(before,after,before_length),
			"invalid integer list leaves the whole hive unchanged");
		free(before),free(after);
	}
	char*dry[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/dry-run","/set",LOADER_GUID,
		"BadMemoryList","42","43",NULL};
	check(run(dry)==0,"dry-run validates and encodes integer lists");
	data=raw_element(LOADER_GUID,"1700000a",&type,&length);
	check(data&&length==sizeof(expected)&&!memcmp(data,expected,length),"dry-run preserves the saved integer list");
	free(data);
	char*default_args[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/default",SECOND_GUID,NULL};
	check(run(default_args)==0,"prepare a dynamic object-list alias");
	char*objects[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/set","{bootmgr}",
		"DisplayOrder",LOADER_GUID,SECOND_GUID,NULL};
	check(run(objects)==0&&raw_guids_equal("{9dea862c-5cdd-4e70-acc1-f32b344d4795}",
		"24000001",LOADER_GUID,SECOND_GUID),"CLI writes two GUIDs as ordered UTF-16 MULTI_SZ");
	objects[6]="{default}",objects[7]="{bootmgr}";
	check(run(objects)==0&&raw_guids_equal("{9dea862c-5cdd-4e70-acc1-f32b344d4795}",
		"24000001",SECOND_GUID,"{9dea862c-5cdd-4e70-acc1-f32b344d4795}"),
		"CLI resolves dynamic and well-known object-list aliases individually");
	objects[4]=LOADER_GUID,objects[5]="InheritedObjects",objects[6]=LOADER_GUID,objects[7]=SECOND_GUID;
	check(run(objects)==0&&raw_guids_equal(LOADER_GUID,"14000006",LOADER_GUID,SECOND_GUID),
		"generic set supports inherited-object lists");
	objects[5]="RecoverySequence";
	check(run(objects)==0&&raw_guids_equal(LOADER_GUID,"14000008",LOADER_GUID,SECOND_GUID),
		"generic set supports recovery-object lists");
	objects[7]="{invalid}";
	check(run(objects)!=0&&raw_guids_equal(LOADER_GUID,"14000008",LOADER_GUID,SECOND_GUID),
		"invalid later object-list item preserves the original complete list");
	objects[5]="EmsEnabled",objects[6]="yes",objects[7]=NULL;
	check(run(objects)==0,"CLI writes an object-specific boolean for enumeration");
	objects[5]="DebuggerEnabled";
	check(run(objects)==0,"CLI writes a library boolean for enumeration");
	char*sequence[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/bootsequence",LOADER_GUID,SECOND_GUID,NULL};
	check(run(sequence)==0,"prepare bootsequence for enumeration");
	store=bcd_store_open(TEST_STORE,true);
	bcd_object*object=bcd_store_object(store,LOADER_GUID);
	bcd_element*element=bcd_object_create_element(object,0x0800feed);
	static const uint8_t opaque[]={0xde,0xad,0x00,0xff};
	check(element&&bcd_element_set_binary(element,opaque,sizeof(opaque))==0&&bcd_store_commit(store)==0,
		"prepare an unrecognized element with opaque bytes");
	bcd_store_close(store);
	char*enumerate[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/enum","all",NULL};
	char list[96];
	snprintf(list,sizeof(list),"%s %s",LOADER_GUID,SECOND_GUID);
	check(run_capture(enumerate)==0&&output_value("emsenabled","Yes")&&output_value("debuggerenabled","Yes"),
		"enum all prints object-specific and library booleans");
	check(output_value("badmemorylist","0x12345 0x6789 0xffffffffffffffff"),
		"enum all prints every integer-list item");
	check(output_value("inheritedobjects",list)&&output_value("recoverysequence",list)&&output_value("bootsequence",list),
		"enum all prints complete inherited, recovery and bootsequence lists");
	check(output_value("0x0800feed","hex:de,ad,00,ff"),"enum all prints unknown element identifiers and exact bytes");
}

static void test_string_creation(void){
	bcd_store*store=bcd_store_open(TEST_STORE,true);
	bcd_guid guid;
	bcd_guid_parse(CLI_GUID,&guid);
	bcd_object*object=bcd_store_create_object(store,&guid,0x10200003,NULL);
	check(object&&bcd_store_commit(store)==0,"commit an object without string elements");
	check(bcd_object_set_string(object,0x12000005,"pending")==0&&
		bcd_object_set_description(object,"\x80")<0&&
		bcd_object_set_string(object,0x12000002,"\x80")<0,
		"failed string encoding rejects creation while retaining pending edits");
	check(bcd_store_set_timeout(store,8)==0&&bcd_store_commit(store)==0,
		"commit an unrelated value after failed string preparation");
	bcd_store_close(store);
	store=bcd_store_open(TEST_STORE,false),object=bcd_store_object(store,CLI_GUID);
	bcd_element*prior=bcd_object_element_by_type(object,0x12000005);
	char*saved=prior?bcd_element_string(prior):NULL;
	check(object&&!bcd_object_element_by_type(object,0x12000004)&&
		!bcd_object_element_by_type(object,0x12000002)&&saved&&!strcmp(saved,"pending"),
		"reopen retains the pending edit and omits rejected strings");
	free(saved),bcd_store_close(store);
	char*arguments[]={TEST_BINDIR "/bcdedit","/store",TEST_STORE,"/set",CLI_GUID,"path","\x80",NULL};
	check(run(arguments)!=0,"CLI rejects invalid text for an absent string element");
	arguments[6]="\\Windows\\loader.efi";
	check(run(arguments)==0,"CLI creates a string after rejecting invalid text");
	hive_type type;
	size_t length=0;
	uint8_t*data=raw_element(CLI_GUID,"12000002",&type,&length);
	bool same=data&&type==hive_t_REG_SZ&&length==(strlen(arguments[6])+1)*2;
	for(size_t index=0;same&&index<length/2;index++)
		if(data[index*2]!=(uint8_t)arguments[6][index]||data[index*2+1])same=false;
	check(same,"independent hivex sees the complete UTF-16LE REG_SZ string");
	free(data);
}

int main(void){
	test_guid_and_device();
	test_model();
	test_dry_run();
	test_cli();
	test_review_regressions();
	test_mbr_and_integers();
	test_lists_and_enum();
	test_string_creation();
	failed+=bcdedit_unit_selftest(TEST_STORE);
	unlink(TEST_STORE),unlink(TEST_OUTPUT);
	printf("bcdedit selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
