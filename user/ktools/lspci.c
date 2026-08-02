/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pci-common.h"

typedef struct lspci_options{
	ktool_pci_selector selector;
	unsigned verbose,hex,numeric,machine;
	bool tree,kernel,domain;
	int status,count;
}lspci_options;

static void usage(void){
	puts("Usage: lspci [<switches>]\n\n"
	     "Display: -v, --verbose       verbose output (-vv and -vvv accepted)\n"
	     "         -n, --numeric       numeric IDs (-nn shows names and IDs)\n"
	     "         -x, --hex-dump      config dump (-xxx 256, -xxxx 4096 bytes)\n"
	     "         -m, --machine       machine output (-mm accepted)\n"
	     "         -t, --tree          show the bus tree\n"
	     "         -k, --kernel        show kernel drivers when available\n"
	     "         -D, --domain        always show domain numbers\n"
	     "         -b, --bus-centric   show bus-visible addresses\n"
	     "Select:  -s, --slot BDF      select [[domain:]bus:]slot[.func]\n"
	     "         -d, --id ID         select vendor:device[:class]\n"
	     "Access:  -A, --access METHOD use proc or linux-proc\n"
	     "Other:   -h, --help          display this help\n"
	     "         -V, --version       display version information\n"
	     "DNS lookup, sysfs driver lookup, bus mapping and dump-file access are\n"
	     "not available in this build.");
}

static const struct option long_options[]={
	{"verbose",no_argument,NULL,'v'},
	{"numeric",no_argument,NULL,'n'},
	{"hex-dump",no_argument,NULL,'x'},
	{"machine",no_argument,NULL,'m'},
	{"tree",no_argument,NULL,'t'},
	{"kernel",no_argument,NULL,'k'},
	{"domain",no_argument,NULL,'D'},
	{"bus-centric",no_argument,NULL,'b'},
	{"slot",required_argument,NULL,'s'},
	{"id",required_argument,NULL,'d'},
	{"access",required_argument,NULL,'A'},
	{"parameter",required_argument,NULL,'O'},
	{"id-file",required_argument,NULL,'i'},
	{"module-map",required_argument,NULL,'p'},
	{"bus-map",no_argument,NULL,'M'},
	{"bridge-path",no_argument,NULL,'P'},
	{"dns",no_argument,NULL,'q'},
	{"debug",no_argument,NULL,'G'},
	{"dump-file",required_argument,NULL,'F'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static const char*class_name(uint32_t class_code){
	switch(class_code>>8){
		case 0x0000:return "Unclassified device";
		case 0x0100:return "SCSI storage controller";
		case 0x0101:return "IDE interface";
		case 0x0106:return "SATA controller";
		case 0x0107:return "Serial Attached SCSI controller";
		case 0x0108:return "Non-Volatile memory controller";
		case 0x0200:return "Ethernet controller";
		case 0x0280:return "Network controller";
		case 0x0300:return "VGA compatible controller";
		case 0x0380:return "Display controller";
		case 0x0401:return "Multimedia audio controller";
		case 0x0403:return "Audio device";
		case 0x0600:return "Host bridge";
		case 0x0601:return "ISA bridge";
		case 0x0604:return "PCI bridge";
		case 0x0680:return "Bridge";
		case 0x0700:return "Serial controller";
		case 0x0800:return "PIC";
		case 0x0805:return "SD Host controller";
		case 0x0c03:return "USB controller";
		case 0x0c05:return "SMBus";
		case 0x0c80:return "Serial bus controller";
		case 0x1200:return "Processing accelerators";
		default:return "Unknown device";
	}
}

static void display_address(
	const ktool_pci_device*d,const lspci_options*options,char*out,size_t len
){
	if(options->domain)
		ktool_pci_address(d,out,len);
	else snprintf(out,len,"%02x:%02x.%x",d->bus,
		PCI_SLOT(d->devfn),PCI_FUNC(d->devfn));
}

static void print_hex_dump(int fd,unsigned size,lspci_options*options){
	uint8_t*config=malloc(size);
	if(!config){ktool_perror("configuration dump");options->status=1;return;}
	if(ktool_pci_config_read(fd,0,config,size)<0){
		ktool_perror("configuration dump");
		options->status=1,free(config);
		return;
	}
	for(unsigned at=0;at<size;at+=16){
		printf("%02x:",at);
		for(unsigned i=0;i<16&&at+i<size;i++)printf(" %02x",config[at+i]);
		putchar('\n');
	}
	free(config);
}

static void print_capabilities(const ktool_pci_device*d){
	uint8_t pos=d->header[(d->header[PCI_HEADER_TYPE]&PCI_HEADER_TYPE_MASK)==
		PCI_HEADER_TYPE_CARDBUS?0x14:PCI_CAPABILITY_LIST];
	uint64_t seen=0;
	unsigned ttl=48;
	if(!(ktool_pci_get(d->header,PCI_STATUS,2)&PCI_STATUS_CAP_LIST))return;
	while(ttl--&&pos){
		uint8_t cap[2];
		pos&=(uint8_t)~3U;
		if(pos<0x40||pos>0xfc||(seen&(1ULL<<(pos>>2))))break;
		seen|=1ULL<<(pos>>2);
		if(ktool_pci_config_read(d->fd,pos,cap,sizeof(cap))<0)break;
		printf("\tCapabilities: [%02x] ID %02x\n",pos,cap[0]);
		pos=cap[1];
	}
}

static int show_device(const ktool_pci_device*d,void*data){
	lspci_options*o=data;
	uint16_t vendor,device,subvendor,subdevice;
	uint32_t class_revision,class_code;
	char address[24];
	if(!ktool_pci_match(d,&o->selector))return 0;
	vendor=(uint16_t)ktool_pci_get(d->header,PCI_VENDOR_ID,2);
	device=(uint16_t)ktool_pci_get(d->header,PCI_DEVICE_ID,2);
	class_revision=ktool_pci_get(d->header,PCI_CLASS_REVISION,4);
	class_code=class_revision>>8;
	subvendor=(uint16_t)ktool_pci_get(d->header,PCI_SUBSYSTEM_VENDOR_ID,2);
	subdevice=(uint16_t)ktool_pci_get(d->header,PCI_SUBSYSTEM_ID,2);
	display_address(d,o,address,sizeof(address));
	o->count++;
	if(o->tree){
		printf("-[%04x:%02x]---%02x.%x %04x:%04x\n",d->domain,d->bus,
			PCI_SLOT(d->devfn),PCI_FUNC(d->devfn),vendor,device);
		return 0;
	}
	if(o->machine){
		printf("%s \"%04x\" \"%04x\" \"%04x\" -r%02x -p%02x ",
			address,(unsigned)(class_code>>8),vendor,device,
			(unsigned)(class_revision&0xff),(unsigned)(class_code&0xff));
		if(subvendor||subdevice)printf("\"%04x\" \"%04x\"\n",subvendor,subdevice);
		else puts("\"\" \"\"");
	}else if(o->numeric==1){
		printf("%s %04x: %04x:%04x",address,
			(unsigned)(class_code>>8),vendor,device);
		if((class_revision&0xff)!=0)printf(" (rev %02x)",
			(unsigned)(class_revision&0xff));
		putchar('\n');
	}else{
		printf("%s %s [%04x]: %04x:%04x",address,class_name(class_code),
			(unsigned)(class_code>>8),vendor,device);
		if((class_revision&0xff)!=0)printf(" (rev %02x)",
			(unsigned)(class_revision&0xff));
		putchar('\n');
	}
	if(o->verbose){
		uint16_t command=(uint16_t)ktool_pci_get(d->header,PCI_COMMAND,2);
		printf("\tSubsystem: %04x:%04x\n",subvendor,subdevice);
		printf("\tFlags:%s%s%s, IRQ %u\n",
			(command&1)?" I/O":"",(command&2)?" memory":"",
			(command&4)?" bus master":"",d->header[PCI_INTERRUPT_LINE]);
		for(unsigned i=0;i<6;i++){
			uint32_t bar=ktool_pci_get(d->header,PCI_BASE_ADDRESS_0+i*4,4);
			if(!bar||bar==0xffffffff)continue;
			if(bar&PCI_BASE_ADDRESS_SPACE_IO)
				printf("\tRegion %u: I/O ports at %x\n",i,bar&~3U);
			else printf("\tRegion %u: Memory at %08x%s%s\n",i,bar&~15U,
				(bar&PCI_BASE_ADDRESS_MEM_TYPE_64)?" (64-bit)":"",
				(bar&PCI_BASE_ADDRESS_MEM_PREFETCH)?" (prefetchable)":"");
		}
		if(o->verbose>1)print_capabilities(d);
	}
	if(o->kernel)puts("\tKernel driver in use: unavailable");
	if(o->hex){
		unsigned size=o->hex>=4?4096:(o->hex>=3?256:64);
		if(size>d->config_size)size=(unsigned)d->config_size;
		print_hex_dump(d->fd,size,o);
	}
	return 0;
}

static int detect_domain(const ktool_pci_device*d,void*data){
	bool*show=data;
	if(d->domain)*show=true;
	return 0;
}

int lspci_main(int argc,char**argv){
	lspci_options options={0};
	int option,result;
	optind=0;
	while((option=getopt_long(argc,argv,
	   "vxnmtkDbPs:d:A:O:i:p:MqQGF:hV",long_options,NULL))>=0)
		switch(option){
		case 'v':options.verbose++;break;
		case 'x':options.hex++;break;
		case 'n':options.numeric++;break;
		case 'm':options.machine++;break;
		case 't':options.tree=true;break;
		case 'k':options.kernel=true;break;
		case 'D':options.domain=true;break;
		case 'b':break;
		case 's':
			if(!ktool_pci_parse_bdf(optarg,&options.selector)){
				ktool_error("invalid -s selector");return 1;
			}
			break;
		case 'd':
			if(!ktool_pci_parse_id(optarg,&options.selector)){
				ktool_error("invalid -d selector");return 1;
			}
			break;
		case 'A':
			if(!strcmp(optarg,"help")){puts("proc\tLinux /proc/bus/pci access");return 0;}
			if(strcmp(optarg,"proc")&&strcmp(optarg,"linux-proc")){
				ktool_error("unsupported PCI access method '%s'",optarg);return 1;
			}
			break;
		case 'h':usage();return 0;
		case 'V':puts("lspci (ktools) 1.0");return 0;
		case 'O':case 'i':case 'p':case 'M':case 'P':case 'q':case 'Q':
		case 'G':case 'F':
			ktool_error("requested PCI feature is not supported by this build");
			return 1;
		default:usage();return 1;
	}
	if(optind!=argc){usage();return 1;}
	if(!options.domain){
		result=ktool_pci_scan(false,detect_domain,&options.domain);
		if(result<0){ktool_perror("/proc/bus/pci");return 1;}
	}
	result=ktool_pci_scan(false,show_device,&options);
	if(result<0){ktool_perror("/proc/bus/pci");return 1;}
	return options.status;
}
