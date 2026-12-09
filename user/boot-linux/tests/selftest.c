/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../boot-linux.h"
#include<boot-fdt.h>
#include<libfdt.h>
#include<errno.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<reference/arm64-image.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define TEST_KERNEL "/tmp/boot-linux-kernel"
#define TEST_TEXT "/tmp/boot-linux-text"
#define TEST_DTB "/tmp/boot-linux.dtb"
#define TEST_DTB_BAD "/tmp/boot-linux-bad.dtb"

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool write_file(const char*path,const void*data,size_t size){
	FILE*file=fopen(path,"wb");
	bool ok;
	if(!file)return false;
	ok=!size||fwrite(data,1,size,file)==size;
	if(fclose(file)<0)ok=false;
	return ok;
}

static bool make_dtb(const char*path){
	void*tree=calloc(1,4096);
	int chosen, memory;
	fdt32_t memory_reg[] = {
		0, cpu_to_fdt32(0x90000000), 0, cpu_to_fdt32(0x100000),
	};
	bool ok=false;
	if(!tree)return false;
	if(fdt_create_empty_tree(tree,4096))goto done;
	if (fdt_setprop_u32(tree, 0, "#address-cells", 2) ||
		fdt_setprop_u32(tree, 0, "#size-cells", 2))
		goto done;
	if(fdt_setprop_string(tree,0,"compatible","auxiliaryos,fdt-test"))goto done;
	memory = fdt_add_subnode(tree, 0, "memory@90000000");
	if (memory < 0 ||
	    fdt_setprop_string(tree, memory, "device_type", "memory") ||
	    fdt_setprop(tree, memory, "reg", memory_reg, sizeof(memory_reg)))
		goto done;
	chosen=fdt_add_subnode(tree,0,"chosen");
	if(chosen<0)goto done;
	if(fdt_setprop_string(tree,chosen,"bootargs","console=ttyAMA0"))goto done;
	if(fdt_setprop_u64(tree,chosen,"linux,uefi-system-table",UINT64_C(0x1234)))goto done;
	if(fdt_setprop_u64(tree,chosen,"linux,initrd-start",UINT64_C(0x80000000)))goto done;
	if(fdt_setprop_u64(tree,chosen,"linux,initrd-end",UINT64_C(0x80003000)))goto done;
	if(fdt_add_mem_rsv(tree,UINT64_C(0x80000000),UINT64_C(0x3000)))goto done;
	if(fdt_pack(tree))goto done;
	ok=write_file(path,tree,fdt_totalsize(tree));
done:
	free(tree);
	return ok;
}

static void test_defaults(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX]="";
	linux_boot_config_init(&config);
	check(!config.kernel[0]&&!config.initrd[0]&&!config.commandline[0]&&
		config.use_initrd,
		"a new configuration has no paths, an empty command line and uses a ramdisk");
	check(linux_boot_validate(&config,error,sizeof(error))<0&&errno==EINVAL,
		"a boot without a kernel is refused");
	strlcpy(config.kernel,"/boot/Image",sizeof(config.kernel));
	check(linux_boot_validate(&config,error,sizeof(error))<0,
		"a ramdisk boot still needs a ramdisk path");
	config.use_initrd=false;
	check(linux_boot_validate(&config,error,sizeof(error))==0,
		"a kernel without a ramdisk validates once the ramdisk is off");
}

static void test_dtb_config(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX]="";
	char too_long[LINUX_BOOT_PATH_MAX+1U];
	linux_boot_config_init(&config);
	check(!config.dtb[0]&&!config.use_dtb,
		"a new configuration uses the running device tree");
	strlcpy(config.kernel,"/boot/Image",sizeof(config.kernel));
	config.use_initrd=false;
	config.use_dtb=true;
	check(linux_boot_validate(&config,error,sizeof(error))<0&&errno==EINVAL,
		"a device tree boot still needs a device tree path");
	check(linux_boot_set_dtb(&config,"/boot/board.dtb",error,sizeof(error))==0&&
		!strcmp(config.dtb,"/boot/board.dtb"),
		"a device tree path is copied");
	check(linux_boot_validate(&config,error,sizeof(error))==0,
		"a kernel with a device tree path validates");
	memset(too_long,'x',sizeof(too_long)-1U);
	too_long[sizeof(too_long)-1U]=0;
	check(linux_boot_set_dtb(&config,too_long,error,sizeof(error))<0&&
		errno==ENAMETOOLONG&&!strcmp(config.dtb,"/boot/board.dtb"),
		"an oversized device tree path is rejected without changing the path");
	check(linux_boot_set_dtb(NULL,"x",error,sizeof(error))<0,
		"a null configuration is refused");
}

static void test_dtb_load(void){
	char error[LINUX_BOOT_ERROR_MAX]="";
	void*tree=NULL;
	size_t size=0;
	check(make_dtb(TEST_DTB),"the device tree fixture is written");
	check(linux_boot_check_dtb(TEST_DTB,error,sizeof(error))==0,
		"a well-formed device tree file passes the check");
	check(boot_fdt_load_file(TEST_DTB,&tree,&size)==0&&tree&&
		size==fdt_totalsize(tree)&&!fdt_check_full(tree,size),
		"loading returns an owned, complete tree matching the file size");
	free(tree);
	tree=NULL;
	check(boot_fdt_load_file(TEST_DTB,&tree,&size)==0&&tree,
		"the loader reopens a valid file");
	if(tree){
		((unsigned char*)tree)[0]^=0xff;
		check(write_file(TEST_DTB_BAD,tree,size),
			"the corrupt device tree fixture is written");
	}
	free(tree);
	check(linux_boot_check_dtb(TEST_DTB_BAD,error,sizeof(error))<0&&
		errno==EINVAL,
		"a corrupt device tree header is refused");
	check(write_file(TEST_DTB_BAD,"short",5),
		"the short device tree fixture is written");
	check(linux_boot_check_dtb(TEST_DTB_BAD,error,sizeof(error))<0&&
		errno==EINVAL,
		"a file shorter than an FDT header is refused");
	check(make_dtb(TEST_DTB_BAD),
		"the trailing-garbage fixture base is written");
	{
		FILE*file=fopen(TEST_DTB_BAD,"ab");
		if(file){
			fputs("trailing",file);
			fclose(file);
		}
	}
	check(linux_boot_check_dtb(TEST_DTB_BAD,error,sizeof(error))<0&&
		errno==EINVAL,
		"a file larger than its declared tree size is refused");
	check(linux_boot_check_dtb("/nonexistent/boot-linux.dtb",error,
		sizeof(error))<0&&errno==ENOENT,
		"a missing device tree is refused");
	check(linux_boot_check_dtb("",error,sizeof(error))<0&&errno==EINVAL,
		"an empty device tree path is refused");
	{
		size_t oversize=BOOT_FDT_MAX_SIZE+1U;
		void*blob=calloc(1,oversize);
		check(blob!=NULL,"the oversized device tree buffer is allocated");
		if(blob){
			check(make_dtb(TEST_DTB_BAD)&&
				boot_fdt_load_file(TEST_DTB_BAD,&tree,&size)==0&&tree&&
				!fdt_open_into(tree,blob,(int)oversize)&&
				!fdt_check_full(blob,oversize),
				"the oversized fixture is a valid tree above the cap");
			free(tree);
			tree=NULL;
			check(write_file(TEST_DTB_BAD,blob,oversize),
				"the oversized device tree fixture is written");
			free(blob);
			check(boot_fdt_load_file(TEST_DTB_BAD,&tree,&size)==EINVAL,
				"a file above the size cap is refused");
			check(linux_boot_check_dtb(TEST_DTB_BAD,error,sizeof(error))<0&&
				errno==EINVAL,
				"the boot check refuses an oversized device tree");
		}
	}
	check(boot_fdt_load_file("/tmp",&tree,&size)==EINVAL,
		"a directory is refused as a device tree");
	check(boot_fdt_load_file("/dev/null",&tree,&size)==EINVAL,
		"a character device is refused as a device tree");
	unlink(TEST_DTB),unlink(TEST_DTB_BAD);
}

static void test_dtb_write(void){
	void*source=NULL,*out=NULL;
	size_t source_size=0,out_size=0;
	int chosen,length,error;
	const char*args;
	check(make_dtb(TEST_DTB),"the source device tree is written");
	check(boot_fdt_load_file(TEST_DTB,&source,&source_size)==0&&source,
		"the source device tree is loaded for preparation");
	if(!source)goto done;
	chosen=fdt_path_offset(source,"/chosen");
	check(fdt_getprop(source,chosen,"linux,uefi-system-table",NULL)!=NULL,
		"the source tree carries the stale UEFI property");
	check(fdt_getprop(source,chosen,"linux,initrd-start",NULL)!=NULL&&
		fdt_getprop(source,chosen,"linux,initrd-end",NULL)!=NULL,
		"the source tree carries the stale initrd range");
	check(fdt_num_mem_rsv(source)==1,
		"the source tree carries the stale initrd reservation");
	error=boot_fdt_native_copy(source,source_size,UINT64_MAX,
		UINT64_C(0x90000000),0x3000,"console=ttyAMA0 root=/dev/ram0",&out,&out_size);
	check(error==0&&out&&out_size,
		"a boot device tree is prepared from the loaded file");
	if(!out)goto done;
	chosen=fdt_path_offset(out,"/chosen");
	args=fdt_getprop(out,chosen,"bootargs",&length);
	check(args&&length==(int)strlen("console=ttyAMA0 root=/dev/ram0")+1&&
		!strcmp(args,"console=ttyAMA0 root=/dev/ram0"),
		"the boot command line is written into the new tree");
	check(!fdt_getprop(out,chosen,"linux,uefi-system-table",NULL),
		"stale firmware properties are not inherited");
	{
		const void*data=fdt_getprop(out,chosen,"linux,initrd-start",&length);
		fdt64_t value=0;
		if(data&&length==8)memcpy(&value,data,8);
		check(fdt64_to_cpu(value)==UINT64_C(0x90000000),
			"the new initrd start is written into the new tree");
		data=fdt_getprop(out,chosen,"linux,initrd-end",&length);
		value=0;
		if(data&&length==8)memcpy(&value,data,8);
		check(fdt64_to_cpu(value)==UINT64_C(0x90003000),
			"the new initrd end is written into the new tree");
	}
	{
		int count=fdt_num_mem_rsv(out);
		bool old_gone=true,new_found=false;
		for(int index=0;index<count;index++){
			uint64_t base,size;
			if(fdt_get_mem_rsv(out,index,&base,&size))continue;
			if(base==UINT64_C(0x80000000))old_gone=false;
			if(base==UINT64_C(0x90000000)&&size==0x3000)new_found=true;
		}
		check(old_gone,"the stale initrd reservation is removed");
		check(new_found,"the new initrd reservation is present");
	}
	check(!fdt_check_full(out,out_size),
		"the prepared boot device tree is well-formed");
done:
	free(source);
	free(out);
	unlink(TEST_DTB);
}

static void test_commandline(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX]="";
	char too_long[LINUX_BOOT_CMDLINE_MAX+1];
	linux_boot_config_init(&config);
	check(linux_boot_set_commandline(&config,"console=ttyAMA0 root=/dev/ram0",
		error,sizeof(error))==0&&
		!strcmp(config.commandline,"console=ttyAMA0 root=/dev/ram0"),
		"a command line is kept as given");
	check(linux_boot_set_commandline(&config,"",error,sizeof(error))==0&&
		!config.commandline[0],
		"an empty command line clears it");
	memset(too_long,'a',sizeof(too_long)-1);
	too_long[sizeof(too_long)-1]=0;
	check(linux_boot_set_commandline(&config,too_long,error,sizeof(error))<0&&
		errno==ENAMETOOLONG,
		"a command line longer than the field is refused");
	check(linux_boot_set_commandline(NULL,"x",error,sizeof(error))<0,
		"a null configuration is refused");
}

static void test_paths(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX]="";
	char too_long[LINUX_BOOT_PATH_MAX+1U];
	linux_boot_config_init(&config);
	check(linux_boot_set_paths(&config,"/boot/Image","/boot/initrd",error,
		sizeof(error))==0,"valid paths are copied");
	memset(too_long,'x',sizeof(too_long)-1U);
	too_long[sizeof(too_long)-1U]=0;
	check(linux_boot_set_paths(&config,too_long,"/other",error,sizeof(error))<0&&
		errno==ENAMETOOLONG&&!strcmp(config.kernel,"/boot/Image")&&
		!strcmp(config.initrd,"/boot/initrd"),
		"an oversized kernel path is rejected without changing either path");
	check(linux_boot_set_paths(&config,"/other",too_long,error,sizeof(error))<0&&
		errno==ENAMETOOLONG&&!strcmp(config.kernel,"/boot/Image")&&
		!strcmp(config.initrd,"/boot/initrd"),
		"an oversized ramdisk path is rejected without changing either path");
}

static void test_kernel_header(void){
	arm64_image_header header={0};
	uint64_t size=0;
	check(!linux_boot_kernel_header(&header,sizeof(header),&size),
		"a zeroed header is not an arm64 Image");
	header.magic=ARM64_IMAGE_MAGIC;
	header.image_size=0x2000000;
	check(linux_boot_kernel_header(&header,sizeof(header),&size)&&
		size==0x2000000,
		"an arm64 magic and its size are read from the header");
	check(!linux_boot_kernel_header(&header,sizeof(header)-1,&size),
		"a short header is refused");
}

static void test_kernel_file(void){
	arm64_image_header header={0};
	char error[LINUX_BOOT_ERROR_MAX]="";
	header.magic=ARM64_IMAGE_MAGIC;
	header.image_size=0x100000;
	check(write_file(TEST_KERNEL,&header,sizeof(header)),
		"the kernel fixture is written");
	check(linux_boot_check_kernel(TEST_KERNEL,error,sizeof(error))==0,
		"an arm64 Image header passes the kernel check");
	header.magic=0;
	check(write_file(TEST_KERNEL,&header,sizeof(header)),
		"the foreign kernel fixture is written");
	check(linux_boot_check_kernel(TEST_KERNEL,error,sizeof(error))<0&&
		errno==ENOEXEC,
		"a file without the arm64 magic is refused");
	check(write_file(TEST_TEXT,"not a kernel",12),
		"the short fixture is written");
	check(linux_boot_check_kernel(TEST_TEXT,error,sizeof(error))<0&&
		errno==ENOEXEC,
		"a file shorter than the header is refused");
	check(linux_boot_check_kernel("/nonexistent/boot-linux",error,
		sizeof(error))<0&&errno==ENOENT,
		"a missing kernel is refused");
	check(linux_boot_check_kernel("",error,sizeof(error))<0&&errno==EINVAL,
		"an empty kernel path is refused");
	unlink(TEST_KERNEL),unlink(TEST_TEXT);
}

static void test_run_guards(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX]="";
	arm64_image_header header={0};
	linux_boot_config_init(&config);
	check(linux_boot_run(&config,error,sizeof(error))<0&&
		errno==(geteuid()==0?EINVAL:EACCES),
		"running without a kernel is refused before any syscall");
	strlcpy(config.kernel,TEST_KERNEL,sizeof(config.kernel));
	config.use_initrd=false;
	header.magic=0;
	check(write_file(TEST_KERNEL,&header,sizeof(header)),
		"the foreign fixture for the run guard is written");
	if(geteuid()==0){
		pid_t child=fork();
		check(child>=0,"fork a credential-losing boot guard test");
		if(!child){
			if(seteuid(65534)<0)_exit(2);
			int denied=linux_boot_run(&config,error,sizeof(error))<0&&
				errno==EACCES&&
					!strcmp(error,"Boot group permission is required to boot Linux");
			_exit(denied?0:1);
		}
		int status=0;
		check(child>0&&waitpid(child,&status,0)==child&&
			WIFEXITED(status)&&!WEXITSTATUS(status),
			"an unprivileged boot gets a clear permission error first");
	}else check(linux_boot_run(&config,error,sizeof(error))<0&&errno==EACCES,
		"an unprivileged boot gets a clear permission error first");
	unlink(TEST_KERNEL);
}

static void test_dtb_run_guard(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX]="";
	arm64_image_header header={0};
	header.magic=ARM64_IMAGE_MAGIC;
	header.image_size=0x100000;
	check(write_file(TEST_KERNEL,&header,sizeof(header)),
		"the kernel fixture for the device tree guard is written");
	check(write_file(TEST_DTB_BAD,"not a tree",10),
		"the invalid device tree fixture for the guard is written");
	linux_boot_config_init(&config);
	strlcpy(config.kernel,TEST_KERNEL,sizeof(config.kernel));
	config.use_initrd=false;
	config.use_dtb=true;
	strlcpy(config.dtb,TEST_DTB_BAD,sizeof(config.dtb));
	check(linux_boot_run(&config,error,sizeof(error))<0&&
		errno==(geteuid()==0?EINVAL:EACCES),
		"a device tree boot rejects a bad tree before loading anything");
	unlink(TEST_KERNEL),unlink(TEST_DTB_BAD);
}

int main(void){
	test_defaults();
	test_dtb_config();
	test_dtb_load();
	test_dtb_write();
	test_commandline();
	test_paths();
	test_kernel_header();
	test_kernel_file();
	test_run_guards();
	test_dtb_run_guard();
	unlink(TEST_KERNEL),unlink(TEST_TEXT);
	unlink(TEST_DTB),unlink(TEST_DTB_BAD);
	if(failures){
		printf("boot-linux selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("boot-linux selftest: all checks passed\n");
	return 0;
}
