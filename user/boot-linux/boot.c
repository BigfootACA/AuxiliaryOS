/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-linux.h"
#include"../ktools/kexec-private.h"
#include<aux/efi.h>
#include<aux/permissions.h>
#include<errno.h>
#include<fcntl.h>
#include<reference/arm64-image.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/kexec.h>
#include<sys/reboot.h>
#include<ipcbus.h>
#include<unistd.h>

#define BOOTMGR_BUS_PATH "/system/bootmgr"
#define LINUX_BOOT_COPY_MAX (UINT64_C(512)<<20)

static void set_error(char *error, size_t length, const char *text)
{
	if (error && length)
		snprintf(error, length, "%s", text);
}

int linux_boot_run(const linux_boot_config*config,char*error,size_t length){
	int kernel_fd,initrd_fd=-1,result;
	size_t commandline_length;
	unsigned long flags=0;
	if(linux_boot_privilege(error,length)<0||
	   linux_boot_validate(config,error,length)<0)return -1;
	if(geteuid()!=0){
		ipcbus_value*args=ipcbus_value_map();
		ipcbus_result reply={0};
		int bus=-1,status=-1,saved;
		if(!args||ipcbus_value_set(args,"kernel",ipcbus_value_string(config->kernel))<0||
			ipcbus_value_set(args,"initrd",ipcbus_value_string(config->initrd))<0||
			ipcbus_value_set(args,"dtb",ipcbus_value_string(config->dtb))<0||
			ipcbus_value_set(args,"commandline",ipcbus_value_string(config->commandline))<0||
			ipcbus_value_set(args,"use_initrd",ipcbus_value_bool(config->use_initrd))<0||
			ipcbus_value_set(args,"use_dtb",ipcbus_value_bool(config->use_dtb))<0)
			goto request_done;
		if((bus=ipcbus_create())<0||ipcbus_call_method(
			bus,BOOTMGR_BUS_PATH,"BootLinux",args,&reply
		)<0)goto request_done;
		status=reply.status;
		if(status<0){errno=-status;set_error(error,length,strerror(errno));}
	request_done:
		saved=errno;
		ipcbus_result_release(bus,&reply);
		ipcbus_value_free(args);
		if(bus>=0)ipcbus_destroy(bus);
		if(status<0){if(!saved)errno=EIO;else errno=saved;return -1;}
		return 0;
	}
	if(linux_boot_check_kernel(config->kernel,error,length)<0)return -1;
	if(config->use_dtb){
		kexec_options options={.maximum=UINT64_MAX};
		void*dtb_bytes=NULL;
		size_t dtb_length=0;
		if((result=boot_fdt_load_file(config->dtb,&dtb_bytes,&dtb_length))){
			errno=result;
			set_error(error,length,result==EINVAL?
				"The device tree blob is not a valid FDT":
				"Cannot read the device tree blob");
			return -1;
		}
		options.kernel=config->kernel;
		options.initrd=config->use_initrd?config->initrd:NULL;
		options.dtb_bytes=dtb_bytes;
		options.dtb_length=dtb_length;
		options.commandline=config->commandline;
		options.api=KEXEC_API_SEGMENTS;
		result=ktool_kexec_raw_load(&options);
		free(dtb_bytes);
		if(result<0){
			set_error(error,length,"The kernel refused the image");
			return -1;
		}
		if(reboot(RB_KEXEC)<0){
			set_error(error,length,"Starting the loaded kernel failed");
			return -1;
		}
		return 0;
	}
	if((kernel_fd=open(config->kernel,O_RDONLY|O_CLOEXEC))<0){
		set_error(error,length,"Cannot open the kernel image");
		return -1;
	}
	if(config->use_initrd){
		if((initrd_fd=open(config->initrd,O_RDONLY|O_CLOEXEC))<0){
			set_error(error,length,"Cannot open the ramdisk");
			close(kernel_fd);
			return -1;
		}
	}else flags|=KEXEC_FILE_NO_INITRAMFS;
	commandline_length=strlen(config->commandline)+1;
	result=kexec_file_load(kernel_fd,initrd_fd,commandline_length,
		config->commandline,flags);
	if(initrd_fd>=0)close(initrd_fd);
	close(kernel_fd);
	if(result<0){
		set_error(error,length,"The kernel refused the image");
		return -1;
	}
	if(reboot(RB_KEXEC)<0){
		set_error(error,length,"Starting the loaded kernel failed");
		return -1;
	}
	return 0;
}

static int linux_boot_copy_fd(int source,char*path,size_t size){
	char template[]="/run/bootmgrd-kexec-XXXXXX";
	char*buffer=malloc(65536);
	int target;
	uint64_t total=0;
	if(!buffer){errno=ENOMEM;return -1;}
	if(source<0||!path||size<sizeof(template)){free(buffer);errno=EINVAL;return -1;}
	if((target=mkstemp(template))<0){free(buffer);return -1;}
	for(;;){
		ssize_t count=read(source,buffer,65536);
		if(count<0){if(errno==EINTR)continue;goto fail;}
		if(!count)break;
		if((uint64_t)count>LINUX_BOOT_COPY_MAX-total){errno=EFBIG;goto fail;}
		total+=(uint64_t)count;
		for(ssize_t done=0;done<count;){
			ssize_t written=write(target,buffer+done,(size_t)(count-done));
			if(written<0){if(errno==EINTR)continue;goto fail;}
			done+=written;
		}
	}
	if(close(target)<0){int saved=errno;unlink(template);free(buffer);errno=saved;return -1;}
	free(buffer);
	strlcpy(path,template,size);
	return 0;
fail:
	{int saved=errno;close(target);unlink(template);errno=saved;}
	free(buffer);
	return -1;
}

int linux_boot_run_fds(
	const linux_boot_config*config,int kernel_fd,int initrd_fd,int dtb_fd,
	char*error,size_t length
){
	linux_boot_config copy;
	char kernel[64]={0},initrd[64]={0},dtb[64]={0};
	int result,saved;
	if(!config||kernel_fd<0){errno=EINVAL;return -1;}
	copy=*config;
	if(linux_boot_copy_fd(kernel_fd,kernel,sizeof(kernel))<0)goto fail;
	if(copy.use_initrd&&linux_boot_copy_fd(initrd_fd,initrd,sizeof(initrd))<0)goto fail;
	if(copy.use_dtb&&linux_boot_copy_fd(dtb_fd,dtb,sizeof(dtb))<0)goto fail;
	strlcpy(copy.kernel,kernel,sizeof(copy.kernel));
	if(copy.use_initrd)strlcpy(copy.initrd,initrd,sizeof(copy.initrd));
	if(copy.use_dtb)strlcpy(copy.dtb,dtb,sizeof(copy.dtb));
	result=linux_boot_run(&copy,error,length);
	saved=errno;
	unlink(kernel);unlink(initrd);unlink(dtb);
	close(kernel_fd);if(initrd_fd>=0)close(initrd_fd);if(dtb_fd>=0)close(dtb_fd);
	errno=saved;
	return result;
fail:
	saved=errno;
	unlink(kernel);unlink(initrd);unlink(dtb);
	close(kernel_fd);if(initrd_fd>=0)close(initrd_fd);if(dtb_fd>=0)close(dtb_fd);
	errno=saved;
	return -1;
}

int linux_boot_privilege(char*error,size_t length){
	gid_t groups[32];
	int count;
	if(geteuid()==0||getgid()==AUX_KEXEC_GID)return 0;
	count=getgroups((int)(sizeof(groups)/sizeof(*groups)),groups);
	if(count>=0)for(int index=0;index<count;index++)
		if(groups[index]==AUX_KEXEC_GID)return 0;
	errno=EACCES;
	set_error(error,length,"Kexec group permission is required to boot Linux");
	return -1;
}
