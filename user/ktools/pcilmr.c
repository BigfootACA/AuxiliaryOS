/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pci-common.h"

#define PCI_LMR_CAPS            0x04
#define PCI_LMR_CAPS_DRIVER     0x0001
#define PCI_LMR_PORT_STATUS     0x06
#define PCI_LMR_STATUS_READY    0x0001
#define PCI_LMR_STATUS_SOFTWARE 0x0002

typedef struct pcilmr_options{
	bool scan,capabilities;
	ktool_pci_selector selectors[16];
	size_t selector_count;
	int matches,available,status;
}pcilmr_options;

static void usage(void){
	puts("Usage: pcilmr --scan\n"
	     "       pcilmr -c [domain:]bus:device.function [...]\n"
	     "       pcilmr [--margin] <link port> [<link options>]\n"
	     "       pcilmr --full [<common options>]\n\n"
	     "  --scan       scan for links with Lane Margining capability\n"
	     "  --margin     margin selected links (unavailable in this build)\n"
	     "  --full       margin every ready link (unavailable in this build)\n"
	     "  -c, --capabilities  print capabilities without running margining\n"
	     "  -r, --receivers LIST select receivers\n"
	     "  -t, --time STEPS     maximum timing steps\n"
	     "  -v, --voltage STEPS  maximum voltage steps\n"
	     "  -h, --help           display this help\n"
	     "      --version        display version information");
}

enum{OPTION_SCAN=0x100,OPTION_MARGIN,OPTION_FULL,OPTION_VERSION};

static const struct option long_options[]={
	{"scan",no_argument,NULL,OPTION_SCAN},
	{"margin",no_argument,NULL,OPTION_MARGIN},
	{"full",no_argument,NULL,OPTION_FULL},
	{"capabilities",no_argument,NULL,'c'},
	{"receivers",required_argument,NULL,'r'},
	{"time",required_argument,NULL,'t'},
	{"voltage",required_argument,NULL,'v'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,OPTION_VERSION},
	{NULL,0,NULL,0},
};

static const char*speed_name(unsigned speed){
	switch(speed){
		case 1:return "2.5";case 2:return "5.0";case 3:return "8.0";
		case 4:return "16.0";case 5:return "32.0";case 6:return "64.0";
		default:return "unknown";
	}
}

static bool selected(const ktool_pci_device*d,const pcilmr_options*options){
	if(!options->selector_count)return true;
	for(size_t i=0;i<options->selector_count;i++)
		if(ktool_pci_match(d,&options->selectors[i]))return true;
	return false;
}

static int inspect_link(const ktool_pci_device*d,void*data){
	pcilmr_options*options=data;
	uint8_t raw[4];
	uint16_t link_status,port_status,port_caps;
	uint32_t lmr_header;
	unsigned pcie,lmr,speed,width;
	char address[24];
	if(!selected(d,options))return 0;
	if(options->selector_count)options->matches++;
	pcie=ktool_pci_find_capability(d->fd,PCI_CAP_ID_EXP);
	lmr=ktool_pci_find_ext_capability(d->fd,PCI_EXT_CAP_ID_LMR);
	if(!pcie||!lmr){
		if(options->capabilities&&options->selector_count){
			ktool_pci_address(d,address,sizeof(address));
			ktool_error("%s: Lane Margining capability is unavailable",address);
			options->status=1;
		}
		return 0;
	}
	if(ktool_pci_config_read(d->fd,pcie+PCI_EXP_LNKSTA,raw,2)<0||
	   ktool_pci_config_read(d->fd,lmr+PCI_LMR_CAPS,raw+2,2)<0){
		options->status=1;
		return 0;
	}
	link_status=(uint16_t)ktool_pci_get(raw,0,2);
	port_caps=(uint16_t)ktool_pci_get(raw,2,2);
	if(ktool_pci_config_read(d->fd,lmr,raw,sizeof(raw))<0){
		options->status=1;
		return 0;
	}
	lmr_header=ktool_pci_get(raw,0,4);
	if(ktool_pci_config_read(d->fd,lmr+PCI_LMR_PORT_STATUS,raw,2)<0){
		options->status=1;
		return 0;
	}
	port_status=(uint16_t)ktool_pci_get(raw,0,2);
	speed=link_status&PCI_EXP_LNKSTA_CLS;
	width=(link_status&PCI_EXP_LNKSTA_NLW)>>4;
	ktool_pci_address(d,address,sizeof(address));
	options->available++;
	if(options->scan){
		printf("%s: %s GT/s x%u, LMR at %03x%s\n",address,
			speed_name(speed),width,lmr,
			(port_status&PCI_LMR_STATUS_READY)?" - Ready":"");
	}else{
		printf("Link %s\n",address);
		printf("\tLink Speed: %s GT/s\n",speed_name(speed));
		printf("\tNegotiated Link Width: %u\n",width);
		printf("\tLane Margining capability: %03x, version %u\n",lmr,
			(unsigned)PCI_EXT_CAP_VER(lmr_header));
		printf("\tMargining control: %s\n",
			(port_caps&PCI_LMR_CAPS_DRIVER)?"driver software":"port hardware");
		printf("\tMargining Ready: %s\n",
			(port_status&PCI_LMR_STATUS_READY)?"yes":"no");
		printf("\tMargining Software Ready: %s\n",
			(port_status&PCI_LMR_STATUS_SOFTWARE)?"yes":"no");
	}
	return 0;
}

int pcilmr_main(int argc,char**argv){
	pcilmr_options options={0};
	bool active=false;
	int option,result;
	optind=0;
	while((option=getopt_long(argc,argv,"hcr:t:v:e:o:d:l:p:g:TV",
	   long_options,NULL))>=0)switch(option){
		case OPTION_SCAN:options.scan=true;break;
		case 'c':options.capabilities=true;break;
		case OPTION_MARGIN:case OPTION_FULL:
		case 'r':case 't':case 'v':case 'e':case 'o':case 'd':case 'l':
		case 'p':case 'g':case 'T':case 'V':active=true;break;
		case 'h':usage();return 0;
		case OPTION_VERSION:puts("pcilmr (ktools) 1.0");return 0;
		default:usage();return 1;
	}
	for(int at=optind;at<argc;at++){
		if(options.selector_count>=ARRAY_SIZE(options.selectors)||
		   !ktool_pci_parse_bdf(argv[at],
		   &options.selectors[options.selector_count])){
			ktool_error("invalid link port '%s'",argv[at]);return 1;
		}
		options.selector_count++;
	}
	if(options.scan&&(options.capabilities||options.selector_count||active)){
		ktool_error("--scan cannot be combined with link operations");return 1;
	}
	if(active&&!options.capabilities){
		ktool_error("active lane margining is not supported by this build");
		return 1;
	}
	if(!options.scan&&!options.capabilities){usage();return 1;}
	if(options.capabilities&&!options.selector_count){
		ktool_error("-c requires at least one link port");return 1;
	}
	if(options.scan)
		puts("Links with Lane Margining at the Receiver capabilities:");
	result=ktool_pci_scan(false,inspect_link,&options);
	if(result<0){ktool_perror("/proc/bus/pci");return 1;}
	if(options.selector_count&&!options.matches){
		ktool_error("selected link port was not found");return 1;
	}
	return options.status;
}
