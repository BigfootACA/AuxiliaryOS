/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "module-test"
#include"private.h"
#include<mmu.h>
#include<kernel/tests/selftest.h>
#include<kernel/pci/pci.h>

static unsigned passed,failed;
static unsigned exit_calls;
static char init_order[4][32];
static unsigned init_order_count;
#define check(test) do{if(test)passed++;else{failed++;log_error("FAIL: %s",#test);}}while(0)

void module_test_put(const char*name){
	for(module*m=modules;m;m=m->next)if(!strcmp(m->name,name)){
		module_put(m);
		return;
	}
}
EXPORT_SYMBOL(module_test_put);

void module_test_note_exit(void){exit_calls++;}
EXPORT_SYMBOL(module_test_note_exit);

void module_test_note_init(const char*name){
	if(init_order_count<ARRAY_SIZE(init_order))
		strlcpy(init_order[init_order_count],name,sizeof(init_order[0]));
	init_order_count++;
}
EXPORT_SYMBOL(module_test_note_init);

static void reset_init_order(void){
	init_order_count=0;
	memset(init_order,0,sizeof(init_order));
}

static void release_imports(module*consumer){
	for(size_t i=0;i<consumer->ndependencies;i++)module_put(consumer->dependencies[i]);
	consumer->ndependencies=0;
}

static void test_permissions(void){
	module consumer={.gpl=true};
	uint64_t function=0,data=0,ro=0;
	check(module_resolve(&consumer,"module_test_value",false,&function)==0);
	check(module_resolve(&consumer,"module_test_data",false,&data)==0);
	check(module_resolve(&consumer,"module_test_ro",false,&ro)==0);
	if(function&&data&&ro){
		check(((int(*)(void))(uintptr_t)function)()==23);
		uint8_t level;
		table_desc*code=mmu_lookup_map(function,&level);
		check(code&&code->block.unwritable&&!code->block.priv_noexec);
		table_desc*writable=mmu_lookup_map(data,&level);
		check(writable&&!writable->block.unwritable&&writable->block.priv_noexec);
		table_desc*readonly=mmu_lookup_map(ro,&level);
		check(readonly&&readonly->block.unwritable&&readonly->block.priv_noexec);
		table_desc*linear=mmu_lookup_map(mm_phys_to_virt(mm_virt_to_phys(function)),&level);
		if(linear)log_info("module linear alias: level=%u writable=%u executable=%u",
			level,!linear->block.unwritable,!linear->block.priv_noexec);
		check(linear&&linear->block.unwritable&&linear->block.priv_noexec);
	}
	release_imports(&consumer);
}

static uint8_t*find_text(void*data,size_t size,const char*text){
	size_t length=strlen(text);
	for(size_t i=0;length<=size&&i<=size-length;i++)if(!memcmp((uint8_t*)data+i,text,length))return (uint8_t*)data+i;
	return NULL;
}

static Elf64_Sym*find_symbol(void*image,size_t size,const char*name){
	if(size<sizeof(Elf64_Ehdr))return NULL;
	Elf64_Ehdr*header=image;
	if(header->e_shentsize!=sizeof(Elf64_Shdr)||header->e_shoff>size||
		(header->e_shnum*sizeof(Elf64_Shdr))>size-header->e_shoff)return NULL;
	Elf64_Shdr*sections=(void*)((uint8_t*)image+header->e_shoff);
	for(size_t i=0;i<header->e_shnum;i++){
		Elf64_Shdr*table=&sections[i];
		if(table->sh_type!=SHT_SYMTAB||table->sh_link>=header->e_shnum)continue;
		Elf64_Shdr*strings=&sections[table->sh_link];
		if(table->sh_offset>size||table->sh_size>size-table->sh_offset||
			strings->sh_offset>size||strings->sh_size>size-strings->sh_offset)return NULL;
		Elf64_Sym*symbols=(void*)((uint8_t*)image+table->sh_offset);
		const char*data=(void*)((uint8_t*)image+strings->sh_offset);
		for(size_t j=1;j<table->sh_size/sizeof(*symbols);j++){
			Elf64_Sym*symbol=&symbols[j];
			if(symbol->st_name>=strings->sh_size||!memchr(data+symbol->st_name,0,strings->sh_size-symbol->st_name))continue;
			if(!strcmp(data+symbol->st_name,name))return symbol;
		}
	}
	return NULL;
}

static bool read_image(const char*path,void**image,size_t*size){
	file*f=NULL;
	*image=NULL;
	*size=0;
	if(file_open(NULL,&f,path,FILE_READ))return false;
	int r=file_read_all(f,image,size);
	file_unref(f);
	return r==0&&*image;
}

static bool identity_valid(void){
	const char*space=strrchr(MODULE_VERMAGIC,' ');
	if(!space||strlen(space+1)!=16)return false;
	for(const char*p=space+1;*p;p++)if(!((*p>='0'&&*p<='9')||(*p>='a'&&*p<='f')))return false;
	return true;
}

static void test_unload_contract(void){
	module fake={.name="module-no-exit",.state=MODULE_LIVE,.next=modules};
	modules=&fake;
	check(module_unload(fake.name)==EBUSY);
	modules=fake.next;

	module_symbol symbol={"module_test_release_export",NULL,false};
	module*m=zalloc(sizeof(*m));
	check(m!=NULL);
	if(!m)return;
	strcpy(m->name,"module-release-failure");
	m->state=MODULE_GOING,m->self=m,m->next=modules,modules=m;
	m->exports=&symbol,m->nexports=1;
	module_test_fail_memory_free=true;
	check(module_unload(m->name)==ENOMEM);
	check(!m->exports&&!m->nexports);
	check(module_unload(m->name)==0);
	check(module_unload(m->name)==ENOENT);
}

static void test_metadata_before_dependencies(void){
	void*image=NULL;
	size_t size=0;
	check(read_image("/lib/modules/module-dependent.ko",&image,&size));
	if(!image)return;
	uint8_t*vermagic=find_text(image,size,"vermagic=");
	check(vermagic!=NULL);
	if(vermagic){
		reset_init_order();
		vermagic[9]^=1;
		check(module_load("bad-vermagic-dep",image,size,NULL)==ENOEXEC);
		check(init_order_count==0);
		check(module_unload("module-base")==ENOENT);
		vermagic[9]^=1;
		reset_init_order();
		check(module_load("module-dependent",image,size,NULL)==0);
		check(init_order_count==2);
		check(!strcmp(init_order[0],"module-base"));
		check(!strcmp(init_order[1],"module-dependent"));
		check(module_unload("module-dependent")==0);
		check(module_unload("module-base")==0);
	}
	free(image);
}

static void test_vfree_failure(void){
	void*image=NULL;
	size_t size=0;
	check(read_image("/lib/modules/module-base.ko",&image,&size));
	if(!image)return;
	check(module_load("module-base",image,size,"label=module")==0);
	free(image);
	module*found=NULL;
	for(module*m=modules;m;m=m->next)if(!strcmp(m->name,"module-base")){found=m;break;}
	check(found!=NULL);
	vmalloc_test_fail_unmap=true;
	check(module_unload("module-base")==ENOMEM);
	check(found&&found->state==MODULE_GOING);
	check(found&&found->image&&!found->exports&&!found->nexports);
	check(module_unload("module-base")==0);
	check(module_unload("module-base")==ENOENT);
}

static void test_invalid_images(void){
	void*image=NULL;
	size_t size=0;
	check(read_image("/lib/modules/module-base.ko",&image,&size));
	if(!image)return;
	check(module_load_locked("too-deep",image,size,NULL,MODULE_MAX_DEPTH+1)==ELOOP);
	check(module_load("invalid",image,sizeof(Elf64_Ehdr)-1,NULL)==ENOEXEC);
	Elf64_Ehdr*header=image;
	uint64_t offset=header->e_shoff;
	header->e_shoff=UINT64_MAX-7;
	check(module_load("invalid",image,size,NULL)==ENOEXEC);
	header->e_shoff=offset;
	Elf64_Shdr*sections=(void*)((uint8_t*)image+offset);
	for(size_t i=0;i<header->e_shnum;i++)if(sections[i].sh_flags&SHF_EXECINSTR){
		sections[i].sh_flags|=SHF_WRITE;
		check(module_load("invalid",image,size,NULL)==ENOEXEC);
		sections[i].sh_flags&=~SHF_WRITE;
		break;
	}
	uint8_t*vermagic=find_text(image,size,"vermagic=");
	check(vermagic!=NULL);
	if(vermagic){
		vermagic[9]^=1;
		check(module_load("bad-vermagic",image,size,NULL)==ENOEXEC);
		vermagic[9]^=1;
		vermagic[0]='x';
		check(module_load("no-vermagic",image,size,NULL)==ENOEXEC);
		vermagic[0]='v';
		uint8_t*alias=find_text(image,size,"alias=");
		size_t length=strlen((char*)vermagic)+1;
		check(alias&&length<=MODULE_VERMAGIC_SIZE);
		if(alias&&length<=MODULE_VERMAGIC_SIZE){
			uint8_t saved[MODULE_VERMAGIC_SIZE];
			memcpy(saved,alias,length);
			memcpy(alias,vermagic,length);
			check(module_load("duplicate-vermagic",image,size,NULL)==ENOEXEC);
			memcpy(alias,saved,length);
		}
	}
	Elf64_Sym*symbol=find_symbol(image,size,"module_test_value");
	check(symbol!=NULL);
	if(symbol){
		Elf64_Sym saved=*symbol;
		symbol->st_shndx=header->e_shstrndx,symbol->st_value=0,symbol->st_size=0;
		check(module_load("nonalloc",image,size,NULL)==ENOEXEC);
		*symbol=saved;
	}
	Elf64_Sym*entry=find_symbol(image,size,"init_module");
	if(entry&&entry->st_shndx<header->e_shnum){
		Elf64_Sym saved=*entry;
		entry->st_value=sections[entry->st_shndx].sh_size;
		entry->st_size=0;
		check(module_test_entry_check(&sections[entry->st_shndx],entry)==ENOEXEC);
		*entry=saved;
	}else check(false);
	for(size_t i=0;i<header->e_shnum;i++)if(sections[i].sh_type==SHT_SYMTAB){
		uint64_t sh_size=sections[i].sh_size;
		sections[i].sh_size=0;
		check(module_load("empty-symbols",image,size,NULL)==ENOEXEC);
		sections[i].sh_size=sh_size;
		break;
	}
	free(image);
}

static void test_dyndbg_module(void){
	module*found=NULL;
	size_t changed=0;
	check(!dyndbg_apply("module module-base +p",0,&changed)&&changed==0);
	check(!module_request_args("module-base","label=module"));
	for(module*m=modules;m;m=m->next)if(!strcmp(m->name,"module-base")){found=m;break;}
	check(found&&found->dyndbg_count==1&&found->dyndbg_start);
	check(found&&dyndbg_site_enabled(found->dyndbg_start));
	check(!module_unload("module-base"));
	check(!dyndbg_apply("module module-base -p",0,&changed)&&changed==0);
	check(!module_request_args("module-base","label=module"));
	found=NULL;
	for(module*m=modules;m;m=m->next)if(!strcmp(m->name,"module-base")){found=m;break;}
	check(found&&found->dyndbg_count==1&&found->dyndbg_start);
	check(found&&!dyndbg_site_enabled(found->dyndbg_start));
	check(!module_unload("module-base"));
}

static int module_selftest(void){
	const char*alias="of:NtestT<NULL>Cauxiliary,module-test";
	const char*args="module_test_data=23 enabled=y label=module";
	passed=failed=0;
	check(identity_valid());
	test_dyndbg_module();
	test_unload_contract();
	test_metadata_before_dependencies();
	test_vfree_failure();
	check(module_request("module-missing")==ENOENT);
	check(module_load_file("/lib/modules/module-base.ko","label=bad")==EINVAL);
	check(module_load_file("/lib/modules/module-base.ko","module_test_data=08")==EINVAL);
	check(module_load_file("/lib/modules/module-base.ko","module_test_data=x")==EINVAL);
	check(module_load_file("/lib/modules/module-base.ko","module_test_data=999999999999999999999")==ERANGE);
	check(module_load_file("/lib/modules/module-bad-depends.ko",NULL)==EINVAL);
	check(module_load_file("/lib/modules/module-duplicate.ko",NULL)==EEXIST);
	check(module_load_file("/lib/modules/module-failed.ko",NULL)==EIO);
	check(module_unload("module-failed")==EBUSY);
	module_test_put("module-failed");
	check(module_unload("module-failed")==0);
	check(exit_calls==0);
	check(module_unload("module-failed")==ENOENT);
	check(module_load_file("/lib/modules/module-base.ko",args)==0);
	check(module_request("module-compat")==0);
	check(module_unload("module-compat")==0);
	check(module_request("module-dual")==EPERM);
	check(module_request("module-libc")==0);
	check(module_unload("module-libc")==0);
	test_permissions();
	check(module_unload("module-base")==0);
	check(module_request_args("module-base","label=bad")==EINVAL);
	check(module_request_args("module-base",args)==0);
	test_permissions();
	check(module_unload("module-base")==0);
	check(module_request_alias_args(alias,"label=bad")==EINVAL);
	check(module_request_alias_args(alias,args)==0);
	test_permissions();
	check(module_unload("module-base")==0);
	check(module_request("module-user")==0);
	check(module_unload("module-base")==EBUSY);
	check(module_unload("module-user")==0);
	check(module_request("module-nongpl")==EPERM);
	check(module_unload("module-base")==0);
	check(module_request_alias("of:NtestT<NULL>Cauxiliary,module-test")==0);
	check(module_unload("module-base")==0);
	check(module_request_alias("usb:vFFFFpFFFFd0001dc00dsc00dp00icFFisc00ip00in00")==0);
	check(module_unload("module-usb")==0);
	for(unsigned i=0;i<10;i++){
#ifdef CONFIG_RTL8139_MODULE
		check(module_request("rtl8139")==0);
		check(module_unload("rtl8139")==0);
#endif
#ifdef CONFIG_PCNET32_MODULE
		check(module_request("pcnet32")==0);
		check(module_unload("pcnet32")==0);
#endif
	}
#ifndef CONFIG_RTL8139_MODULE
	log_info("SKIP rtl8139 reload test: module disabled");
#endif
#ifndef CONFIG_PCNET32_MODULE
	log_info("SKIP pcnet32 reload test: module disabled");
#endif
#ifdef CONFIG_E100_MODULE
	pci_dev*dev=pci_get_device(0x8086,0x1209,NULL);
	if(!dev)dev=pci_get_device(0x8086,0x1229,NULL);
	if(dev){
		char pci_alias[128];
		snprintf(pci_alias,sizeof(pci_alias),"pci:v%08Xd%08Xsv%08Xsd%08Xbc02sc00i00",
			dev->vendor,dev->device,dev->subsystem_vendor,dev->subsystem_device);
		check(module_request_alias(pci_alias)==0);
		check(module_unload("e100")==EBUSY);
	}else log_info("SKIP e100 busy test: no matching PCI device");
#else
	log_info("SKIP e100 busy test: module disabled");
#endif
	test_invalid_images();
	log_info("=== module self test done: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(modules,"modules","module self test",module_selftest,SELFTEST_DEFAULT);
