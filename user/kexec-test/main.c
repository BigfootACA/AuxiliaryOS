/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<stdbool.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/utsname.h>
#include<sys/kexec.h>
#include<sys/reboot.h>
#include<reference/arm64-image.h>
#include<libfdt.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,printf("FAIL: %s (errno=%d)\n",description,errno);
	return success;
}

static bool loaded(void){
	int descriptor=open("/sys/kernel/kexec_loaded",O_RDONLY|O_CLOEXEC);
	if(descriptor<0)return false;
	char value=0;
	ssize_t count=read(descriptor,&value,1);
	close(descriptor);
	return count==1&&value=='1';
}

static uint64_t first_ram(void){
	int descriptor=open("/sys/firmware/fdt",O_RDONLY|O_CLOEXEC);
	if(descriptor<0)return UINT64_MAX;
	struct stat information;
	void*tree=NULL;
	uint64_t result=UINT64_MAX;
	if(fstat(descriptor,&information)||information.st_size<sizeof(struct fdt_header)||information.st_size>2*1024*1024)goto done;
	size_t length=(size_t)information.st_size,offset=0;
	tree=malloc(length);
	if(!tree)goto done;
	while(offset<length){
		ssize_t count=read(descriptor,(char*)tree+offset,length-offset);
		if(count<=0)goto done;
		offset+=(size_t)count;
	}
	if(fdt_check_full(tree,length))goto done;
	int node=fdt_node_offset_by_prop_value(tree,-1,"device_type","memory",7);
	if(node<0)goto done;
	int cells=fdt_address_cells(tree,fdt_parent_offset(tree,node)),size;
	const fdt32_t*reg=fdt_getprop(tree,node,"reg",&size);
	if(!reg||cells<1||cells>2||size<cells*(int)sizeof(*reg))goto done;
	result=0;
	for(int index=0;index<cells;index++)result=(result<<32)|fdt32_to_cpu(reg[index]);
done:
	free(tree);
	close(descriptor);
	return result;
}

static bool make_file(const char*path,const void*bytes,size_t size){
	int descriptor=open(path,O_CREAT|O_TRUNC|O_WRONLY|O_CLOEXEC,0600);
	if(descriptor<0)return false;
	size_t offset=0;
	while(offset<size){
		ssize_t count=write(descriptor,(const char*)bytes+offset,size-offset);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){
			close(descriptor);
			return false;
		}
		offset+=(size_t)count;
	}
	return close(descriptor)==0;
}

static void segments(uint64_t destination){
	uint8_t bytes[16];
	memset(bytes,0x35,sizeof(bytes));
	struct kexec_segment segment={bytes,sizeof(bytes),(const void*)(uintptr_t)destination,4096};
	check(kexec_load(0,KEXEC_SEGMENT_MAX+1,NULL,0)==-1&&errno==EINVAL,"segment count is checked before user pointer access");
	check(kexec_load(0,0,(void*)1,KEXEC_ARCH_ARM)==-1&&errno==EINVAL,"foreign architecture flags cannot unload a native image");
	check(kexec_load(0,1,NULL,0)==-1&&errno==EFAULT,"a missing segment array is a user memory fault");
	check(kexec_load(0,0,NULL,1UL<<(sizeof(unsigned long)*8U-1U))==-1&&errno==EINVAL,"unknown native flags are rejected");
	/* The kernel keeps pages for the next system, so the first of RAM may be one of them. */
	for(unsigned page=1;page<512&&kexec_load(destination,1,&segment,KEXEC_ARCH_AARCH64)&&errno==EADDRNOTAVAIL;page++){
		destination+=4096;
		segment.mem=(const void*)(uintptr_t)destination;
	}
	check(kexec_load(destination,1,&segment,KEXEC_ARCH_AARCH64)==0&&loaded(),"native segment layout loads a raw ARM64 entry");
	memset(bytes,0xa6,sizeof(bytes));
	struct kexec_segment invalid=segment;
	invalid.buf=(const void*)1;
	check(kexec_load(destination,1,&invalid,0)==-1&&errno==EFAULT&&loaded(),"faulting source copy preserves the previous loaded image");
	invalid=segment;
	invalid.mem=(const void*)(uintptr_t)(destination+1);
	check(kexec_load(destination,1,&invalid,0)==-1&&errno==EADDRNOTAVAIL&&loaded(),"unaligned destinations fail without replacing the image");
	invalid=segment;
	invalid.bufsz=invalid.memsz+1;
	check(kexec_load(destination,1,&invalid,0)==-1&&errno==EINVAL&&loaded(),"source bytes cannot exceed their memory extent");
	struct kexec_segment overlap[]={segment,segment};
	check(kexec_load(destination,2,overlap,0)==-1&&errno==EINVAL&&loaded(),"overlapping destination segments are rejected");
	check(kexec_load(destination+8192,1,&segment,0)==-1&&errno==EADDRNOTAVAIL&&loaded(),"the entry must belong to staged executable RAM");
	check(kexec_load(destination,1,&segment,KEXEC_ON_CRASH)==-1&&errno==EOPNOTSUPP&&loaded(),"unavailable crash mode cannot replace the normal image");
	check(kexec_load(0,0,(const void*)1,0)==0&&!loaded(),"zero-segment unload ignores its unused user pointer");
}

static void files(void){
	const char*kernel_path="/tmp/kexec-abi-image",*initrd_path="/tmp/kexec-abi-initrd",*bad_path="/tmp/kexec-abi-bad";
	arm64_image_header image={.image_size=4096,.flags=ARM64_IMAGE_ANY_PHYSICAL_BASE,.magic=ARM64_IMAGE_MAGIC};
	uint8_t bad[64]={0};
	const char initrd[]="kexec fixture bytes",commandline[]="console=ttyAMA0";
	int kernel=-1,initial=-1,bad_image=-1,writer=-1;
	bool created=make_file(kernel_path,&image,sizeof(image))&&make_file(initrd_path,initrd,sizeof(initrd))&&make_file(bad_path,bad,sizeof(bad));
	if(!check(created,"create private regular input files"))goto done;
	kernel=open(kernel_path,O_RDONLY|O_CLOEXEC);
	initial=open(initrd_path,O_RDONLY|O_CLOEXEC);
	bad_image=open(bad_path,O_RDONLY|O_CLOEXEC);
	if(!check(kernel>=0&&initial>=0&&bad_image>=0,"open regular loading descriptors"))goto done;
	check(kexec_file_load(-1,-1,(unsigned long)-1,(void*)1,1UL<<(sizeof(unsigned long)*8U-1U))==-1&&errno==EINVAL,"file flags are validated before descriptors and commandline");
	check(kexec_file_load(-1,-1,(unsigned long)-1,(void*)1,KEXEC_FILE_UNLOAD)==0&&!loaded(),"file unload ignores descriptors, length and commandline");
	check(kexec_file_load(-1,-1,0,NULL,KEXEC_FILE_NO_INITRAMFS)==-1&&errno==EBADF,"invalid kernel descriptor returns EBADF");
	check(kexec_file_load(kernel,-1,0,NULL,0)==-1&&errno==EBADF,"an initrd descriptor is required unless explicitly suppressed");
	check(kexec_file_load(kernel,-1,0,(void*)1,KEXEC_FILE_NO_INITRAMFS)==0&&loaded(),"NO_INITRAMFS ignores the unused descriptor and zero-length pointer");
	check(
		kexec_file_load(kernel,initial,sizeof(commandline)-1,commandline,0)==-1&&errno==EINVAL&&loaded(),
		"a nonterminated commandline preserves the staged image"
	);
	check(kexec_file_load(kernel,initial,1,(void*)1,0)==-1&&errno==EFAULT&&loaded(),"commandline user faults preserve the staged image");
	check(lseek(kernel,3,SEEK_SET)==3&&lseek(initial,2,SEEK_SET)==2,"set independent caller descriptor positions");
	check(
		kexec_file_load(kernel,initial,sizeof(commandline),commandline,0)==0&&loaded(),
		"file loading copies Image, initrd and commandline through the Linux ABI"
	);
	check(lseek(kernel,0,SEEK_CUR)==3&&lseek(initial,0,SEEK_CUR)==2,"loading never consumes the caller descriptor offsets");
	check(kexec_file_load(bad_image,-1,0,NULL,KEXEC_FILE_NO_INITRAMFS)==-1&&errno==ENOEXEC&&loaded(),"a malformed replacement leaves the valid Image loaded");
	writer=open(kernel_path,O_WRONLY|O_CLOEXEC);
	check(writer>=0,"source write exclusion is released after the snapshot finishes");
	if(writer>=0){
		check(kexec_file_load(kernel,-1,0,NULL,KEXEC_FILE_NO_INITRAMFS)==-1&&errno==ETXTBSY&&loaded(),"a distinct open writer excludes kernel file snapshots");
		close(writer);
		writer=-1;
	}
	unsigned long flags=KEXEC_FILE_NO_INITRAMFS|KEXEC_FILE_DEBUG|KEXEC_FILE_NO_CMA|KEXEC_FILE_FORCE_DTB;
	check(kexec_file_load(kernel,-1,0,NULL,flags)==0,"normal ARM64 file flags preserve their public ABI values");
	check(kexec_file_load(-1,-1,0,NULL,KEXEC_FILE_UNLOAD|KEXEC_FILE_ON_CRASH)==-1&&errno==EOPNOTSUPP&&loaded(),"crash unload cannot destroy the normal image");
done:
	if(writer>=0)close(writer);
	if(bad_image>=0)close(bad_image);
	if(initial>=0)close(initial);
	if(kernel>=0)close(kernel);
	check(kexec_file_load(-1,-1,0,NULL,KEXEC_FILE_UNLOAD)==0&&!loaded(),"unload releases the final file snapshot");
	unlink(kernel_path);
	unlink(initrd_path);
	unlink(bad_path);
}

static int corrupt_source(const char*path){
	uint8_t zeros[64]={0};
	int descriptor=open(path,O_WRONLY|O_CLOEXEC);
	if(descriptor<0){
		perror(path);
		return 1;
	}
	ssize_t count=write(descriptor,zeros,sizeof(zeros));
	close(descriptor);
	if(count!=sizeof(zeros)){
		perror(path);
		return 1;
	}
	puts("KEXEC-SOURCE-PATCHED");
	return 0;
}

int main(int argc,char**argv){
	if(argc==2&&(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h"))){
		puts("Usage: kexec-test [--corrupt-source FILE]\nRun kernel kexec ABI regressions or overwrite a private test source header.");
		return 0;
	}
	struct utsname identity;
	if(uname(&identity)||strcmp(identity.sysname,"AuxiliaryOS")){
		puts("SKIP: kexec-test requires an AuxiliaryOS test guest");
		return 77;
	}
	if(argc==3&&!strcmp(argv[1],"--corrupt-source"))return corrupt_source(argv[2]);
	if(argc!=1)return 2;
	_Static_assert(sizeof(struct kexec_segment)==4*sizeof(void*),"native Linux segment ABI size");
	_Static_assert(offsetof(struct kexec_segment,mem)==2*sizeof(void*),"native Linux segment ABI offsets");
	check(kexec_file_load(-1,-1,0,NULL,KEXEC_FILE_UNLOAD)==0,"begin with no staged image");
	check(reboot(RB_KEXEC)==-1&&errno==EINVAL,"executing without an image returns a reversible error");
	uint64_t address=first_ram();
	if(check(address!=UINT64_MAX&&address<=UINT64_MAX-8192,"discover the actual guest RAM through sysfs FDT"))segments(address);
	files();
	printf("kexec ABI self test done: %u passed, %u failed\n",passed,failed);
	if(!failed)puts("KEXEC-ABI-PASS");
	return failed?1:0;
}
