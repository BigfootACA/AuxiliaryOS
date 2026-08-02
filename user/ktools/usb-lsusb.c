/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usb-common.h"

typedef struct lsusb_options{
	bool verbose;
	bool tree;
	bool have_bus;
	bool have_device;
	bool have_vendor;
	bool have_product;
	unsigned bus;
	unsigned device;
	unsigned vendor;
	unsigned product;
	unsigned matches;
}lsusb_options;

static void lsusb_usage(void){
	puts("Usage: lsusb [options]...\n"
	     "List USB devices\n"
	     "  -v, --verbose          Increase verbosity (show descriptors)\n"
	     "  -s [[bus]:][devnum]    Show only devices with specified bus/device\n"
	     "  -d vendor:[product]    Show only specified vendor/product IDs\n"
	     "  -D device              Examine one usbfs device node\n"
	     "  -t, --tree             Dump the physical USB device hierarchy\n"
	     "  -V, --version          Show version\n"
	     "  -h, --help             Show this help");
}

static bool lsusb_matches(ktool_usb_device*device,const lsusb_options*options){
	unsigned vendor=ktool_usb_u16(&device->device->idVendor);
	unsigned product=ktool_usb_u16(&device->device->idProduct);
	return (!options->have_bus||device->busnum==options->bus)&&
		(!options->have_device||device->devnum==options->device)&&
		(!options->have_vendor||vendor==options->vendor)&&
		(!options->have_product||product==options->product);
}

static const char*transfer_name(unsigned attributes){
	switch(attributes&USB_ENDPOINT_XFERTYPE_MASK){
		case USB_ENDPOINT_XFER_CONTROL:return "Control";
		case USB_ENDPOINT_XFER_ISOC:return "Isochronous";
		case USB_ENDPOINT_XFER_BULK:return "Bulk";
		case USB_ENDPOINT_XFER_INT:return "Interrupt";
		default:return "Unknown";
	}
}

static void print_endpoint(const struct usb_endpoint_descriptor*endpoint){
	printf("      Endpoint Descriptor:\n"
	       "        bLength             %u\n"
	       "        bDescriptorType     %u\n"
	       "        bEndpointAddress  0x%02x  EP %u %s\n"
	       "        bmAttributes        %u  Transfer Type %s\n"
	       "        wMaxPacketSize  0x%04x\n"
	       "        bInterval           %u\n",
		endpoint->bLength,endpoint->bDescriptorType,endpoint->bEndpointAddress,
		endpoint->bEndpointAddress&USB_ENDPOINT_NUMBER_MASK,
		(endpoint->bEndpointAddress&USB_DIR_IN)?"IN":"OUT",
		endpoint->bmAttributes,transfer_name(endpoint->bmAttributes),
		ktool_usb_u16(&endpoint->wMaxPacketSize),endpoint->bInterval);
}

static void print_interface(ktool_usb_device*device,
	const struct usb_interface_descriptor*interface
){
	struct usbdevfs_getdriver request={.interface=interface->bInterfaceNumber};
	const char*driver="(none)";
	if(ioctl(device->fd,USBDEVFS_GETDRIVER,&request)==0)driver=request.driver;
	printf("    Interface Descriptor:\n"
	       "      bLength             %u\n"
	       "      bDescriptorType     %u\n"
	       "      bInterfaceNumber    %u\n"
	       "      bAlternateSetting   %u\n"
	       "      bNumEndpoints       %u\n"
	       "      bInterfaceClass     %u %s\n"
	       "      bInterfaceSubClass  %u\n"
	       "      bInterfaceProtocol  %u\n"
	       "      iInterface          %u\n"
	       "      Driver              %s\n",
		interface->bLength,interface->bDescriptorType,
		interface->bInterfaceNumber,interface->bAlternateSetting,
		interface->bNumEndpoints,interface->bInterfaceClass,
		ktool_usb_class_name(interface->bInterfaceClass),
		interface->bInterfaceSubClass,interface->bInterfaceProtocol,
		interface->iInterface,driver);
}

static void print_configuration(ktool_usb_device*device){
	const struct usb_descriptor_header*header;
	const struct usb_config_descriptor*config;
	size_t offset=0;
	while(offset+sizeof(*header)<=device->configuration_length){
		header=(const struct usb_descriptor_header*)(device->configuration+offset);
		if(header->bLength<sizeof(*header)||
		   header->bLength>device->configuration_length-offset)break;
		if(header->bDescriptorType==USB_DT_CONFIG&&
		   header->bLength>=sizeof(struct usb_config_descriptor)){
			config=(const struct usb_config_descriptor*)header;
			printf("  Configuration Descriptor:\n"
			       "    bLength             %u\n"
			       "    bDescriptorType     %u\n"
			       "    wTotalLength       %u\n"
			       "    bNumInterfaces      %u\n"
			       "    bConfigurationValue %u\n"
			       "    iConfiguration      %u\n"
			       "    bmAttributes      0x%02x\n"
			       "    MaxPower            %umA\n",
				config->bLength,config->bDescriptorType,
				ktool_usb_u16(&config->wTotalLength),config->bNumInterfaces,
				config->bConfigurationValue,config->iConfiguration,
				config->bmAttributes,config->bMaxPower*2);
		}else if(header->bDescriptorType==USB_DT_INTERFACE&&
		   header->bLength>=sizeof(struct usb_interface_descriptor))
			print_interface(device,(const struct usb_interface_descriptor*)header);
		else if(header->bDescriptorType==USB_DT_ENDPOINT&&
		   header->bLength>=sizeof(struct usb_endpoint_descriptor))
			print_endpoint((const struct usb_endpoint_descriptor*)header);
		else printf("      Extra Descriptor: type %u, length %u\n",
			header->bDescriptorType,header->bLength);
		offset+=header->bLength;
	}
}

static void print_verbose(ktool_usb_device*device){
	struct usb_device_descriptor*desc=device->device;
	char manufacturer[128]={0},product[128]={0},serial[128]={0};
	ktool_usb_string(device,desc->iManufacturer,manufacturer,sizeof(manufacturer));
	ktool_usb_string(device,desc->iProduct,product,sizeof(product));
	ktool_usb_string(device,desc->iSerialNumber,serial,sizeof(serial));
	printf("Device Descriptor:\n"
	       "  bLength                %u\n"
	       "  bDescriptorType        %u\n"
	       "  bcdUSB               %x.%02x\n"
	       "  bDeviceClass           %u %s\n"
	       "  bDeviceSubClass        %u\n"
	       "  bDeviceProtocol        %u\n"
	       "  bMaxPacketSize0        %u\n"
	       "  idVendor           0x%04x\n"
	       "  idProduct          0x%04x\n"
	       "  bcdDevice            %x.%02x\n"
	       "  iManufacturer          %u %s\n"
	       "  iProduct               %u %s\n"
	       "  iSerial                 %u %s\n"
	       "  bNumConfigurations     %u\n",
		desc->bLength,desc->bDescriptorType,ktool_usb_u16(&desc->bcdUSB)>>8,
		ktool_usb_u16(&desc->bcdUSB)&0xff,desc->bDeviceClass,
		ktool_usb_class_name(desc->bDeviceClass),desc->bDeviceSubClass,
		desc->bDeviceProtocol,desc->bMaxPacketSize0,
		ktool_usb_u16(&desc->idVendor),ktool_usb_u16(&desc->idProduct),
		ktool_usb_u16(&desc->bcdDevice)>>8,ktool_usb_u16(&desc->bcdDevice)&0xff,
		desc->iManufacturer,manufacturer,desc->iProduct,product,
		desc->iSerialNumber,serial,desc->bNumConfigurations);
	print_configuration(device);
}

static void print_summary(ktool_usb_device*device){
	char manufacturer[128]={0},product[128]={0};
	ktool_usb_string(device,device->device->iManufacturer,manufacturer,
		sizeof(manufacturer));
	ktool_usb_string(device,device->device->iProduct,product,sizeof(product));
	printf("Bus %03u Device %03u: ID %04x:%04x",
		device->busnum,device->devnum,ktool_usb_u16(&device->device->idVendor),
		ktool_usb_u16(&device->device->idProduct));
	if(manufacturer[0])printf(" %s",manufacturer);
	if(product[0])printf(" %s",product);
	putchar('\n');
}

static void print_tree(ktool_usb_device*device){
	unsigned depth=device->connection.num_ports;
	printf("%*s|__ Port",(int)(depth*4),"");
	for(unsigned i=0;i<MIN(depth,(unsigned)sizeof(device->connection.ports));i++)
		printf(".%u",device->connection.ports[i]);
	printf(": Dev %u, If 0, Class=%s, %s, %uM\n",device->devnum,
		ktool_usb_class_name(device->device->bDeviceClass),
		ktool_usb_speed_name(device->speed),ktool_usb_speed_mbps(device->speed));
}

static int lsusb_visit(ktool_usb_device*device,void*data){
	lsusb_options*options=data;
	if(!lsusb_matches(device,options))return 0;
	options->matches++;
	if(options->tree)print_tree(device);
	else{
		print_summary(device);
		if(options->verbose)print_verbose(device);
	}
	return 0;
}

static const char*option_value(int argc,char**argv,int*index,const char*name){
	if(*index+1>=argc){ktool_error("option '%s' needs an argument",name);return NULL;}
	return argv[++*index];
}

int lsusb_main(int argc,char**argv){
	lsusb_options options={0};
	ktool_usb_device device;
	const char*direct=NULL,*value;
	unsigned first=0,second=0;
	bool have_first=false,have_second=false;
	int r;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"-h")||!strcmp(argv[i],"--help")){
			lsusb_usage();return 0;
		}else if(!strcmp(argv[i],"-V")||!strcmp(argv[i],"--version")){
			puts("lsusb (ktools) 1.0");return 0;
		}else if(!strcmp(argv[i],"-v")||!strcmp(argv[i],"--verbose"))
			options.verbose=true;
		else if(!strcmp(argv[i],"-t")||!strcmp(argv[i],"--tree"))
			options.tree=true;
		else if(!strcmp(argv[i],"-D")){
			if(!(direct=option_value(argc,argv,&i,"-D")))return 1;
		}else if(!strcmp(argv[i],"-s")){
			if(!(value=option_value(argc,argv,&i,"-s")))return 1;
			if(ktool_usb_parse_pair(value,10,255,&first,&have_first,
			   &second,&have_second)<0){ktool_error("invalid bus/device '%s'",value);return 1;}
			if(strchr(value,':')){
				options.bus=first,options.have_bus=have_first;
				options.device=second,options.have_device=have_second;
			}else options.device=first,options.have_device=true;
		}else if(!strcmp(argv[i],"-d")){
			if(!(value=option_value(argc,argv,&i,"-d")))return 1;
			if(ktool_usb_parse_pair(value,16,0xffff,&first,&have_first,
			   &second,&have_second)<0||!have_first){
				ktool_error("invalid vendor/product '%s'",value);return 1;
			}
			options.vendor=first,options.have_vendor=true;
			options.product=second,options.have_product=have_second;
		}else if(argv[i][0]=='-'){
			ktool_error("unknown option '%s'",argv[i]);return 1;
		}else{ktool_error("unexpected argument '%s'",argv[i]);return 1;}
	}
	if(direct){
		if(ktool_usb_open(direct,&device)<0){ktool_perror(direct);return 1;}
		if(lsusb_matches(&device,&options)){
			options.matches++;
			if(options.tree)print_tree(&device);
			else if(options.verbose)print_verbose(&device);
			else print_summary(&device);
		}
		ktool_usb_close(&device);
		return options.matches?0:1;
	}
	r=ktool_usb_scan(lsusb_visit,&options);
	if(r<0){ktool_perror("/dev/bus/usb");return 1;}
	return 0;
}
