/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usbhid-dump.h"
#include<getopt.h>
#include<limits.h>
#include<signal.h>

volatile int hid_stop;
volatile int hid_paused;

static void hid_signal(int signal_number){
	if(signal_number==SIGUSR1)hid_paused=1;
	else if(signal_number==SIGUSR2)hid_paused=0;
	else hid_stop=1;
}

static void hid_usage(void){
	puts("Usage: usbhid-dump [OPTION]...\n"
	     "Dump USB device HID report descriptor(s) and/or stream(s).\n\n"
	     "  -h, --help                       show this help\n"
	     "  -v, --version                    show version\n"
	     "  -s, -a, --address=bus[:dev]      filter decimal bus/device; zero is any\n"
	     "  -d, -m, --model=vid[:pid]        filter hex vendor/product; zero is any\n"
	     "  -i, --interface=NUMBER           filter interface; 255 matches any\n"
	     "  -e, --entity=descriptor|stream|all\n"
	     "  -t, --stream-timeout=NUMBER      interrupt timeout in ms\n"
	     "  -p, --stream-paused              start stream output paused\n"
	     "  -f, --stream-feedback            print one dot per transfer");
}

static const struct option hid_long_options[]={
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'v'},
	{"address",required_argument,NULL,'a'},
	{"model",required_argument,NULL,'m'},
	{"interface",required_argument,NULL,'i'},
	{"entity",required_argument,NULL,'e'},
	{"stream-timeout",required_argument,NULL,'t'},
	{"stream-paused",no_argument,NULL,'p'},
	{"stream-feedback",no_argument,NULL,'f'},
	{NULL,0,NULL,0},
};

static bool hid_device_matches(ktool_usb_device*device,const hid_options*options){
	return (!options->have_bus||device->busnum==options->bus)&&
		(!options->have_device||device->devnum==options->device)&&
		(!options->have_vendor||
		 ktool_usb_u16(&device->device->idVendor)==options->vendor)&&
		(!options->have_product||
		 ktool_usb_u16(&device->device->idProduct)==options->product);
}

static int fetch_report(ktool_usb_device*device,unsigned interface,
	unsigned length,hid_options*options
){
	struct usbdevfs_ctrltransfer control;
	uint8_t*report;
	bool restore=false;
	int got,status=0;
	if(!length||length>65535)return 0;
	if(!(report=malloc(length))){options->failures++;return -1;}
	if(hid_claim_interface(device,interface,&restore)<0){
		ktool_error("%03u:%03u:%03u: claim: %s",device->busnum,
			device->devnum,interface,strerror(errno));
		options->failures++,free(report);
		return -1;
	}
	control=(struct usbdevfs_ctrltransfer){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,.wValue=(uint16_t)USB_DT_REPORT<<8,
		.wIndex=(uint16_t)interface,.wLength=(uint16_t)length,
		.timeout=1000,.data=report,
	};
	got=ioctl(device->fd,USBDEVFS_CONTROL,&control);
	if(got<0){
		ktool_error("%03u:%03u:%03u: report descriptor: %s",device->busnum,
			device->devnum,interface,strerror(errno));
		options->failures++,status=-1;
	}else{
		hid_record_header(device,interface,"DESCRIPTOR");
		hid_hex(report,(size_t)got);
		putchar('\n');
	}
	if(hid_release_interface(device,interface,restore)<0){
		ktool_error("%03u:%03u:%03u: release/reconnect: %s",device->busnum,
			device->devnum,interface,strerror(errno));
		options->failures++,status=-1;
	}
	free(report);
	return status;
}

static void dump_descriptors(ktool_usb_device*device,hid_options*options){
	const struct usb_descriptor_header*header;
	const struct usb_interface_descriptor*interface=NULL;
	const uint8_t*configuration,*raw;
	size_t configuration_length;
	size_t offset=0;
	ktool_usb_active_configuration(device,&configuration,&configuration_length);
	while(offset+sizeof(*header)<=configuration_length){
		raw=configuration+offset;
		header=(const struct usb_descriptor_header*)raw;
		if(header->bLength<sizeof(*header)||
		   header->bLength>configuration_length-offset)break;
		if(header->bDescriptorType==USB_DT_INTERFACE&&
		   header->bLength>=sizeof(*interface)){
			const struct usb_interface_descriptor*found=(const void*)header;
			interface=found->bAlternateSetting==0?found:NULL;
		}
		else if(header->bDescriptorType==USB_DT_HID&&header->bLength>=9&&
		   interface&&interface->bInterfaceClass==USB_CLASS_HID&&
		   hid_interface_matches(interface->bInterfaceNumber,options)){
			unsigned count=raw[5];
			for(unsigned i=0;i<count;i++){
				size_t at=6+(size_t)i*3;
				if(at+3>header->bLength)break;
				if(raw[at]==USB_DT_REPORT){
					options->matches++;
					fetch_report(device,interface->bInterfaceNumber,
						(uint16_t)raw[at+1]|(uint16_t)raw[at+2]<<8,options);
				}
			}
		}
		offset+=header->bLength;
	}
}

static int hid_visit(ktool_usb_device*device,void*data){
	hid_options*options=data;
	if(!hid_device_matches(device,options))return 0;
	if(options->entity&HID_ENTITY_DESCRIPTOR)dump_descriptors(device,options);
	if(options->entity&HID_ENTITY_STREAM)hid_dump_streams(device,options);
	return hid_stop?1:0;
}

static int parse_entity(const char*value,hid_entity*out){
	size_t len=strlen(value);
	if(len&&!strncmp("descriptor",value,len))*out=HID_ENTITY_DESCRIPTOR;
	else if(len&&!strncmp("stream",value,len))*out=HID_ENTITY_STREAM;
	else if(len&&!strncmp("all",value,len))*out=HID_ENTITY_ALL;
	else return -1;
	return 0;
}

int usbhid_dump_main(int argc,char**argv){
	hid_options options={.timeout=60000,.entity=HID_ENTITY_DESCRIPTOR};
	const char*value;
	uint64_t number;
	unsigned first=0,second=0;
	bool have_first=false,have_second=false;
	int option;
	opterr=0,optind=0;
	while((option=getopt_long(argc,argv,"hvs:a:d:m:i:e:t:pf",
	   hid_long_options,NULL))>=0)switch(option){
		case 'h':hid_usage();return 0;
		case 'v':puts("usbhid-dump (ktools) 1.0");return 0;
		case 'p':options.paused=true;break;
		case 'f':options.feedback=true;break;
		case 's':case 'a':
			value=optarg;
			if(ktool_usb_parse_pair(value,10,255,&first,&have_first,
			   &second,&have_second)<0||!have_first||
			   (strchr(value,':')&&!have_second)){
				ktool_error("invalid address '%s'",value);return 1;
			}
			options.bus=first,options.have_bus=first!=0;
			options.device=second,options.have_device=have_second&&second!=0;
			break;
		case 'd':case 'm':
			value=optarg;
			if(ktool_usb_parse_pair(value,16,0xffff,&first,&have_first,
			   &second,&have_second)<0||!have_first||
			   (strchr(value,':')&&!have_second)){
				ktool_error("invalid model '%s'",value);return 1;
			}
			options.vendor=first,options.have_vendor=first!=0;
			options.product=second,options.have_product=have_second&&second!=0;
			break;
		case 'i':
			value=optarg;
			if(!ktool_parse_u64(value,&number,10)||number>255){
				ktool_error("invalid interface '%s'",value);return 1;
			}
			options.interface=(unsigned)number,options.have_interface=true;
			break;
		case 'e':
			value=optarg;
			if(parse_entity(value,&options.entity)<0){
				ktool_error("invalid entity '%s'",value);return 1;
			}
			break;
		case 't':
			value=optarg;
			if(!ktool_parse_u64(value,&number,10)||number>UINT_MAX){
				ktool_error("invalid timeout '%s'",value);return 1;
			}
			options.timeout=(unsigned)number;
			break;
		default:
			if(optopt)ktool_error("invalid option '-%c'",optopt);
			else ktool_error("invalid option");
			return 1;
	}
	if(optind<argc){ktool_error("unexpected argument '%s'",argv[optind]);return 1;}
	hid_stop=0,hid_paused=options.paused;
	signal(SIGINT,hid_signal),signal(SIGTERM,hid_signal);
	signal(SIGUSR1,hid_signal),signal(SIGUSR2,hid_signal);
	if(ktool_usb_scan(hid_visit,&options)<0){ktool_perror("/dev/bus/usb");return 1;}
	return options.failures||!options.matches?1:0;
}
