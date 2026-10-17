/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ktools.h"
#include<linux/aux-loop.h>

static void usage(void){
	puts("Usage:\n"
		" losetup [-r] FILE      attach FILE and print the new device name\n"
		" losetup -d DEVICE      detach a loop device\n\n"
		"Options:\n"
		" -r, --read-only        refuse writes to the device\n"
		" -d, --detach DEVICE    detach DEVICE (loopN or /dev/loopN)\n"
		" -h, --help             display this help and exit");
}

int losetup_main(int argc,char**argv){
	static const struct option options[]={
		{"read-only",no_argument,NULL,'r'},
		{"detach",required_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	aux_loop_request request={.version=AUX_LOOP_CONTROL_VERSION};
	const char*detach=NULL;
	int option;
	while((option=getopt_long(argc,argv,"rd:h",options,NULL))!=-1)switch(option){
		case 'r':request.flags|=AUX_LOOP_READ_ONLY;break;
		case 'd':detach=optarg;break;
		case 'h':usage();return 0;
		default:usage();return 2;
	}
	if(detach?optind!=argc:optind+1!=argc){
		usage();
		return 2;
	}
	const char*name=detach?ktool_basename(detach):argv[optind];
	char*target=detach?request.name:request.path;
	size_t capacity=detach?sizeof(request.name):sizeof(request.path);
	if(strlen(name)>=capacity){
		ktool_error("%s: name too long",name);
		return 1;
	}
	memcpy(target,name,strlen(name)+1);
	int fd=open("/dev/loop-control",O_RDWR|O_CLOEXEC);
	if(fd<0){
		ktool_perror("/dev/loop-control");
		return 1;
	}
	int result=ioctl(fd,detach?AUX_LOOP_DETACH:AUX_LOOP_ATTACH,&request);
	close(fd);
	if(result<0){
		ktool_perror(name);
		return 1;
	}
	if(!detach)printf("/dev/%s\n",request.name);
	return 0;
}
