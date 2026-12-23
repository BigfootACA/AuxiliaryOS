/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../regedit.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../../user/libbcdedit/bcd-internal.h"
#include<errno.h>
#include<dirent.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned failures;
static bool fail_write,fail_name,fail_description,fail_element_allocation,fail_delete;
static size_t fail_element_length=SIZE_MAX;
static size_t fail_malloc_length;
static hive_node_h fail_values,fail_children,fail_node_name;
static hive_value_h fail_value_key;
static bool fail_commit,fail_rename;
static unsigned fail_sync,sync_calls;

extern int winreg_cli_main(int argc,char**argv);
extern int __real_fsync(int descriptor);
extern int __real_rename(const char*old,const char*new);
extern int __real_hivex_commit(hive_h*hive,const char*path,int flags);
extern void*__real_malloc(size_t size);
extern size_t __real_fwrite(const void*data,size_t size,size_t count,FILE*file);
extern char*__real_hivex_node_name(hive_h*hive,hive_node_h node);
extern char*__real_hivex_value_key(hive_h*hive,hive_value_h value);
extern hive_value_h*__real_hivex_node_values(hive_h*hive,hive_node_h node);
extern hive_node_h*__real_hivex_node_children(hive_h*hive,hive_node_h node);
extern int __real_hivex_node_set_value(hive_h*hive,hive_node_h node,const hive_set_value*value,int flags);
extern int __real_hivex_node_delete_child(hive_h*hive,hive_node_h node);
extern void*__real_calloc(size_t count,size_t size);

void*__wrap_malloc(size_t size){
	if(fail_malloc_length&&size==fail_malloc_length){
		fail_malloc_length=0,errno=ENOMEM;
		return NULL;
	}
	return __real_malloc(size);
}

void*__wrap_calloc(size_t count,size_t size){
	if(fail_element_allocation&&count==1&&size==sizeof(bcd_element)){
		fail_element_allocation=false,errno=ENOMEM;
		return NULL;
	}
	return __real_calloc(count,size);
}

size_t __wrap_fwrite(const void*data,size_t size,size_t count,FILE*file){
	if(fail_write){errno=ENOSPC;return 0;}
	return __real_fwrite(data,size,count,file);
}

int __wrap_fsync(int descriptor){
	if(fail_sync&&++sync_calls==fail_sync){errno=EIO;return -1;}
	return __real_fsync(descriptor);
}

int __wrap_rename(const char*old,const char*new){
	if(fail_rename){errno=EXDEV;return -1;}
	return __real_rename(old,new);
}

/* A full disk leaves a short file behind. */
int __wrap_hivex_commit(hive_h*hive,const char*path,int flags){
	if(fail_commit){
		FILE*file=fopen(path,"wb");
		if(file)fputs("regf",file),fclose(file);
		errno=ENOSPC;
		return -1;
	}
	return __real_hivex_commit(hive,path,flags);
}

char*__wrap_hivex_node_name(hive_h*hive,hive_node_h node){
	if(node==fail_node_name){errno=EIO;return NULL;}
	if(fail_name)return strdup("\x80");
	return __real_hivex_node_name(hive,node);
}

char*__wrap_hivex_value_key(hive_h*hive,hive_value_h value){
	if(value==fail_value_key){errno=EIO;return NULL;}
	return __real_hivex_value_key(hive,value);
}

hive_value_h*__wrap_hivex_node_values(hive_h*hive,hive_node_h node){
	if(node==fail_values){errno=EIO;return NULL;}
	return __real_hivex_node_values(hive,node);
}

hive_node_h*__wrap_hivex_node_children(hive_h*hive,hive_node_h node){
	if(node==fail_children){errno=EIO;return NULL;}
	return __real_hivex_node_children(hive,node);
}

int __wrap_hivex_node_set_value(hive_h*hive,hive_node_h node,const hive_set_value*value,int flags){
	if(!strcmp(value->key,"Element")&&value->len==fail_element_length){errno=ENOMEM;return -1;}
	if(fail_description&&value->t==hive_t_REG_SZ&&value->len>=2&&
		value->value[0]=='F'&&!value->value[1]){errno=ENOMEM;return -1;}
	return __real_hivex_node_set_value(hive,node,value,flags);
}

int __wrap_hivex_node_delete_child(hive_h*hive,hive_node_h node){
	if(fail_delete){errno=EIO;return -1;}
	return __real_hivex_node_delete_child(hive,node);
}

static void check(bool success,const char*message){
	if(success)return;
	fprintf(stderr,"FAIL: %s\n",message),failures++;
}

static bool sentinel(const char*path){
	char text[16]={0};
	FILE*file=fopen(path,"rb");
	if(!file)return false;
	size_t count=fread(text,1,sizeof(text),file);
	fclose(file);
	return count==8&&!memcmp(text,"existing",8);
}

static size_t object_count(bcd_store*store){
	bcd_object**objects=bcd_store_objects(store);
	size_t count=0;
	if(!objects)return SIZE_MAX;
	while(objects[count])count++;
	free(objects);
	return count;
}

static void readonly_import(void){
	char directory[]=TEST_DIRECTORY "/readonly.XXXXXX",path[512];
	const char*input=TEST_DIRECTORY "/readonly.reg";
	unsigned char before[8192],after[8192];
	regedit_hive hive;
	regedit_data value={0};
	check(geteuid()!=0,"read-only import runs as an unprivileged user");
	if(!mkdtemp(directory)){check(false,"create read-only directory");return;}
	snprintf(path,sizeof(path),"%s/input.hive",directory);
	check(gui_test_make_hive(path)==0,"create read-only hive fixture");
	FILE*file=fopen(path,"rb");
	if(!file){check(false,"read original read-only fixture");return;}
	check(fread(before,1,sizeof(before),file)==sizeof(before),"snapshot read-only source bytes");
	fclose(file);
	file=fopen(input,"wb");
	if(!file){check(false,"create read-only import text");return;}
	fputs("Windows Registry Editor Version 5.00\n[\\Imported]\n\"Name\"=\"value\"\n",file),fclose(file);
	check(chmod(path,0444)==0&&chmod(directory,0555)==0,"remove write access to source and directory");
	check(regedit_open(&hive,path,true)==0&&
		regedit_set_text(&hive,"Pending","Name",hive_t_REG_SZ,"pending")==0&&
		regedit_import(&hive,input,"")==0&&regedit_commit(&hive)==0,
		"dry-run set and transactional import succeed on a read-only source");
	check(regedit_get_value(&hive,"Imported","Name",&value)==0,
		"dry-run import publishes its in-memory result");
	regedit_data_free(&value);
	check(regedit_get_value(&hive,"Pending","Name",&value)==0,
		"dry-run import retains earlier pending changes");
	regedit_data_free(&value),regedit_close(&hive);
	file=fopen(path,"rb");
	check(file&&fread(after,1,sizeof(after),file)==sizeof(after)&&fgetc(file)==EOF&&
		!memcmp(before,after,sizeof(before)),"read-only dry-run leaves source bytes unchanged");
	if(file)fclose(file);
	DIR*entries=opendir(directory);
	struct dirent*entry;
	size_t count=0;
	if(entries){
		while((entry=readdir(entries)))
			if(strcmp(entry->d_name,".")&&strcmp(entry->d_name,".."))count++;
		closedir(entries);
	}
	check(entries&&count==1,"read-only source directory gains no snapshot entries");
	chmod(directory,0700),unlink(path),rmdir(directory),unlink(input);
}

static int read_cli(const char*path,const char*command){
	pid_t child=fork();
	int status=0;
	if(child<0)return -1;
	if(!child){
		FILE*output=fopen(TEST_DIRECTORY "/fault-cli.log","w");
		if(!output||dup2(fileno(output),STDOUT_FILENO)<0||dup2(fileno(output),STDERR_FILENO)<0)_exit(126);
		fclose(output);
		char*arguments[]={"regedit",(char*)path,(char*)command,"",NULL};
		optind=0;
		_exit(winreg_cli_main(4,arguments));
	}
	if(waitpid(child,&status,0)!=child)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-1;
}

static void registry_reads(void){
	const char*path=TEST_DIRECTORY "/read-faults.hive";
	regedit_hive hive;
	check(gui_test_make_hive(path)==0&&regedit_open(&hive,path,false)==0,"open registry read fixture");
	FILE*output=fopen(TEST_DIRECTORY "/read-faults.out","w");
	if(!output){check(false,"open registry read output");return;}
	check(regedit_list(&hive,"",output)==0&&regedit_dump(&hive,"",output)==0,
		"empty values and children remain successful reads");
	check(regedit_set_text(&hive,"","",hive_t_REG_SZ,"default")==0&&
		regedit_set_text(&hive,"Child\\Grandchild","Name",hive_t_REG_SZ,"value")==0&&
		regedit_commit(&hive)==0,"commit a recursive registry read fixture");
	hive_node_h root=hivex_root(hive.hive),child=regedit_node(&hive,"Child",false);
	hive_node_h grandchild=regedit_node(&hive,"Child\\Grandchild",false);
	for(unsigned kind=0;kind<4;kind++){
		if(kind==0)fail_values=root;
		else if(kind==1)fail_children=root;
		else if(kind==2)fail_node_name=child;
		else fail_value_key=hivex_node_get_value(hive.hive,root,"");
		errno=0;
		check(regedit_list(&hive,"",output)<0&&errno==EIO,"list propagates collection and name read errors");
		errno=0;
		check(regedit_dump(&hive,"",output)<0&&errno==EIO,"dump propagates collection and name read errors");
		check(read_cli(path,"list")==1&&read_cli(path,"dump")==1,"list and dump CLI return failure on read errors");
		fail_values=fail_children=fail_node_name=fail_value_key=0;
	}
	for(unsigned kind=0;kind<3;kind++){
		if(kind==0)fail_values=grandchild;
		else if(kind==1)fail_children=grandchild;
		else fail_node_name=grandchild;
		errno=0;
		check(regedit_dump(&hive,"",output)<0&&errno==EIO,"recursive dump propagates deep subtree failures");
		check(read_cli(path,"dump")==1,"recursive CLI dump returns failure for a deep subtree");
		fail_values=fail_children=fail_node_name=0;
	}
	check(read_cli(path,"list")==0&&read_cli(path,"dump")==0,"valid CLI reads still succeed after fault checks");
	fclose(output),regedit_close(&hive),unlink(path);
	unlink(TEST_DIRECTORY "/read-faults.out"),unlink(TEST_DIRECTORY "/fault-cli.log");
}

static void string_creation(bool path_element,bool pending){
	const char*path=TEST_DIRECTORY "/string-faults.hive";
	bcd_guid guid;
	uint32_t type=path_element?0x12000002:0x12000004;
	const char*key=path_element?"12000002":"12000004";
	char text[2053];
	memset(text,'x',sizeof(text)-1),text[sizeof(text)-1]=0;
	check(gui_test_prepare_bcd(path)==0&&bcd_guid_parse(
		"{9dea862c-5cdd-4e70-acc1-f32b344d4795}",&guid),"prepare a string allocation fixture");
	bcd_store*store=bcd_store_open(path,true);
	bcd_object*object=bcd_store_create_object(store,&guid,0x10100002,NULL);
	check(object&&bcd_store_commit(store)==0,"commit an object without description or path");
	if(pending)check(bcd_object_set_string(object,0x12000005,"pending")==0,"prepare an unrelated pending string");
	fail_malloc_length=sizeof(text)*4;
	int result=path_element?bcd_object_set_string(object,type,text):bcd_object_set_description(object,text);
	check(result<0&&errno==ENOMEM&&!fail_malloc_length,"fail the actual UTF-16 conversion allocation");
	check(!bcd_object_element_by_type(object,type)&&!hivex_node_get_child(store->hive,object->elements,key)&&
		store->dirty==pending&&!store->failed,"encoding failure leaves no node and retains prior model flags");
	check(bcd_store_set_timeout(store,7)==0&&bcd_store_commit(store)==0,"save an unrelated setting after failed creation");
	bcd_store_close(store);
	store=bcd_store_open(path,false),object=bcd_store_object(store,"{bootmgr}");
	check(object&&!bcd_object_element_by_type(object,type),"reopening finds no failed string placeholder");
	bcd_element*prior=bcd_object_element_by_type(object,0x12000005);
	char*saved=prior?bcd_element_string(prior):NULL;
	uint32_t timeout=0;
	check((pending?(saved&&!strcmp(saved,"pending")):!prior)&&bcd_store_timeout(store,&timeout)==0&&timeout==7,
		"later save preserves prior edits and the unrelated setting");
	free(saved),bcd_store_close(store),unlink(path);
}

static void typed_creation_failures(void){
	const char*path=TEST_DIRECTORY "/typed-faults.hive";
	bcd_guid guid;
	check(gui_test_prepare_bcd(path)==0&&bcd_guid_parse(
		"{9dea862c-5cdd-4e70-acc1-f32b344d4795}",&guid),"prepare typed creation fixture");
	bcd_store*store=bcd_store_open(path,true);
	bcd_object*object=bcd_store_create_object(store,&guid,0x10100002,"original");
	check(object&&bcd_store_commit(store)==0&&bcd_object_set_string(object,0x12000005,"pending")==0,
		"prepare a pending change before typed creation failures");
	const char*strings[]={"first","second"};
	fail_malloc_length=24;
	check(bcd_object_set_strings(object,0x24000002,strings,2)<0&&errno==ENOMEM&&!fail_malloc_length&&
		!bcd_object_element_by_type(object,0x24000002),"string-list preparation failure creates no placeholder");
	fail_malloc_length=156;
	check(bcd_object_set_guid_list(object,0x24000001,&guid,1)<0&&errno==ENOMEM&&!fail_malloc_length&&
		!bcd_object_element_by_type(object,0x24000001),"GUID-list conversion failure creates no placeholder");
	char text[2053];
	memset(text,'x',sizeof(text)-1),text[sizeof(text)-1]=0;
	fail_malloc_length=sizeof(text)*4;
	check(bcd_object_set_description(object,text)<0&&!fail_malloc_length,"existing string reports conversion allocation failure");
	char*description=bcd_object_description(object);
	check(description&&!strcmp(description,"original")&&!store->failed,"failed preparation preserves the existing string");
	free(description);
	fail_element_length=16;
	check(bcd_object_set_string(object,0x12000002,"payload")<0&&!bcd_object_element_by_type(object,0x12000002)&&
		store->dirty&&!store->failed,"failed new payload rolls back its isolated node and restores flags");
	fail_element_length=SIZE_MAX;
	check(bcd_store_set_timeout(store,8)==0&&bcd_store_commit(store)==0,"save after rolled-back typed creations");
	fail_element_length=16,fail_delete=true;
	check(bcd_object_set_string(object,0x12000002,"payload")<0&&store->failed,
		"failed rollback poisons the store");
	fail_element_length=SIZE_MAX,fail_delete=false;
	check(bcd_store_set_timeout(store,9)==0&&bcd_store_commit(store)<0&&errno==EIO,
		"an incomplete rollback cannot be committed later");
	bcd_store_close(store);
	store=bcd_store_open(path,false),object=bcd_store_object(store,"{bootmgr}");
	bcd_element*prior=bcd_object_element_by_type(object,0x12000005);
	char*saved=prior?bcd_element_string(prior):NULL;
	uint32_t timeout=0;
	check(saved&&!strcmp(saved,"pending")&&bcd_store_timeout(store,&timeout)==0&&timeout==8&&
		!bcd_object_element_by_type(object,0x12000002)&&!bcd_object_element_by_type(object,0x24000001)&&
		!bcd_object_element_by_type(object,0x24000002),"reopened store contains prior edits and no failed typed elements");
	free(saved),bcd_store_close(store),unlink(path);
}

static size_t read_bytes(const char*path,unsigned char*data,size_t size){
	FILE*file=fopen(path,"rb");
	if(!file)return 0;
	size_t length=fread(data,1,size,file);
	fclose(file);
	return length;
}

static unsigned file_count(const char*directory){
	DIR*stream=opendir(directory);
	struct dirent*entry;
	unsigned count=0;
	if(!stream)return 0;
	while((entry=readdir(stream)))
		if(strcmp(entry->d_name,".")&&strcmp(entry->d_name,".."))count++;
	closedir(stream);
	return count;
}

static void replace_failures(bool boot){
	char directory[]=TEST_DIRECTORY "/replace.XXXXXX",path[512];
	static unsigned char before[65536],after[65536];
	static const int errors[]={ENOSPC,EIO,EXDEV,EIO};
	regedit_hive hive;
	bcd_store*store=NULL;
	bcd_object*object=NULL;
	struct stat status;
	if(!mkdtemp(directory)){check(false,"create replacement directory");return;}
	snprintf(path,sizeof(path),"%s/input.hive",directory);
	if(boot?gui_test_prepare_bcd(path):gui_test_make_hive(path)){
		check(false,"make replacement fixture");return;
	}
	/* Before opening: a change after it refuses the replacement. */
	check(chmod(path,0640)==0,"give the replaced file its own mode");
	if(boot){
		if(!(store=bcd_store_open(path,true))||
			!(object=bcd_store_create_object(store,NULL,0x10200003,"Source"))){
			check(false,"open BCD replacement fixture");return;
		}
	}else if(regedit_open(&hive,path,false)||regedit_mkdir(&hive,"Child")){
		check(false,"open registry replacement fixture");return;
	}
	size_t length=read_bytes(path,before,sizeof(before));
	check(length&&length<sizeof(before),"snapshot the file to replace");
	/* Short write, file flush, rename, then the directory flush after it. */
	for(unsigned fault=0;fault<4;fault++){
		fail_commit=fault==0,fail_rename=fault==2;
		fail_sync=fault==1?1:fault==3?2:0,sync_calls=0;
		errno=0;
		int result=boot?bcd_store_commit(store):regedit_commit(&hive);
		int error=errno;
		fail_commit=fail_rename=false,fail_sync=0;
		check(result<0&&error==errors[fault],"a failed replacement reports its error");
		bool unchanged=read_bytes(path,after,sizeof(after))==length&&!memcmp(before,after,length);
		check(fault==3?!unchanged:unchanged,
			"only a replacement which was renamed changes the file");
		check(file_count(directory)==1,"a failed replacement leaves no temporary file");
		check((boot?bcd_store_dirty(store):hive.dirty)==(fault!=3),
			"only a replacement which was not renamed stays pending");
	}
	check((boot?bcd_store_commit(store):regedit_commit(&hive))==0,"a later commit succeeds");
	check(!stat(path,&status)&&(status.st_mode&07777)==0640&&file_count(directory)==1,
		"replacement keeps the mode and leaves one file");
	/* Another writer between opening and committing is not overwritten. */
	regedit_hive other;
	bcd_store*second=NULL;
	bool changed=boot?
		(second=bcd_store_open(path,true))&&
		bcd_store_create_object(second,NULL,0x10200003,"Other")&&
		!bcd_store_commit(second)&&
		bcd_store_create_object(store,NULL,0x10200003,"Stale"):
		!regedit_open(&other,path,false)&&!regedit_mkdir(&other,"Other")&&
		!regedit_commit(&other)&&!regedit_mkdir(&hive,"Stale");
	check(changed,"change the file behind an open hive");
	if(second)bcd_store_close(second);
	else if(!boot)regedit_close(&other);
	length=read_bytes(path,before,sizeof(before));
	errno=0;
	check((boot?bcd_store_commit(store):regedit_commit(&hive))<0&&errno==ESTALE&&
		read_bytes(path,after,sizeof(after))==length&&!memcmp(before,after,length)&&
		file_count(directory)==1,"a changed file is not replaced");
	if(boot)bcd_store_close(store);
	else regedit_close(&hive);
	unlink(path),rmdir(directory);
}

int main(void){
	readonly_import();
	replace_failures(false),replace_failures(true);
	registry_reads();
	for(unsigned pending=0;pending<2;pending++)string_creation(false,pending),string_creation(true,pending);
	typed_creation_failures();
	regedit_hive hive;
	const char*path=TEST_DIRECTORY "/faults.hive";
	const char*output=TEST_DIRECTORY "/faults.reg";
	check(gui_test_make_hive(path)==0&&regedit_open(&hive,path,false)==0,"create fault fixture");
	check(regedit_mkdir(&hive,"Child")==0,"prepare a named key for export conversion failure");
	FILE*file=fopen(output,"wb");
	if(!file)return 2;
	fputs("existing",file),fclose(file);
	fail_name=true;
	int result=regedit_export(&hive,"",output);
	fail_name=false;
	check(result<0&&sentinel(output),"conversion failure preserves preexisting export output");
	fail_write=true;
	result=regedit_export(&hive,"",output);
	fail_write=false;
	check(result<0&&sentinel(output),"write failure preserves preexisting export output");
	file=fopen(output,"wb");
	if(!file)return 2;
	fputs("[\\]\n\"Name\"=\"text\"garbage\n",file),fclose(file);
	for(unsigned attempt=0;attempt<16;attempt++)
		check(regedit_import(&hive,output,"")<0,"reject trailing text after a quoted import value");
	regedit_close(&hive);
	check(gui_test_prepare_bcd(path)==0,"create BCD fault fixture");
	bcd_store*store=bcd_store_open(path,true);
	bcd_object*source=bcd_store_create_object(store,NULL,0x10200003,"Source");
	check(source&&bcd_store_commit(store)==0,"commit baseline object");
	if(!source)return 2;
	fail_values=source->description;
	check(!bcd_store_copy_object(store,source,NULL,"Copy"),"copy propagates value-read failures");
	fail_values=0;
	check(object_count(store)==1&&!bcd_store_dirty(store),"value-read failure rolls back subtree and dirty state");
	fail_children=source->elements;
	check(!bcd_store_copy_object(store,source,NULL,"Copy"),"copy propagates child-read failures");
	fail_children=0;
	check(object_count(store)==1,"child-read failure leaves no partial copy");
	fail_description=true;
	check(!bcd_store_create_object(store,NULL,0x10200003,"Fail"),"create reports failed description allocation");
	check(object_count(store)==1,"create unlinks its cached object after failure");
	check(!bcd_store_copy_object(store,source,NULL,"Fail"),"copy reports failed description allocation");
	fail_description=false;
	check(object_count(store)==1&&!bcd_store_dirty(store)&&bcd_store_commit(store)==0,
		"failed cached create/copy operations cannot leak into a later commit");
	fail_element_length=0;
	check(!bcd_object_create_element(source,0x11000001),"element creation reports initial value-write failure");
	fail_element_length=SIZE_MAX;
	check(!bcd_object_element_by_type(source,0x11000001)&&
		!hivex_node_get_child(store->hive,source->elements,"11000001")&&!bcd_store_dirty(store),
		"failed initial value write removes the element node and restores dirty state");
	fail_element_allocation=true;
	check(!bcd_object_create_element(source,0x11000001),"element creation reports cache allocation failure");
	fail_element_allocation=false;
	check(!bcd_object_element_by_type(source,0x11000001)&&
		!hivex_node_get_child(store->hive,source->elements,"11000001")&&!bcd_store_dirty(store),
		"cache allocation failure leaves no incomplete element");
	check(bcd_object_set_description(source,"Pending edit")==0,"prepare a prior dirty change");
	fail_element_length=BCD_DEVICE_SIZE;
	check(bcd_object_set_device_text(source,0x11000001,"boot")<0,
		"typed element creation reports payload-write failure");
	fail_element_length=SIZE_MAX;
	check(!bcd_object_element_by_type(source,0x11000001)&&bcd_store_dirty(store)&&
		bcd_store_commit(store)==0,"payload failure preserves prior edits and removes only the failed element");
	bcd_store_close(store);
	store=bcd_store_open(path,false);
	check(store&&object_count(store)==1,"reopened store contains only the original object");
	bcd_object**objects=bcd_store_objects(store);
	check(objects&&objects[0]&&!bcd_object_element_by_type(objects[0],0x11000001),
		"later commit never persists an empty element from a failed edit");
	free(objects);
	bcd_store_close(store),unlink(path),unlink(output);
	printf("winreg fault tests: %u failure(s)\n",failures);
	return failures?1:0;
}
