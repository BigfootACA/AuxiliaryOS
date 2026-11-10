/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"
#include<sys/reboot.h>
#include<config.h>
#include<generated/build-info.h>

typedef enum kexec_operation{
	KEXEC_OPERATION_DEFAULT,
	KEXEC_OPERATION_LOAD,
	KEXEC_OPERATION_EXECUTE,
	KEXEC_OPERATION_UNLOAD,
}kexec_operation;

typedef enum kexec_long_option{
	KEXEC_OPT_APPEND=256,
	KEXEC_OPT_INITRD,
	KEXEC_OPT_DTB,
	KEXEC_OPT_REUSE_CMDLINE,
	KEXEC_OPT_MEM_MIN,
	KEXEC_OPT_MEM_MAX,
}kexec_long_option;

static void usage(void){
	puts(
		"Usage: kexec [OPTION]... [KERNEL]\n"
		"Load or execute an ARM64 Linux Image. With no action, load and execute.\n\n"
		"  -l, --load                 load a kernel for later execution\n"
		"  -e, --exec                 execute the loaded kernel\n"
		"  -u, --unload               unload the selected image\n"
		"  -f, --force                load and execute immediately\n"
		"  -p, --load-panic           select the crash image\n"
		"  -S, --status               return 1 if loaded, 0 otherwise; default is crash\n"
		"                            use -l with -S to select the normal image\n"
		"  -s, --kexec-file-syscall    use the file loading syscall\n"
		"  -c, --kexec-syscall         use the segment loading syscall\n"
		"  -a, --kexec-syscall-auto    try file loading, then segment loading (default)\n"
		"  -y, --no-sync              skip filesystem sync before execution\n"
		"  -t, --type=TYPE            select Image format\n"
		"  -d, --debug                print loading diagnostics\n"
		"      --append=STRING        set the new kernel command line\n"
		"      --command-line=STRING  same as --append\n"
		"      --reuse-cmdline        reuse and optionally append to /proc/cmdline\n"
		"      --initrd=FILE          load an initial ramdisk\n"
		"      --ramdisk=FILE         same as --initrd\n"
		"      --dtb=FILE             use this device tree for segment loading\n"
		"      --mem-min=ADDRESS      lowest physical loading address\n"
		"      --mem-max=ADDRESS      highest physical loading address (inclusive)\n"
		"  -h, --help                 display this help and exit\n"
		"  -v, --version              display version and exit\n\n"
		"Options may appear before or after KERNEL; -- ends option processing."
	);
}

static int status(bool crash){
	const char*path=crash?"/sys/kernel/kexec_crash_loaded":"/sys/kernel/kexec_loaded";
	int descriptor=open(path,O_RDONLY|O_CLOEXEC);
	if(descriptor<0){
		if(errno==ENOENT)return 0;
		ktool_perror(path);
		return 2;
	}
	char value=0;
	ssize_t count;
	do{
		count=read(descriptor,&value,1);
	}while(count<0&&errno==EINTR);
	int error=errno;
	close(descriptor);
	if(count<0){
		errno=error;
		ktool_perror(path);
		return 2;
	}
	return count==1&&value=='1';
}

static int unload(const kexec_options*options){
	int result;
	if(options->api==KEXEC_API_SEGMENTS)
		return kexec_load(0,0,NULL,KEXEC_ARCH_AARCH64|(options->crash?KEXEC_ON_CRASH:0));
	result=kexec_file_load(-1,-1,0,NULL,KEXEC_FILE_UNLOAD|(options->crash?KEXEC_FILE_ON_CRASH:0));
	if(result<0&&errno==ENOSYS&&options->api==KEXEC_API_AUTO)
		return kexec_load(0,0,NULL,KEXEC_ARCH_AARCH64|(options->crash?KEXEC_ON_CRASH:0));
	return result;
}

static int load_file(const kexec_options*options){
	int kernel=open(options->kernel,O_RDONLY|O_CLOEXEC),initrd=-1;
	if(kernel<0)return -1;
	if(options->initrd&&(initrd=open(options->initrd,O_RDONLY|O_CLOEXEC))<0){
		int error=errno;
		close(kernel);
		errno=error;
		return -1;
	}
	unsigned long flags=options->initrd?0:KEXEC_FILE_NO_INITRAMFS;
	if(options->crash)flags|=KEXEC_FILE_ON_CRASH;
	if(options->debug)flags|=KEXEC_FILE_DEBUG;
	unsigned long length=options->commandline?strlen(options->commandline)+1:0;
	int result=kexec_file_load(kernel,initrd,length,options->commandline,flags);
	int error=errno;
	if(initrd>=0)close(initrd);
	close(kernel);
	errno=error;
	return result;
}

static char*reuse_commandline(const char*append){
	void*data;
	size_t length;
	if(ktool_kexec_read("/proc/cmdline",&data,&length))return NULL;
	char*old=data;
	while(length&&(old[length-1]=='\n'||old[length-1]=='\r'))length--;
	size_t extra=append?strlen(append):0;
	if(length>SIZE_MAX-extra-2){
		free(data);
		errno=EOVERFLOW;
		return NULL;
	}
	char*result=malloc(length+extra+2);
	if(!result){
		free(data);
		return NULL;
	}
	memcpy(result,old,length);
	if(extra){
		if(length)result[length++]=' ';
		memcpy(result+length,append,extra);
		length+=extra;
	}
	result[length]=0;
	free(data);
	return result;
}

int kexec_main(int argc,char**argv){
	static const struct option options[]={
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'v'},
		{"load",no_argument,NULL,'l'},
		{"exec",no_argument,NULL,'e'},
		{"unload",no_argument,NULL,'u'},
		{"force",no_argument,NULL,'f'},
		{"load-panic",no_argument,NULL,'p'},
		{"status",no_argument,NULL,'S'},
		{"kexec-file-syscall",no_argument,NULL,'s'},
		{"kexec-syscall",no_argument,NULL,'c'},
		{"kexec-syscall-auto",no_argument,NULL,'a'},
		{"no-sync",no_argument,NULL,'y'},
		{"type",required_argument,NULL,'t'},
		{"debug",no_argument,NULL,'d'},
		{"append",required_argument,NULL,KEXEC_OPT_APPEND},
		{"command-line",required_argument,NULL,KEXEC_OPT_APPEND},
		{"initrd",required_argument,NULL,KEXEC_OPT_INITRD},
		{"ramdisk",required_argument,NULL,KEXEC_OPT_INITRD},
		{"dtb",required_argument,NULL,KEXEC_OPT_DTB},
		{"reuse-cmdline",no_argument,NULL,KEXEC_OPT_REUSE_CMDLINE},
		{"mem-min",required_argument,NULL,KEXEC_OPT_MEM_MIN},
		{"mem-max",required_argument,NULL,KEXEC_OPT_MEM_MAX},
		{NULL,0,NULL,0},
	};
	kexec_options settings={.maximum=UINT64_MAX};
	kexec_operation operation=KEXEC_OPERATION_DEFAULT;
	bool force=false,no_sync=false,show_status=false,reuse=false,normal=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"aefhlpSucsvydt:",options,NULL))!=-1){
		switch(option){
			case 'h':usage();return 0;
			case 'v':puts("kexec (AuxiliaryOS) "CONFIG_VERSION);return 0;
			case 'a':settings.api=KEXEC_API_AUTO;break;
			case 's':settings.api=KEXEC_API_FILE;break;
			case 'c':settings.api=KEXEC_API_SEGMENTS;break;
			case 'f':force=true;break;
			case 'y':no_sync=true;break;
			case 'p':settings.crash=true;break;
			case 'd':settings.debug=true;break;
			case 'S':show_status=true;break;
			case 't':
				if(strcmp(optarg,"Image")){
					ktool_error("unknown kernel type '%s'",optarg);
					return 1;
				}
				break;
			case 'l':operation=KEXEC_OPERATION_LOAD;normal=true;break;
			case 'e':operation=KEXEC_OPERATION_EXECUTE;break;
			case 'u':operation=KEXEC_OPERATION_UNLOAD;break;
			case KEXEC_OPT_APPEND:settings.commandline=optarg;break;
			case KEXEC_OPT_INITRD:settings.initrd=optarg;break;
			case KEXEC_OPT_DTB:settings.dtb=optarg;break;
			case KEXEC_OPT_REUSE_CMDLINE:reuse=true;break;
			case KEXEC_OPT_MEM_MIN:
				if(!ktool_parse_u64(optarg,&settings.minimum,0))goto bad_address;
				settings.bounds=true;
				break;
			case KEXEC_OPT_MEM_MAX:
				if(!ktool_parse_u64(optarg,&settings.maximum,0))goto bad_address;
				settings.bounds=true;
				break;
			default:return 1;
		}
	}
	if(show_status)return status(settings.crash||!normal);
	if(settings.minimum>settings.maximum){
		ktool_error("invalid physical address bounds");
		return 1;
	}
	if(operation==KEXEC_OPERATION_UNLOAD||operation==KEXEC_OPERATION_EXECUTE){
		if(optind!=argc){
			ktool_error("unexpected kernel operand '%s'",argv[optind]);
			return 1;
		}
		if(operation==KEXEC_OPERATION_UNLOAD){
			if(!unload(&settings))return 0;
			ktool_perror("unload");
			return 1;
		}
	}else{
		if(argc-optind!=1){
			ktool_error("exactly one kernel image is required");
			return 1;
		}
		settings.kernel=argv[optind];
		if(settings.dtb||settings.bounds){
			if(settings.api==KEXEC_API_FILE){
				ktool_error("file loading cannot take DTB or placement operands");
				return 1;
			}
			settings.api=KEXEC_API_SEGMENTS;
		}
		char*combined=NULL;
		if(reuse){
			combined=reuse_commandline(settings.commandline);
			if(!combined){
				ktool_perror("/proc/cmdline");
				return 1;
			}
			settings.commandline=combined;
		}
		int result;
		if(settings.api==KEXEC_API_SEGMENTS)result=ktool_kexec_raw_load(&settings);
		else{
			result=load_file(&settings);
			if(result<0&&settings.api==KEXEC_API_AUTO&&(errno==ENOSYS||errno==ENOEXEC))result=ktool_kexec_raw_load(&settings);
		}
		int error=errno;
		free(combined);
		errno=error;
		if(result<0){
			ktool_perror(settings.kernel);
			return 1;
		}
		if(operation==KEXEC_OPERATION_LOAD&&!force)return 0;
	}
	if(!no_sync)sync();
	if(reboot(RB_KEXEC)<0){
		ktool_perror("execute");
		return 1;
	}
	return 0;
bad_address:
	ktool_error("invalid physical address '%s'",optarg);
	return 1;
}
