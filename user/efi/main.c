/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
#include<unistd.h>
#include<fcntl.h>
#include<getopt.h>
#include<sys/ioctl.h>
#include<linux/efi-exec.h>

static void help(void){
	puts("Usage: efi list");
	puts("       efi create [--pages PAGES] [--reserve MIB|all] [--execution auto|el0|el1|native]");
	puts("       efi info ID");
	puts("       efi destroy ID");
	puts("       efi terminate ID");
	puts("       efi run [--runtime ID] FILE [ARG...]");
	puts("\nManage EFI execution domains and run native EFI applications.");
	puts("\n  -p, --pages PAGES      reserve this many pages, rounded to a power of two");
	puts("  -m, --reserve MIB      claim MIB of RAM; the memory map offers only that");
	puts("                         all claims free RAM above 4 GiB but a margin for the host");
	puts("  -e, --execution LEVEL choose the execution level for a new Runtime;");
	puts("                         native runs trusted firmware at EL1 on CPU0");
	puts("  -r, --runtime ID       select the Runtime for run (default: 1)");
	puts("  -h, --help             display this help and exit");
	puts("\nRun options precede FILE. Remaining arguments become UTF-16 LoadOptions.");
	puts("Terminate stops all applications in the selected Runtime.");
}

static bool number(const char*text,uint64_t*value){
	char*end;
	if(!text||!*text||*text=='-')return false;
	errno=0;
	unsigned long long parsed=strtoull(text,&end,0);
	if(errno||*end)return false;
	*value=parsed;
	return true;
}

static const char*state_name(aux_efi_domain_state state){
	switch(state){
		case AUX_EFI_DOMAIN_LIVE:return "live";
		case AUX_EFI_DOMAIN_DYING:return "dying";
		case AUX_EFI_DOMAIN_DEAD:return "dead";
		default:return "unknown";
	}
}

static const char*execution_name(aux_efi_execution_level execution){
	switch(execution){
		case AUX_EFI_EXECUTION_AUTO:return "auto";
		case AUX_EFI_EXECUTION_EL0:return "el0";
		case AUX_EFI_EXECUTION_EL1:return "el1";
		case AUX_EFI_EXECUTION_NATIVE:return "native";
		default:return "unknown";
	}
}

static void print_info(const aux_efi_domain_info*info){
	printf(
		"%llu generation=%llu execution=%s state=%s pages=%llu free=%llu physical=0x%llx\n",
		(unsigned long long)info->id,(unsigned long long)info->generation,
		execution_name((aux_efi_execution_level)info->execution),state_name((aux_efi_domain_state)info->state),(unsigned long long)info->pages,
		(unsigned long long)info->free_pages,(unsigned long long)info->physical_start
	);
}

static int list(int fd){
	aux_efi_list_request*request=calloc(1,sizeof(*request));
	if(!request)return -1;
	request->version=AUX_EFI_CONTROL_VERSION;
	request->capacity=AUX_EFI_LIST_MAX;
	int result=0;
	do{
		if(ioctl(fd,AUX_EFI_LIST,request)<0){
			result=-1;
			break;
		}
		for(uint32_t i=0;i<request->count;i++)print_info(&request->domains[i]);
		request->cursor=request->next;
	}while(request->next);
	free(request);
	return result;
}

static int create(int fd,int argc,char**argv){
	static const struct option options[]={
		{"pages",required_argument,NULL,'p'},
		{"reserve",required_argument,NULL,'m'},
		{"execution",required_argument,NULL,'e'},
		{"help",no_argument,NULL,'h'},
		{0,0,0,0},
	};
	aux_efi_domain_request request={.version=AUX_EFI_CONTROL_VERSION,.reserve_order=10};
	int option;
	optind=1;
	while((option=getopt_long(argc,argv,"p:m:e:h",options,NULL))!=-1){
		if(option=='h'){
			help();
			return 0;
		}
		if(option=='p'){
			uint64_t pages;
			if(!number(optarg,&pages)||!pages||pages>4096){
				errno=EINVAL;
				return -1;
			}
			request.reserve_order=0;
			while((1ULL<<request.reserve_order)<pages)request.reserve_order++;
		}else if(option=='m'){
			uint64_t mib;
			if(!strcmp(optarg,"all"))mib=AUX_EFI_RESERVE_ALL;
			else if(!number(optarg,&mib)||!mib||mib>=AUX_EFI_RESERVE_ALL){
				errno=EINVAL;
				return -1;
			}
			request.reserve_mib=(uint32_t)mib;
		}else if(option=='e'){
			if(!strcmp(optarg,"auto"))request.execution=AUX_EFI_EXECUTION_AUTO;
			else if(!strcmp(optarg,"el0"))request.execution=AUX_EFI_EXECUTION_EL0;
			else if(!strcmp(optarg,"el1"))request.execution=AUX_EFI_EXECUTION_EL1;
			else if(!strcmp(optarg,"native"))request.execution=AUX_EFI_EXECUTION_NATIVE;
			else{
				errno=EINVAL;
				return -1;
			}
		}else{
			errno=EINVAL;
			return -1;
		}
	}
	if(optind!=argc){
		errno=EINVAL;
		return -1;
	}
	if(ioctl(fd,AUX_EFI_CREATE,&request)<0)return -1;
	print_info(&request.info);
	return 0;
}

static int run(int fd,int argc,char**argv){
	static const struct option options[]={
		{"runtime",required_argument,NULL,'r'},
		{"help",no_argument,NULL,'h'},
		{0,0,0,0},
	};
	aux_efi_run_request*request=calloc(1,sizeof(*request));
	int result=-1,option;
	if(!request)return -1;
	request->version=AUX_EFI_CONTROL_VERSION;
	request->id=1;
	optind=1;
	while((option=getopt_long(argc,argv,"+r:h",options,NULL))!=-1){
		if(option=='h'){
			help();
			result=0;
			goto done;
		}
		if(option!='r'||!number(optarg,&request->id)){
			errno=EINVAL;
			goto done;
		}
	}
	if(optind==argc||strlen(argv[optind])>=sizeof(request->path)){
		errno=EINVAL;
		goto done;
	}
	strcpy(request->path,argv[optind++]);
	for(;optind<argc;optind++){
		size_t length=strlen(argv[optind])+1;
		if(length>sizeof(request->arguments)-request->arguments_size){
			errno=E2BIG;
			goto done;
		}
		memcpy(request->arguments+request->arguments_size,argv[optind],length);
		request->arguments_size+=length;
	}
	if(ioctl(fd,AUX_EFI_RUN,request)<0)goto done;
	printf(
		"Runtime %llu generation %llu: EFI_STATUS=0x%016llx valid=%u exit=%d\n",
		(unsigned long long)request->id,(unsigned long long)request->generation,
		(unsigned long long)request->status,request->status_valid,request->exit_code
	);
	result=request->exit_code?1:0;
done:
	free(request);
	return result;
}

int main(int argc,char**argv){
	if(argc<2||!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h")){
		help();
		return argc<2?2:0;
	}
	if(argc==3&&!strcmp(argv[1],"run")&&(!strcmp(argv[2],"--help")||!strcmp(argv[2],"-h"))){
		help();
		return 0;
	}
	for(int i=2;i<argc;i++)if(!strcmp(argv[i],"--help")&&strcmp(argv[1],"run")){
		help();
		return 0;
	}
	int fd=open("/dev/efi",O_RDWR|O_CLOEXEC),result=-1;
	if(fd<0){
		fprintf(stderr,"efi: /dev/efi: %s\n",strerror(errno));
		return 1;
	}
	if(!strcmp(argv[1],"list")&&argc==2)result=list(fd);
	else if(!strcmp(argv[1],"create"))result=create(fd,argc-1,argv+1);
	else if(!strcmp(argv[1],"run"))result=run(fd,argc-1,argv+1);
	else if((!strcmp(argv[1],"info")||!strcmp(argv[1],"destroy")||!strcmp(argv[1],"terminate"))&&argc==3){
		aux_efi_domain_request request={.version=AUX_EFI_CONTROL_VERSION};
		if(number(argv[2],&request.id)){
			unsigned long command=AUX_EFI_QUERY;
			if(!strcmp(argv[1],"destroy"))command=AUX_EFI_DESTROY;
			if(!strcmp(argv[1],"terminate"))command=AUX_EFI_TERMINATE;
			result=ioctl(fd,command,&request);
			if(!result)print_info(&request.info);
		}else errno=EINVAL;
	}else errno=EINVAL;
	if(result<0)fprintf(stderr,"efi: %s: %s\n",argv[1],strerror(errno));
	close(fd);
	return result<0?1:result;
}
