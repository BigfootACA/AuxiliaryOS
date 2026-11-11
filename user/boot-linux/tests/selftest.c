/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../boot-linux.h"
#include<errno.h>
#include<sys/wait.h>
#include<reference/arm64-image.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define TEST_KERNEL "/tmp/boot-linux-kernel"
#define TEST_TEXT "/tmp/boot-linux-text"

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
				!strcmp(error,"Root permission is required to boot Linux");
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

int main(void){
	test_defaults();
	test_commandline();
	test_paths();
	test_kernel_header();
	test_kernel_file();
	test_run_guards();
	unlink(TEST_KERNEL),unlink(TEST_TEXT);
	if(failures){
		printf("boot-linux selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("boot-linux selftest: all checks passed\n");
	return 0;
}
