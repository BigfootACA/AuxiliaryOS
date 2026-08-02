/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usbhid-dump.h"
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
	hid_configuration(device,&configuration,&configuration_length);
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

static const char*hid_value(int argc,char**argv,int*index,const char*equal,
	const char*name
){
	if(equal)return equal+1;
	if(*index+1>=argc){ktool_error("option '%s' needs an argument",name);return NULL;}
	return argv[++*index];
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
	const char*value,*equal;
	uint64_t number;
	unsigned first=0,second=0;
	bool have_first=false,have_second=false;
	for(int i=1;i<argc;i++){
		equal=strchr(argv[i],'=');
		if(!strcmp(argv[i],"-h")||!strcmp(argv[i],"--help")){
			hid_usage();return 0;
		}else if(!strcmp(argv[i],"-v")||!strcmp(argv[i],"--version")){
			puts("usbhid-dump (ktools) 1.0");return 0;
		}else if(!strcmp(argv[i],"-p")||!strcmp(argv[i],"--stream-paused"))
			options.paused=true;
		else if(!strcmp(argv[i],"-f")||!strcmp(argv[i],"--stream-feedback"))
			options.feedback=true;
		else if(!strcmp(argv[i],"-s")||!strcmp(argv[i],"-a")||
		   !strncmp(argv[i],"--address=",10)||!strcmp(argv[i],"--address")){
			if(!(value=hid_value(argc,argv,&i,equal,"--address")))return 1;
			if(ktool_usb_parse_pair(value,10,255,&first,&have_first,
			   &second,&have_second)<0||!have_first){
				ktool_error("invalid address '%s'",value);return 1;
			}
			options.bus=first,options.have_bus=first!=0;
			options.device=second,options.have_device=have_second&&second!=0;
		}else if(!strcmp(argv[i],"-d")||!strcmp(argv[i],"-m")||
		   !strncmp(argv[i],"--model=",8)||!strcmp(argv[i],"--model")){
			if(!(value=hid_value(argc,argv,&i,equal,"--model")))return 1;
			if(ktool_usb_parse_pair(value,16,0xffff,&first,&have_first,
			   &second,&have_second)<0||!have_first){
				ktool_error("invalid model '%s'",value);return 1;
			}
			options.vendor=first,options.have_vendor=first!=0;
			options.product=second,options.have_product=have_second&&second!=0;
		}else if(!strcmp(argv[i],"-i")||!strncmp(argv[i],"--interface=",12)||
		   !strcmp(argv[i],"--interface")){
			if(!(value=hid_value(argc,argv,&i,equal,"--interface")))return 1;
			if(!ktool_parse_u64(value,&number,10)||number>255){
				ktool_error("invalid interface '%s'",value);return 1;
			}
			options.interface=(unsigned)number,options.have_interface=true;
		}else if(!strcmp(argv[i],"-e")||!strncmp(argv[i],"--entity=",9)||
		   !strcmp(argv[i],"--entity")){
			if(!(value=hid_value(argc,argv,&i,equal,"--entity")))return 1;
			if(parse_entity(value,&options.entity)<0){
				ktool_error("invalid entity '%s'",value);return 1;
			}
		}else if(!strcmp(argv[i],"-t")||
		   !strncmp(argv[i],"--stream-timeout=",17)||
		   !strcmp(argv[i],"--stream-timeout")){
			if(!(value=hid_value(argc,argv,&i,equal,"--stream-timeout")))return 1;
			if(!ktool_parse_u64(value,&number,10)||number>UINT_MAX){
				ktool_error("invalid timeout '%s'",value);return 1;
			}
			options.timeout=(unsigned)number;
		}else{ktool_error("unknown option '%s'",argv[i]);return 1;}
	}
	hid_stop=0,hid_paused=options.paused;
	signal(SIGINT,hid_signal),signal(SIGTERM,hid_signal);
	signal(SIGUSR1,hid_signal),signal(SIGUSR2,hid_signal);
	if(ktool_usb_scan(hid_visit,&options)<0){ktool_perror("/dev/bus/usb");return 1;}
	return options.failures||!options.matches?1:0;
}
