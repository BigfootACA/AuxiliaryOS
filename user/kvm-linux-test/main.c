/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A firmware-independent Linux VMM using only the public Linux KVM ABI. */
#include"vmm.h"
#include<getopt.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>

int main(int argc,char**argv){
	static const struct option options[]={
		{"kernel",required_argument,NULL,'k'},
		{"initrd",required_argument,NULL,'i'},
		{"dtb",required_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{"test",no_argument,NULL,'t'},
		{0,0,0,0},
	};
	const char*kernel="/guest/Image",*initrd="/guest/initramfs.cpio",*dtb="/guest/guest.dtb";
	int option;
	while((option=getopt_long(argc,argv,"k:i:d:ht",options,NULL))!=-1)switch(option){
		case 'k':kernel=optarg;break;
		case 'i':initrd=optarg;break;
		case 'd':dtb=optarg;break;
		case 't':break;
		case 'h':
			puts("Usage: kvm-linux-test --kernel Image --initrd FILE --dtb FILE\n\n"
				"Boot ARM64 Linux with 64 MiB RAM, the DT CPU topology and GICv2/v3, and a PL011 console.\n\n"
				"  -k, --kernel FILE  ARM64 Linux Image\n  -i, --initrd FILE  initramfs archive\n"
				"  -d, --dtb FILE     guest device tree (one to eight CPUs)\n"
				"  -t, --test         use fixtures from /guest (default)\n  -h, --help         display this help and exit");
			return 0;
		default:return 2;
	}
	if(optind!=argc)return 2;
	vmm_machine*machine=calloc(1,sizeof(*machine));
	if(!machine)return 1;
	vmm_active=machine;
	vmm_initialize(machine);
	int result=1;
	if(vmm_load(machine,kernel,initrd,dtb)||vmm_create(machine))goto done;
	printf("KVM_LINUX_BOOT_START: cpus%u gic%u\n",machine->cpu_count,machine->gic_kind);
	fflush(stdout);
	if(vmm_run(machine))goto done;
	printf("KVM_LINUX_CONSOLE_IRQS: %llu bytes%llu\n",(unsigned long long)machine->uart_assertions,(unsigned long long)machine->uart_bytes);
	puts("KVM_LINUX_SHUTDOWN");
	result=0;
done:
	if(result)fprintf(stderr,"kvm-linux-test failed: errno%d\n",errno);
	vmm_destroy(machine);
	vmm_active=NULL;
	free(machine);
	fflush(stdout);
	return result;
}
