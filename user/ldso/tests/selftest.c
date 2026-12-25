/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<dlfcn.h>
#include<elf.h>
#include<elf-native.h>
#include<fcntl.h>
#include<link.h>
#include<pthread.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<syscall.h>
#include<kernel/task/syscall.h>
#include<sys/reboot.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/auxv.h>
#include<sys/prctl.h>
#include<unistd.h>

extern void test_reloc_cache(void(*check)(bool,const char*));

#define PLUGIN "/usr/lib/libdlopen-plugin.so"
#define DEPENDENCY "/usr/lib/dlopen/libdlopen-dep.so"
#define USER_PLUGIN "libdlopen-user.so"
#define TLS_PLUGIN "/usr/lib/libdlopen-tls.so"
#define BAD_PLUGIN "/usr/lib/libdlopen-bad.so"
#define SCOPE_ROOT "/usr/lib/dlopen/libdlopen-scope-root.so"
#define SCOPE_MID "/usr/lib/dlopen/libdlopen-scope-mid.so"
#define ORDER_ROOT "/usr/lib/dlopen/libdlopen-order-root.so"
#define SHARED_A "/usr/lib/dlopen/libdlopen-shared-a.so"
#define SHARED_B "/usr/lib/dlopen/libdlopen-shared-b.so"
#define SHARED_DEP "/usr/lib/dlopen/libdlopen-shared-dep.so"
#define MANY_DEPS "/tmp/libdlopen-many-deps.so"

static unsigned passed,failed,event_count;
static int events[16];

static void check(bool condition,const char*name){
	printf("dlopen selftest: %s: %s\n",condition?"ok":"FAIL",name);
	if(condition)passed++;
	else{
		printf("FAIL: dlopen: %s\n",name);
		failed++;
	}
}

static void expect_error(const char*name,const char*text){
	char*message=dlerror();
	check(message&&strstr(message,text),name);
	check(!dlerror(),"dlerror reports an error only once");
}

static void observe(int event){
	if(event_count<sizeof(events)/sizeof(*events))events[event_count++]=event;
}

static bool saw_fini_order(void){
	return event_count==4&&events[0]==3&&events[1]==4&&events[2]==5&&
		events[3]==6;
}

static void test_local_lifecycle(void){
	void*h,*again,*dependency,*probe;
	int(*value)(void),(*order)(void);
	void(*set_observer)(void(*)(int));
	event_count=0;
	h=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
	check(h!=NULL,"a plugin loads with an absolute path");
	if(!h){
		expect_error("a failed open reports the library name",PLUGIN);
		return;
	}
	order=dlsym(h,"plugin_init_order");
	check(order&&order()==1,"dependencies run constructors before their users");
	set_observer=dlsym(h,"plugin_observe");
	if(set_observer)set_observer(observe);
	value=dlsym(h,"plugin_value");
	check(value&&value()==42,"symbols resolve through a dependency");
	check(!dlsym(RTLD_DEFAULT,"plugin_value"),
		"RTLD_DEFAULT ignores a local object");
	expect_error("local lookup failure has a useful message","symbol not found");
	again=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
	check(again==h,"reopening a local object returns the same handle");
	check(dlclose(again)==0,"one reference closes without unloading");
	check(event_count==0,"destructors wait for the last reference");
	dependency=dlopen(DEPENDENCY,RTLD_NOW|RTLD_NOLOAD);
	check(dependency!=NULL,"RTLD_NOLOAD finds a dependency");
	if(dependency)check(dlclose(dependency)==0,"a dependency handle closes");
	probe=dlopen(PLUGIN,RTLD_NOW|RTLD_NOLOAD);
	check(probe==h,"RTLD_NOLOAD finds the loaded plugin");
	if(probe)check(dlclose(probe)==0,"a NOLOAD handle releases its reference");
	check(dlclose(h)==0,"the last reference closes the plugin");
	check(saw_fini_order(),"destructors run user first, then dependency");
	check(!dlopen(PLUGIN,RTLD_NOW|RTLD_NOLOAD),"an unloaded plugin is gone");
	expect_error("NOLOAD reports an unloaded library","not loaded");
	check(!dlopen(DEPENDENCY,RTLD_NOW|RTLD_NOLOAD),
		"the dependency unloads with its user");
	(void)dlerror();
}

struct phdr_check{
	unsigned found,writable_executable;
};

static int visit_phdr(struct dl_phdr_info*info,size_t size,void*data){
	struct phdr_check*result=data;
	(void)size;
	if(info->dlpi_name&&strstr(info->dlpi_name,"libdlopen-plugin.so")){
		result->found++;
		for(dlpi_phnum_t i=0;i<info->dlpi_phnum;i++){
			const dlpi_phdr_t*ph=&info->dlpi_phdr[i];
			if(ph->p_type==PT_LOAD&&
				(ph->p_flags&(PF_W|PF_X))==(PF_W|PF_X))
				result->writable_executable++;
		}
	}
	return 0;
}

static int stop_phdr(struct dl_phdr_info*info,size_t size,void*data){
	unsigned*calls=data;
	(void)info;
	(void)size;
	(*calls)++;
	return *calls==2;
}

static void test_global_lifecycle(void){
	void*h,*again;
	int(*value)(void),(*dependency)(void);
	Dl_info info={0};
	Dl_info nearest={0};
	unsigned calls=0;
	int local=0;
	struct phdr_check headers={0};
	event_count=0;
	h=dlopen(PLUGIN,RTLD_NOW|RTLD_GLOBAL);
	check(h!=NULL,"a plugin loads into the global scope");
	if(!h){
		expect_error("a global open failure reports the library",PLUGIN);
		return;
	}
	value=dlsym(RTLD_DEFAULT,"plugin_value");
	check(value&&value()==42,"RTLD_DEFAULT searches a global object");
	dependency=dlsym(RTLD_DEFAULT,"dep_value");
	check(dependency&&dependency()==41,
		"promoting an object also promotes its dependencies");
	check(dlsym(h,"plugin_value")==(void*)value,"handle and global lookup agree");
	check(dladdr((const void*)value,&info)&&info.dli_fname&&
		!strcmp(info.dli_fname,PLUGIN)&&info.dli_sname&&
		(!strcmp(info.dli_sname,"plugin_value")||
		!strcmp(info.dli_sname,"plugin_value_alias"))&&
		info.dli_saddr==(void*)value,
		"dladdr identifies the object and exact symbol");
	check(dladdr((const char*)value+1,&nearest)&&
		nearest.dli_saddr==(void*)value,
		"dladdr returns the nearest preceding symbol and its address");
	check(!dladdr((const char*)info.dli_fbase+1,&nearest)&&!dlerror(),
		"dladdr reports an address below every symbol without an error");
	local=0;
	check(!dladdr(&local,&nearest)&&!dlerror(),
		"dladdr reports an unmapped address without an error");
	check(dl_iterate_phdr(visit_phdr,&headers)==0&&headers.found==1&&
		headers.writable_executable==0,
		"dl_iterate_phdr reports the object with writable and executable pages apart");
	check(dl_iterate_phdr(stop_phdr,&calls)==1&&calls==2,
		"dl_iterate_phdr stops when its callback returns nonzero");
	again=dlopen(PLUGIN,RTLD_LAZY|RTLD_LOCAL);
	check(again==h,"RTLD_LAZY reopens a relocated object");
	if(again)check(dlclose(again)==0,"the reopened reference closes");
	check(dlclose(h)==0,"the global reference unloads the plugin");
	check(!dlsym(RTLD_DEFAULT,"plugin_value"),
		"global symbols disappear with their object");
	expect_error("a symbol in an unloaded object is not found","symbol not found");
}

static void test_home_lifecycle(void){
	void*h,*probe;
	int(*value)(void),(*found)(void);
	Dl_info info={0};
	h=dlopen(USER_PLUGIN,RTLD_NOW|RTLD_GLOBAL|RTLD_NODELETE);
	check(h!=NULL,"a bare name loads from $HOME/.local/lib");
	if(!h){
		expect_error("home library failure reports its name",USER_PLUGIN);
		return;
	}
	value=dlsym(h,"user_plugin_value");
	check(value&&value()==7,"the home library exports its function");
	check(value&&dladdr((const void*)value,&info)&&info.dli_fname&&
		strstr(info.dli_fname,"/.local/lib/libdlopen-user.so"),
		"the home library path is recorded");
	check(dlclose(h)==0,"a RTLD_NODELETE object accepts its last close");
	check(value&&value()==7,"RTLD_NODELETE keeps the object mapped");
	found=dlsym(RTLD_DEFAULT,"user_plugin_value");
	check(found==value,"RTLD_NODELETE keeps its global symbols");
	probe=dlopen(USER_PLUGIN,RTLD_NOW|RTLD_NOLOAD);
	check(probe==h,"RTLD_NOLOAD finds a nodelete object without references");
	if(probe)check(dlclose(probe)==0,"the nodelete probe closes cleanly");
}

static void test_scope_and_order(void){
	void*root,*mid_handle,*ordered;
	int(*root_value)(void),(*mid_value)(void),(*leaf_value)(void);
	int(*order_value)(void),(*order_root_value)(void);
	root=dlopen(SCOPE_ROOT,RTLD_NOW|RTLD_LOCAL);
	check(root!=NULL,"an object with an indirect dependency loads");
	if(!root){
		expect_error("an indirect dependency failure names the object",SCOPE_ROOT);
		return;
	}
	root_value=dlsym(root,"scope_root_value");
	mid_value=dlsym(root,"mid_value");
	check(root_value&&root_value()==13,
		"relocation resolves a symbol through an indirect dependency");
	check(mid_value&&mid_value()==12,
		"handle lookup finds a direct dependency");
	check(!dlsym(root,"leaf_value"),
		"handle lookup hides an indirect dependency symbol");
	expect_error("an indirect handle lookup reports a missing symbol",
		"symbol not found");
	mid_handle=dlopen(SCOPE_MID,RTLD_NOW|RTLD_NOLOAD);
	check(mid_handle!=NULL,"RTLD_NOLOAD finds the indirect dependency owner");
	leaf_value=mid_handle?dlsym(mid_handle,"leaf_value"):NULL;
	check(leaf_value&&leaf_value()==11,
		"a direct dependency handle exposes its own dependency symbol");
	if(mid_handle)check(dlclose(mid_handle)==0,"the middle handle closes");
	check(dlclose(root)==0,"the indirect hierarchy unloads");

	ordered=dlopen(ORDER_ROOT,RTLD_NOW|RTLD_LOCAL);
	check(ordered!=NULL,"an object with competing direct dependencies loads");
	if(!ordered){
		expect_error("an order fixture failure names the object",ORDER_ROOT);
		return;
	}
	order_value=dlsym(ordered,"order_value");
	order_root_value=dlsym(ordered,"order_root_value");
	check(order_value&&order_value()==1,
		"handle lookup follows direct dependency order");
	check(order_root_value&&order_root_value()==31,
		"relocation follows direct dependency order");
	check(dlsym(ordered,"order_first_marker")&&
		dlsym(ordered,"order_second_marker"),
		"both competing dependencies remain loaded");
	check(dlclose(ordered)==0,"the competing dependency graph unloads");
}

static void test_shared_dependency(void){
	void*a,*b;
	int(*value)(void),(*init_count)(void),(*fini_count)(void);
	void(*set_observer)(void(*)(int));
	event_count=0;
	a=dlopen(SHARED_A,RTLD_NOW|RTLD_LOCAL);
	b=dlopen(SHARED_B,RTLD_NOW|RTLD_LOCAL);
	check(a&&b,"two objects load with a shared dependency");
	if(!a||!b){
		if(a)(void)dlclose(a);
		if(b)(void)dlclose(b);
		return;
	}
	value=dlsym(b,"shared_dep_value");
	init_count=dlsym(b,"shared_dep_init_count");
	fini_count=dlsym(b,"shared_dep_fini_count");
	set_observer=dlsym(b,"shared_dep_set_observer");
	check(value&&value()==31,"the shared dependency exports its value");
	check(init_count&&init_count()==1,
		"a shared dependency runs its constructor once");
	if(set_observer)set_observer(observe);
	check(dlclose(a)==0,"one shared dependency user closes");
	check(fini_count&&fini_count()==0&&event_count==0,
		"a shared dependency stays live while another user remains");
	check(dlclose(b)==0,"the last shared dependency user closes");
	check(event_count==1&&events[0]==6,
		"a shared dependency runs its destructor once");
	check(!dlopen(SHARED_DEP,RTLD_NOW|RTLD_NOLOAD),
		"a shared dependency unloads with its last user");
	(void)dlerror();
}

static void test_errors(void){
	void*h;
	event_count=0;
	check(!dlopen("/usr/lib/libdlopen-missing.so",RTLD_NOW),
		"a missing library returns no handle");
	expect_error("a missing library names the requested path","libdlopen-missing.so");
	check(!dlopen(PLUGIN,RTLD_DEEPBIND),"unsupported flags are rejected");
	expect_error("unsupported flags have a clear error","unsupported dlopen flags");
	check(!dlsym((void*)(uintptr_t)0x1234,"plugin_value"),
		"an invalid handle returns no symbol");
	expect_error("an invalid handle has a clear error","invalid library handle");
	check(!dlsym(RTLD_NEXT,"plugin_value"),"RTLD_NEXT is explicitly unsupported");
	expect_error("RTLD_NEXT reports why it failed","RTLD_NEXT is not supported");
	h=dlopen(TLS_PLUGIN,RTLD_NOW|RTLD_LOCAL);
	check(!h,"an object with static TLS is rejected");
	expect_error("dynamic TLS failure names the unsupported feature",
		"thread-local storage is not supported");
}

static void test_failed_load_rollback(void){
	void*h,*probe;
	int(*value)(void);
	void(*set_observer)(void(*)(int));
	event_count=0;
	h=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
	check(h!=NULL,"a user loads before a failed shared user");
	if(h){
		set_observer=dlsym(h,"plugin_observe");
		if(set_observer)set_observer(observe);
	}
	check(!dlopen(BAD_PLUGIN,RTLD_NOW|RTLD_LOCAL),
		"an undefined symbol fails the load");
	expect_error("relocation failure names the symbol","undefined symbol");
	value=h?dlsym(h,"plugin_value"):NULL;
	check(value&&value()==42,
		"a failed load leaves an existing shared dependency intact");
	probe=dlopen(DEPENDENCY,RTLD_NOW|RTLD_NOLOAD);
	check(probe!=NULL,"the loaded user still owns a dependency reference");
	if(probe)(void)dlclose(probe);
	if(h)check(dlclose(h)==0,"the surviving user closes");
	check(saw_fini_order(),"rollback does not duplicate destructor calls");
	probe=dlopen(DEPENDENCY,RTLD_NOW|RTLD_NOLOAD);
	check(!probe,"the dependency unloads after rollback and final close");
	if(probe)(void)dlclose(probe);
	(void)dlerror();
}

#if __SIZEOF_POINTER__==8
typedef Elf64_Ehdr Test_Ehdr;
typedef Elf64_Phdr Test_Phdr;
typedef Elf64_Dyn Test_Dyn;
typedef Elf64_Rela Test_Reloc;
#define TEST_DT_RELOC DT_RELA
#define TEST_DT_RELOCSZ DT_RELASZ
#define TEST_EH_CLASS ELFCLASS64
#define TEST_EH_MACHINE ELF_NATIVE_MACHINE
#else
typedef Elf32_Ehdr Test_Ehdr;
typedef Elf32_Phdr Test_Phdr;
typedef Elf32_Dyn Test_Dyn;
typedef Elf32_Rel Test_Reloc;
#define TEST_DT_RELOC DT_REL
#define TEST_DT_RELOCSZ DT_RELSZ
#define TEST_EH_CLASS ELFCLASS32
#define TEST_EH_MACHINE ELF_NATIVE_MACHINE
#endif

static void init_test_eh(Test_Ehdr*eh){
	memset(eh,0,sizeof(*eh));
	eh->e_ident[EI_MAG0]=ELFMAG0;
	eh->e_ident[EI_MAG1]=ELFMAG1;
	eh->e_ident[EI_MAG2]=ELFMAG2;
	eh->e_ident[EI_MAG3]=ELFMAG3;
	eh->e_ident[EI_CLASS]=TEST_EH_CLASS;
	eh->e_ident[EI_DATA]=ELFDATA2LSB;
	eh->e_ident[EI_VERSION]=EV_CURRENT;
	eh->e_type=ET_DYN;
	eh->e_machine=TEST_EH_MACHINE;
	eh->e_version=EV_CURRENT;
	eh->e_ehsize=sizeof(*eh);
	eh->e_phentsize=sizeof(Test_Phdr);
}

static int write_image(const char*path,const void*data,size_t size){
	FILE*file=fopen(path,"wb");
	int ok;
	if(!file)return 0;
	ok=fwrite(data,size,1,file)==1;
	if(fclose(file)!=0)ok=0;
	return ok;
}

static void test_malformed_elf(void){
	static const char bad_phdr[]="/tmp/libdlopen-bad-phdr.so";
	static const char bad_segment[]="/tmp/libdlopen-bad-segment.so";
	unsigned char header[sizeof(Test_Ehdr)+sizeof(Test_Phdr)]={0};
	Test_Ehdr*eh=(Test_Ehdr*)(void*)header;
	Test_Phdr*ph=(Test_Phdr*)(void*)(header+sizeof(*eh));
	init_test_eh(eh);
	eh->e_phoff=0x1000;
	eh->e_phnum=1;
	check(write_image(bad_phdr,header,sizeof(*eh))&&
		!dlopen(bad_phdr,RTLD_NOW),
		"a program header range outside the file is rejected");
	expect_error("an out-of-file program header has a clear error",
		"program headers exceed file");
	unlink(bad_phdr);

	memset(header,0,sizeof(header));
	init_test_eh(eh);
	eh->e_phoff=sizeof(*eh);
	eh->e_phnum=1;
	ph->p_type=PT_LOAD;
	ph->p_offset=0x1000;
	ph->p_filesz=1;
	ph->p_memsz=1;
	ph->p_flags=PF_R;
	ph->p_align=1;
	check(write_image(bad_segment,header,sizeof(header))&&
		!dlopen(bad_segment,RTLD_NOW),
		"a load segment outside the file is rejected");
	expect_error("an out-of-file load segment has a clear error",
		"segment exceeds file");
	unlink(bad_segment);
}

static void test_many_dependencies(void){
	static const char dependency[]="/usr/lib/dlopen/libdlopen-dep.so";
	static const char path[]=MANY_DEPS;
	unsigned char image[0x500]={0};
	Test_Ehdr*eh=(Test_Ehdr*)(void*)image;
	Test_Phdr*ph=(Test_Phdr*)(void*)(image+sizeof(*eh));
	Test_Dyn*dyn=(Test_Dyn*)(void*)(image+0x200);
	uint32_t*hash=(uint32_t*)(void*)(image+0x420);
	char*strings=(char*)(void*)(image+0x430);
	size_t dynamic_count=0;
	void*probe;
	init_test_eh(eh);
	eh->e_phoff=sizeof(*eh);
	eh->e_phnum=2;
	ph[0].p_type=PT_LOAD;
	ph[0].p_offset=0;
	ph[0].p_vaddr=0;
	ph[0].p_filesz=sizeof(image);
	ph[0].p_memsz=sizeof(image);
	ph[0].p_flags=PF_R|PF_W;
	ph[0].p_align=0x1000;
	strings[0]=0;
	strcpy(strings+1,dependency);
	for(unsigned i=0;i<17;i++){
		dyn[dynamic_count].d_tag=DT_NEEDED;
		dyn[dynamic_count++].d_un.d_val=1;
	}
	dyn[dynamic_count].d_tag=DT_SYMTAB;
	dyn[dynamic_count++].d_un.d_ptr=0x400;
	dyn[dynamic_count].d_tag=DT_STRTAB;
	dyn[dynamic_count++].d_un.d_ptr=0x430;
	dyn[dynamic_count].d_tag=DT_HASH;
	dyn[dynamic_count++].d_un.d_ptr=0x420;
	dyn[dynamic_count].d_tag=DT_NULL;
	dyn[dynamic_count++].d_un.d_val=0;
	ph[1].p_type=PT_DYNAMIC;
	ph[1].p_offset=0x200;
	ph[1].p_vaddr=0x200;
	ph[1].p_filesz=dynamic_count*sizeof(*dyn);
	ph[1].p_memsz=ph[1].p_filesz;
	ph[1].p_flags=PF_R;
	hash[0]=1;
	hash[1]=1;
	hash[2]=0;
	hash[3]=0;
	check(write_image(path,image,sizeof(image))&&
		!dlopen(path,RTLD_NOW|RTLD_LOCAL),
		"an object with more than sixteen dependencies is rejected");
	expect_error("the dependency limit reports the object","too many dependencies");
	probe=dlopen(dependency,RTLD_NOW|RTLD_NOLOAD);
	check(!probe,"a dependency limit failure rolls back loaded references");
	if(probe)(void)dlclose(probe);
	unlink(path);
	(void)dlerror();
}

static void test_bad_hash(void){
	static const char path[]="/tmp/libdlopen-bad-hash.so";
	unsigned char image[0x400]={0};
	Test_Ehdr*eh=(Test_Ehdr*)(void*)image;
	Test_Phdr*ph=(Test_Phdr*)(void*)(image+sizeof(*eh));
	Test_Dyn*dyn=(Test_Dyn*)(void*)(image+0x200);
	size_t dynamic_count=0;
	init_test_eh(eh);
	eh->e_phoff=sizeof(*eh);
	eh->e_phnum=2;
	ph[0].p_type=PT_LOAD;
	ph[0].p_offset=0;
	ph[0].p_vaddr=0;
	ph[0].p_filesz=sizeof(image);
	ph[0].p_memsz=sizeof(image);
	ph[0].p_flags=PF_R|PF_W;
	ph[0].p_align=0x1000;
	dyn[dynamic_count].d_tag=DT_SYMTAB;
	dyn[dynamic_count++].d_un.d_ptr=0x380;
	dyn[dynamic_count].d_tag=DT_STRTAB;
	dyn[dynamic_count++].d_un.d_ptr=0x390;
	dyn[dynamic_count].d_tag=DT_GNU_HASH;
	dyn[dynamic_count++].d_un.d_ptr=0x300;
	dyn[dynamic_count].d_tag=DT_NULL;
	dyn[dynamic_count++].d_un.d_val=0;
	ph[1].p_type=PT_DYNAMIC;
	ph[1].p_offset=0x200;
	ph[1].p_vaddr=0x200;
	ph[1].p_filesz=dynamic_count*sizeof(*dyn);
	ph[1].p_memsz=ph[1].p_filesz;
	ph[1].p_flags=PF_R;
	check(write_image(path,image,sizeof(image))&&
		!dlopen(path,RTLD_NOW|RTLD_LOCAL),
		"an object with an invalid hash table is rejected");
	expect_error("an invalid hash table has a clear error",
		"cannot parse dynamic section");
	unlink(path);
	(void)dlerror();
}

static void test_relocation_ranges(void){
	static const char path[]="/tmp/libdlopen-relocation-ranges.so";
	unsigned char image[0x800]={0};
	Test_Ehdr*eh=(Test_Ehdr*)(void*)image;
	Test_Phdr*ph=(Test_Phdr*)(void*)(image+sizeof(*eh));
	Test_Dyn*dyn=(Test_Dyn*)(void*)(image+0x200);
	Test_Reloc*rel=(Test_Reloc*)(void*)(image+0x400);
	uint32_t*hash=(uint32_t*)(void*)(image+0x3b0);
	static const size_t offsets[]={0x700,0x708,0x2000,0x800-sizeof(uintptr_t)};
	static const size_t invalid[]={0x800-sizeof(uintptr_t)+1,0x800,0x1000,0x2100};
	void*handle;
	init_test_eh(eh);
	eh->e_phoff=sizeof(*eh);
	eh->e_phnum=3;
	ph[0]=(Test_Phdr){.p_type=PT_LOAD,.p_filesz=sizeof(image),
		.p_memsz=sizeof(image),.p_flags=PF_R|PF_W,.p_align=0x1000};
	ph[1]=(Test_Phdr){.p_type=PT_LOAD,.p_vaddr=0x2000,
		.p_memsz=0x100,.p_flags=PF_R|PF_W,.p_align=0x1000};
	ph[2]=(Test_Phdr){.p_type=PT_DYNAMIC,.p_offset=0x200,.p_vaddr=0x200,
		.p_filesz=7*sizeof(*dyn),.p_memsz=7*sizeof(*dyn),.p_flags=PF_R};
	dyn[0]=(Test_Dyn){.d_tag=DT_SYMTAB,.d_un.d_ptr=0x380};
	dyn[1]=(Test_Dyn){.d_tag=DT_STRTAB,.d_un.d_ptr=0x500};
	dyn[2]=(Test_Dyn){.d_tag=DT_HASH,.d_un.d_ptr=0x3b0};
	dyn[3]=(Test_Dyn){.d_tag=TEST_DT_RELOC,.d_un.d_ptr=0x400};
	dyn[4]=(Test_Dyn){.d_tag=TEST_DT_RELOCSZ,.d_un.d_val=4*sizeof(*rel)};
	dyn[5]=(Test_Dyn){.d_tag=DT_NEEDED,.d_un.d_val=1};
	strcpy((char*)image+0x501,DEPENDENCY);
	hash[0]=hash[1]=1;
	for(unsigned i=0;i<4;i++){
		rel[i].r_offset=offsets[i];
#if defined(__x86_64__)
		rel[i].r_info=R_X86_64_RELATIVE;
#elif defined(__aarch64__)
		rel[i].r_info=R_AARCH64_RELATIVE;
#elif defined(__riscv)
		rel[i].r_info = R_RISCV_RELATIVE;
#else
		rel[i].r_info=R_ARM_RELATIVE;
#endif
	}
	check(write_image(path,image,sizeof(image)),"write a relocation range fixture");
	handle=dlopen(path,RTLD_NOW|RTLD_LOCAL);
	check(handle!=NULL,"relocations cross writable segments and end at their boundary");
	if(handle)dlclose(handle);
	for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++){
		rel[3].r_offset=invalid[i];
		check(write_image(path,image,sizeof(image)),"write an invalid relocation target");
		handle=dlopen(path,RTLD_NOW|RTLD_LOCAL);
		check(!handle,"relocation targets in holes or beyond segment bounds are rejected");
		if(handle)dlclose(handle);
		expect_error("a relocation range failure reports its cause",
			"outside writable segment");
		handle=dlopen(path,RTLD_NOW|RTLD_NOLOAD);
		check(!handle,"rollback removes the partially relocated object");
		if(handle)dlclose(handle);
		handle=dlopen(DEPENDENCY,RTLD_NOW|RTLD_NOLOAD);
		check(!handle,"relocation rollback releases a freshly loaded dependency");
		if(handle)dlclose(handle);
		(void)dlerror();
	}
	rel[3].r_offset=0x2008;
	ph[1].p_flags=PF_R;
	check(write_image(path,image,sizeof(image)),"write a read-only relocation target");
	handle=dlopen(path,RTLD_NOW|RTLD_LOCAL);
	check(!handle,"a cached writable range does not admit a read-only segment");
	if(handle)dlclose(handle);
	expect_error("a read-only relocation target reports its cause","outside writable segment");
	ph[1].p_flags=PF_R|PF_W;
	check(write_image(path,image,sizeof(image)),"restore the relocation fixture after rollback");
	handle=dlopen(path,RTLD_NOW|RTLD_LOCAL);
	check(handle!=NULL,"the real loader lock and module slots remain usable after rollback");
	if(handle)dlclose(handle);
	unlink(path);
}

static void test_main_handle(void){
	void*h=dlopen(NULL,RTLD_NOW);
	check(h!=NULL,"dlopen(NULL) returns the main program handle");
	check(dlclose(h)==0,"closing the main program handle is a no-op");
}

static void*load_thread(void*argument){
	unsigned i;
	(void)argument;
	for(i=0;i<50;i++){
		void*h=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
		int(*value)(void);
		if(!h)return (void*)1;
		value=dlsym(h,"plugin_value");
		if(!value||value()!=42){
			(void)dlclose(h);
			return (void*)2;
		}
		if(dlclose(h)!=0)return (void*)3;
	}
	return NULL;
}

static void test_threads(void){
	pthread_t threads[2];
	void*result[2]={0};
	int made[2];
	made[0]=pthread_create(&threads[0],NULL,load_thread,NULL)==0;
	made[1]=pthread_create(&threads[1],NULL,load_thread,NULL)==0;
	check(made[0]&&made[1],"two threads start concurrent loaders");
	if(made[0])pthread_join(threads[0],&result[0]);
	if(made[1])pthread_join(threads[1],&result[1]);
	check(made[0]&&made[1]&&!result[0]&&!result[1],
		"concurrent dlopen, dlsym and dlclose are serialized");
	check(!dlopen(PLUGIN,RTLD_NOW|RTLD_NOLOAD),
		"concurrent references leave no object behind");
	(void)dlerror();
}

typedef struct lookup_race{
	void*handle;
	pthread_t thread;
	int started,closed,result;
	bool created,valid;
}lookup_race;

static void*unload_thread(void*argument){
	lookup_race*race=argument;
	__atomic_store_n(&race->started,1,__ATOMIC_RELEASE);
	race->result=dlclose(race->handle);
	__atomic_store_n(&race->closed,1,__ATOMIC_RELEASE);
	return NULL;
}

static int lookup_while_locked(struct dl_phdr_info*info,size_t size,void*argument){
	lookup_race*race=argument;
	(void)size;
	if(!info->dlpi_name||strcmp(info->dlpi_name,PLUGIN))return 0;
	/* dl_iterate_phdr holds the real loader lock across this callback. */
	race->created=pthread_create(&race->thread,NULL,unload_thread,race)==0;
	if(!race->created)return 1;
	while(!__atomic_load_n(&race->started,__ATOMIC_ACQUIRE))
		syscall(SYS_sched_yield,0,0,0,0,0,0);
	for(unsigned i=0;i<256;i++){
		int(*value)(void)=dlsym(race->handle,"plugin_value");
		if(!value||value()!=42||!info->dlpi_phnum||
			info->dlpi_phdr[0].p_type==PT_NULL)race->valid=false;
		syscall(SYS_sched_yield,0,0,0,0,0,0);
	}
	if(__atomic_load_n(&race->closed,__ATOMIC_ACQUIRE))race->valid=false;
	return 1;
}

static void test_lookup_unload(void){
	lookup_race race={.valid=true};
	bool valid=true;
	race.handle=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
	check(race.handle!=NULL,"load an object for lookup versus final unload");
	if(!race.handle)return;
	dl_iterate_phdr(lookup_while_locked,&race);
	if(race.created)pthread_join(race.thread,NULL);
	else dlclose(race.handle);
	check(race.created&&race.valid&&race.closed&&!race.result,
		"real loader lock keeps symbols and program headers alive during pending unload");
	check(!dlsym(race.handle,"plugin_value"),"lookup after the final unload fails cleanly");
	expect_error("unloaded handle lookup reports its lifetime error","invalid library handle");
	for(unsigned i=0;i<32;i++){
		uintptr_t expected;
		race=(lookup_race){.handle=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL)};
		if(!race.handle){valid=false;break;}
		expected=(uintptr_t)dlsym(race.handle,"plugin_value");
		if(!expected||pthread_create(&race.thread,NULL,unload_thread,&race)){
			dlclose(race.handle);
			valid=false;
			break;
		}
		while(!__atomic_load_n(&race.started,__ATOMIC_ACQUIRE))
			syscall(SYS_sched_yield,0,0,0,0,0,0);
		for(unsigned j=0;j<256;j++){
			void*symbol=dlsym(race.handle,"plugin_value");
			char*error=dlerror();
			/* A returned address is not pinned after dlsym releases its lock. */
			if(symbol?((uintptr_t)symbol!=expected||error):
				(!error||!strstr(error,"invalid library handle")))valid=false;
			syscall(SYS_sched_yield,0,0,0,0,0,0);
		}
		pthread_join(race.thread,NULL);
		if(race.result||dlsym(race.handle,"plugin_value"))valid=false;
		(void)dlerror();
	}
	check(valid,"lookup racing final unload returns a symbol or a clean handle error");
}

static void test_address_reuse(void){
	uintptr_t previous=0;
	bool reused=false,valid=true;
	for(unsigned i=0;i<32;i++){
		void*handle=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
		int(*value)(void)=handle?dlsym(handle,"plugin_value"):NULL;
		if(!value||value()!=42){valid=false;if(handle)dlclose(handle);break;}
		if(previous==(uintptr_t)value)reused=true;
		previous=(uintptr_t)value;
		if(dlclose(handle)){valid=false;break;}
	}
	check(valid&&reused,"dlopen and dlclose relocate objects reusing the same virtual address");
}

static int child_probe(void){
	void*h=dlopen(PLUGIN,RTLD_NOW|RTLD_LOCAL);
	int(*value)(void);
	int rc=1;
	if(!h)return 1;
	value=dlsym(h,"plugin_value");
	if(value&&value()==42)rc=0;
	if(dlclose(h)!=0)rc=1;
	return rc;
}

static void test_bare_argv0(void){
	pid_t pid=fork();
	int status=0;
	if(pid==0){
		char*args[]={"dlopen-selftest","--dlopen-child",NULL};
		char*env[]={"PATH=/bin:/usr/bin",NULL};
		execve("/usr/bin/dlopen-selftest",args,env);
		_exit(127);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"a main program named without a slash loads its dependencies");
}

/* Whoever can write where a program is run from, or name it, does not pick its libc. */
static void test_planted_library(void){
	static const char*const names[]={"dlopen-selftest","/tmp/ldso-planted/dlopen-selftest"};
	bool made=!mkdir("/tmp/ldso-planted",0777);
	int fd=open("/tmp/ldso-planted/libc.so",O_CREAT|O_WRONLY|O_TRUNC,0755);
	made=made&&fd>=0&&write(fd,"not a library",13)==13;
	if(fd>=0)close(fd);
	check(made,"plant a libc.so in a directory of its own");
	for(unsigned i=0;made&&i<sizeof(names)/sizeof(*names);i++){
		pid_t pid=fork();
		int status=0;
		if(pid==0){
			char*args[]={(char*)names[i],"--dlopen-child",NULL};
			char*env[]={"PATH=/bin:/usr/bin",NULL};
			if(chdir("/tmp/ldso-planted"))_exit(126);
			execve("/usr/bin/dlopen-selftest",args,env);
			_exit(127);
		}
		check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status),
			i?"a program does not load the libc.so beside the name it was given":
				"a program does not load the libc.so in its working directory");
	}
	unlink("/tmp/ldso-planted/libc.so");
	rmdir("/tmp/ldso-planted");
}

int main(int argc,char**argv){
	if(argc>1&&!strcmp(argv[1],"--dlopen-child"))return child_probe();
	bool ordinary=argc>1&&!strcmp(argv[1],"--dlopen-ordinary");
	if(!ordinary&&getauxval(AT_SECURE)){
		void*home=dlopen(USER_PLUGIN,RTLD_NOW|RTLD_LOCAL);
		check(!home,"secure exec ignores the HOME library directory");
		if(home)dlclose(home);
		fflush(stdout);
		pid_t pid=fork();
		int status=0;
		if(pid==0){
			char*args[]={"dlopen-selftest","--dlopen-ordinary",NULL};
			extern char**environ;
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0UL,0UL,0UL))_exit(126);
			execve("/usr/bin/dlopen-selftest",args,environ);
			_exit(127);
		}
		check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"ordinary exec passes the complete loader suite");
		goto done;
	}
	check(!getauxval(AT_SECURE),"HOME library tests run in an ordinary exec");
	test_local_lifecycle();
	test_global_lifecycle();
	test_home_lifecycle();
	test_scope_and_order();
	test_shared_dependency();
	test_errors();
	test_failed_load_rollback();
	test_malformed_elf();
	test_many_dependencies();
	test_bad_hash();
	test_relocation_ranges();
	test_reloc_cache(check);
	test_address_reuse();
	test_main_handle();
	test_threads();
	test_lookup_unload();
	test_bare_argv0();
	test_planted_library();
done:
	printf("dlopen selftest: %u passed, %u failed\n",passed,failed);
	fflush(stdout);
	if(!ordinary)reboot(RB_POWER_OFF);
	return failed?1:0;
}
