/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "private-file-access-test"
#include<defines.h>
#include<elf.h>
#include<elf-native.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/user-pages.h>
#include<kernel/mm/vma.h>
#include<kernel/task/elf_load.h>
#include<kernel/tests/selftest.h>

#define FILE_ADDRESS 0x3e000000
#define ELF_ADDRESS  0x3e100000
#define SHARED_ADDRESS 0x3e200000

static unsigned char shared_file_data[PAGE_SIZE];

static int shared_file_read(
	file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos
){
	(void)fo;
	size_t offset=(size_t)*pos;
	size_t amount=offset<sizeof(shared_file_data)?
		MIN(to_read,sizeof(shared_file_data)-offset):0;
	if(amount)memcpy(buff,shared_file_data+offset,amount);
	*pos+=(off_t)amount;
	*reads=amount;
	return 0;
}

static const file_operations shared_file_ops={.read=shared_file_read};

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

#if __SIZEOF_POINTER__==4
typedef Elf32_Ehdr test_elf_ehdr;
typedef Elf32_Phdr test_elf_phdr;
#define TEST_ELF_CLASS ELFCLASS32
#elif __SIZEOF_POINTER__==8
typedef Elf64_Ehdr test_elf_ehdr;
typedef Elf64_Phdr test_elf_phdr;
#define TEST_ELF_CLASS ELFCLASS64
#else
#error unsupported pointer size
#endif

static int write_elf(file*f,uintn_t address,const void*data,size_t filesz,size_t memsz){
	test_elf_ehdr eh={0};
	test_elf_phdr ph={0};
	memcpy(eh.e_ident,ELFMAG,SELFMAG);
	eh.e_ident[EI_CLASS]=TEST_ELF_CLASS;
	eh.e_ident[EI_DATA]=ELFDATA2LSB;
	eh.e_ident[EI_VERSION]=EV_CURRENT;
	eh.e_type=ET_EXEC;
	eh.e_machine=ELF_NATIVE_MACHINE;
	eh.e_version=EV_CURRENT;
	eh.e_entry=address;
	eh.e_phoff=sizeof(eh);
	eh.e_ehsize=sizeof(eh);
	eh.e_phentsize=sizeof(ph);
	eh.e_phnum=1;
	ph.p_type=PT_LOAD;
	ph.p_flags=PF_R|PF_W|PF_X;
	ph.p_offset=PAGE_SIZE;
	ph.p_vaddr=address;
	ph.p_filesz=filesz;
	ph.p_memsz=memsz;
	ph.p_align=PAGE_SIZE;
	if(file_truncate(f,PAGE_SIZE+filesz))return EIO;
	if(file_pwrite(f,0,&eh,sizeof(eh))||
		file_pwrite(f,sizeof(eh),&ph,sizeof(ph)))return EIO;
	return file_pwrite(f,PAGE_SIZE,data,filesz)?EIO:0;
}

static void file_page_tests(void){
	static const char path[]="untouched-private-file-page";
	file*f=NULL;
	mm_struct*mm=mm_new();
	mm_user_pages*pages=NULL;
	unsigned char*file_data=malloc(3*PAGE_SIZE);
	unsigned char*readback=malloc(3*PAGE_SIZE);
	char string[sizeof(path)]={0};
	bool valid=true;
	if(!check(mm&&file_data&&readback,"allocate private-file access fixtures"))goto done;
	for(size_t i=0;i<3*PAGE_SIZE;i++)file_data[i]=(unsigned char)(0x40+(i&0x3f));
	memcpy(file_data,path,sizeof(path));
	if(file_open(NULL,&f,"/tmp/mm-private-file-access",FILE_CREATE|FILE_RW|FILE_EXCL)||
		file_truncate(f,3*PAGE_SIZE)||
		file_pwrite(f,0,file_data,3*PAGE_SIZE)||
		mm_map_area(mm,FILE_ADDRESS,3*PAGE_SIZE,VM_READ|VM_WRITE,
			VM_PRIVATE,f,0)){
		check(false,"create an untouched private file mapping");
		goto done;
	}

	check(!mm_copy_str_from_user(mm,string,FILE_ADDRESS,sizeof(string))&&
		!memcmp(string,path,sizeof(path)),
		"a pathname copy reads a never-touched private file page");

	unsigned char marker=0xd3;
	unsigned char original;
	readback[0]=0;
	valid=!mm_copy_to_user(mm,FILE_ADDRESS+PAGE_SIZE+7,&marker,sizeof(marker))&&
		!mm_copy_from_user(mm,readback,FILE_ADDRESS+PAGE_SIZE,PAGE_SIZE);
	original=file_data[PAGE_SIZE+7];
	file_data[PAGE_SIZE+7]=marker;
	check(valid&&!memcmp(readback,file_data+PAGE_SIZE,PAGE_SIZE),
		"a partial kernel write keeps the rest of the file page");
	file_data[PAGE_SIZE+7]=original;
	check(!file_pread(f,PAGE_SIZE,readback,PAGE_SIZE)&&
		!memcmp(readback,file_data+PAGE_SIZE,PAGE_SIZE),
		"a private page write leaves its backing file unchanged");

	pages=mm_user_pages_pin(mm,FILE_ADDRESS+2*PAGE_SIZE,PAGE_SIZE,MM_PIN_READ);
	if(check(pages!=NULL,"pin a never-touched private file page")){
		uintn_t frame=mm_user_pages_phys(pages,0);
		check(frame!=UINTN_MAX&&!memcmp((void*)mm_phys_to_virt(frame),
			file_data+2*PAGE_SIZE,PAGE_SIZE),
			"a GUP read sees the file data, not a zero page");
	}
done:
	mm_user_pages_unref(pages);
	mm_unref(mm);
	if(f){
		(void)file_remove(f);
		file_unref(f);
	}
	free(readback);
	free(file_data);
}

static void shared_read_fallback_test(void){
	file*f=file_new();
	mm_struct*mm=mm_new();
	unsigned char*readback=malloc(PAGE_SIZE);
	bool valid;
	for(size_t i=0;i<sizeof(shared_file_data);i++)
		shared_file_data[i]=(unsigned char)(i*7+11);
	if(!check(f&&mm&&readback,"allocate a shared read-only file fixture"))goto done;
	f->type=FILE_NORMAL;
	f->flags=FILE_READ;
	f->ops=&shared_file_ops;
	if(!check(!mm_map_area(mm,SHARED_ADDRESS,PAGE_SIZE,VM_READ,VM_SHARED,f,0),
		"map a read-only shared file without direct mapping support"))goto done;
	valid=!mm_populate_user(mm,SHARED_ADDRESS);
	check(valid,"populate a read-only shared file without direct mapping support");
	check(valid&&!mm_copy_from_user(mm,readback,SHARED_ADDRESS,PAGE_SIZE)&&
		!memcmp(readback,shared_file_data,PAGE_SIZE),
		"a read-only shared fault reads the real file contents");
done:
	free(readback);
	mm_unref(mm);
	file_unref(f);
}

static void elf_bss_test(void){
	file*f=NULL;
	mm_struct*mm=mm_new();
	uintn_t entry=0;
	unsigned char data[16],readback[16];
	unsigned char*tail=malloc(PAGE_SIZE-sizeof(data));
	bool tail_zero=true;
	for(size_t i=0;i<sizeof(data);i++)data[i]=(unsigned char)(0xa0+i);
	if(!check(mm&&tail,"create an address space for the private-file ELF"))goto done;
	if(file_open(NULL,&f,"/tmp/mm-private-file-elf",FILE_CREATE|FILE_RW|FILE_EXCL)||
		write_elf(f,ELF_ADDRESS,data,sizeof(data),PAGE_SIZE)){
		check(false,"create an ELF whose data and BSS share a file page");
		goto done;
	}
	if(check(!elf_load(f,mm,&entry,NULL)&&entry==ELF_ADDRESS,
		"load the one-segment private-file ELF")){
		check(!mm_copy_from_user(mm,readback,ELF_ADDRESS,sizeof(readback))&&
			!memcmp(readback,data,sizeof(data)),
			"the ELF data keeps file contents when BSS shares its page");
		check(!mm_copy_from_user(mm,tail,ELF_ADDRESS+sizeof(data),PAGE_SIZE-sizeof(data)),
			"read the zeroed BSS sharing the ELF data page");
		for(size_t i=0;i<PAGE_SIZE-sizeof(data);i++)if(tail[i])tail_zero=false;
		check(tail_zero,"clearing the ELF BSS tail leaves it zero");
	}
done:
	free(tail);
	if(f){
		(void)file_remove(f);
		file_unref(f);
	}
	mm_unref(mm);
}

static int private_file_access_selftest(void){
	passed=failed=0;
	file_page_tests();
	shared_read_fallback_test();
	elf_bss_test();
	log_info("private file access self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(private_file_access,"private-file-access",
	"kernel user-access paths fill private file pages",private_file_access_selftest,
	SELFTEST_DEFAULT);
