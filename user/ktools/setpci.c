/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pci-common.h"

typedef struct register_name{
	const char*name;
	uint16_t offset;
	uint8_t size;
}register_name;

typedef struct setpci_options{
	bool force,verbose,dry_run;
	int status;
}setpci_options;

typedef struct setpci_group{
	ktool_pci_selector selector;
	char**operations;
	int operation_count,matches;
	bool selector_set;
	setpci_options*options;
}setpci_group;

static const register_name registers[]={
	{"VENDOR_ID",PCI_VENDOR_ID,2},{"DEVICE_ID",PCI_DEVICE_ID,2},
	{"COMMAND",PCI_COMMAND,2},{"STATUS",PCI_STATUS,2},
	{"REVISION",PCI_REVISION_ID,1},{"CLASS_PROG",PCI_CLASS_PROG,1},
	{"CLASS_DEVICE",PCI_CLASS_DEVICE,2},{"CACHE_LINE_SIZE",0x0c,1},
	{"LATENCY_TIMER",0x0d,1},{"HEADER_TYPE",PCI_HEADER_TYPE,1},
	{"BIST",0x0f,1},{"BASE_ADDRESS_0",PCI_BASE_ADDRESS_0,4},
	{"BASE_ADDRESS_1",PCI_BASE_ADDRESS_1,4},
	{"BASE_ADDRESS_2",PCI_BASE_ADDRESS_2,4},
	{"BASE_ADDRESS_3",PCI_BASE_ADDRESS_3,4},
	{"BASE_ADDRESS_4",PCI_BASE_ADDRESS_4,4},
	{"BASE_ADDRESS_5",PCI_BASE_ADDRESS_5,4},
	{"SUBSYSTEM_VENDOR_ID",PCI_SUBSYSTEM_VENDOR_ID,2},
	{"SUBSYSTEM_ID",PCI_SUBSYSTEM_ID,2},
	{"CAPABILITIES",PCI_CAPABILITY_LIST,1},
	{"INTERRUPT_LINE",PCI_INTERRUPT_LINE,1},
	{"INTERRUPT_PIN",PCI_INTERRUPT_PIN,1},
	{"PRIMARY_BUS",PCI_PRIMARY_BUS,1},{"SECONDARY_BUS",PCI_SECONDARY_BUS,1},
	{"SUBORDINATE_BUS",PCI_SUBORDINATE_BUS,1},
	{"SEC_LATENCY_TIMER",0x1b,1},{"SEC_STATUS",0x1e,2},
	{"BRIDGE_CONTROL",0x3e,2},
};

static void usage(void){
	puts("Usage: setpci [<options>] (<device>+ <reg>[=<values>]*)*\n\n"
	     "Device: -s, --select BDF  [[[domain:]bus:]slot][.func]\n"
	     "        -d, --id ID       vendor:device[:class]\n"
	     "Options: -v, --verbose    verbose output\n"
	     "         -D, --demo       list changes without writing\n"
	     "         -f, --force      do not fail on an empty selection\n"
	     "         -r, --raw        request direct configuration access\n"
	     "         -A, --access METHOD  use proc or linux-proc\n"
	     "             --dumpregs   list known register names\n"
	     "         -h, --help       display this help\n"
	     "         -V, --version    display version information\n"
	     "Register: <address>|<name>|[E]CAP_<name>[+offset].(B|W|L)\n"
	     "Value: <hex>[,<hex>...] or <hex>:<mask>");
}

enum{OPTION_DUMPREGS=0x100};

static const struct option long_options[]={
	{"select",required_argument,NULL,'s'},
	{"id",required_argument,NULL,'d'},
	{"force",no_argument,NULL,'f'},
	{"verbose",no_argument,NULL,'v'},
	{"demo",no_argument,NULL,'D'},
	{"raw",no_argument,NULL,'r'},
	{"dumpregs",no_argument,NULL,OPTION_DUMPREGS},
	{"access",required_argument,NULL,'A'},
	{"parameter",required_argument,NULL,'O'},
	{"debug",no_argument,NULL,'G'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static void dump_registers(void){
	puts("cap pos w name");
	for(size_t i=0;i<ARRAY_SIZE(registers);i++)
		printf("     %02x %c %s\n",registers[i].offset,
			registers[i].size==1?'B':registers[i].size==2?'W':'L',
			registers[i].name);
	puts("  01 00 - CAP_PM\n  05 00 - CAP_MSI\n  10 00 - CAP_EXP\n"
	     "  11 00 - CAP_MSIX\n0027 00 - ECAP_LMR\n0023 00 - ECAP_DVSEC\n"
	     "0015 00 - ECAP_REBAR\n001d 00 - ECAP_DPC");
}

static bool parse_hex(const char*text,uint32_t limit,uint32_t*out){
	uint64_t value;
	if(!text||!*text||!ktool_parse_u64(text,&value,16)||value>limit)return false;
	*out=(uint32_t)value;
	return true;
}

static const register_name*find_register(const char*name){
	for(size_t i=0;i<ARRAY_SIZE(registers);i++)
		if(!strcasecmp(name,registers[i].name))return &registers[i];
	return NULL;
}

static bool capability_id(const char*name,bool extended,uint16_t*id){
	struct capability_name{const char*name;uint16_t id;};
	static const struct capability_name conventional[]={
		{"PM",PCI_CAP_ID_PM},{"AGP",PCI_CAP_ID_AGP},{"VPD",PCI_CAP_ID_VPD},
		{"MSI",PCI_CAP_ID_MSI},{"PCIX",PCI_CAP_ID_PCIX},{"HT",PCI_CAP_ID_HT},
		{"VNDR",PCI_CAP_ID_VNDR},{"EXP",PCI_CAP_ID_EXP},
		{"MSIX",PCI_CAP_ID_MSIX},{"SATA",PCI_CAP_ID_SATA},
		{"AF",PCI_CAP_ID_AF},{"EA",PCI_CAP_ID_EA},
	};
	static const struct capability_name ext[]={
		{"AER",PCI_EXT_CAP_ID_ERR},{"VC",PCI_EXT_CAP_ID_VC},
		{"DSN",PCI_EXT_CAP_ID_DSN},{"VNDR",PCI_EXT_CAP_ID_VNDR},
		{"ACS",PCI_EXT_CAP_ID_ACS},{"ARI",PCI_EXT_CAP_ID_ARI},
		{"ATS",PCI_EXT_CAP_ID_ATS},{"SRIOV",PCI_EXT_CAP_ID_SRIOV},
		{"REBAR",PCI_EXT_CAP_ID_REBAR},{"LTR",PCI_EXT_CAP_ID_LTR},
		{"DPC",PCI_EXT_CAP_ID_DPC},{"L1PM",PCI_EXT_CAP_ID_L1SS},
		{"PTM",PCI_EXT_CAP_ID_PTM},{"DVSEC",PCI_EXT_CAP_ID_DVSEC},
		{"DLNK",PCI_EXT_CAP_ID_DLF},{"16GT",PCI_EXT_CAP_ID_PL_16GT},
		{"LMR",PCI_EXT_CAP_ID_LMR},{"32GT",PCI_EXT_CAP_ID_PL_32GT},
		{"DOE",PCI_EXT_CAP_ID_DOE},{"IDE",PCI_EXT_CAP_ID_IDE},
		{"64GT",PCI_EXT_CAP_ID_PL_64GT},
	};
	const struct capability_name*table=extended?ext:conventional;
	size_t count=extended?ARRAY_SIZE(ext):ARRAY_SIZE(conventional);
	uint32_t value;
	if(*name=='_')name++;
	for(size_t i=0;i<count;i++)if(!strcasecmp(name,table[i].name)){
		*id=table[i].id;
		return true;
	}
	if(!parse_hex(name,extended?0xffff:0xff,&value))return false;
	*id=(uint16_t)value;
	return true;
}

static unsigned find_capability_n(int fd,uint16_t id,bool extended,unsigned nth){
	unsigned pos,seen_count=0,ttl;
	if(extended){
		pos=0x100,ttl=256;
		while(ttl--){
			uint8_t raw[4];
			uint32_t header;
			if(ktool_pci_config_read(fd,pos,raw,sizeof(raw))<0)return 0;
			header=ktool_pci_get(raw,0,4);
			if(PCI_EXT_CAP_ID(header)==0||PCI_EXT_CAP_ID(header)==0xffff)return 0;
			if(PCI_EXT_CAP_ID(header)==id&&seen_count++==nth)return pos;
			pos=PCI_EXT_CAP_NEXT(header);
			if(pos<0x100||pos>0xffc||(pos&3))return 0;
		}
		return 0;
	}
	{
		uint8_t header[64],next;
		uint64_t visited=0;
		if(ktool_pci_config_read(fd,0,header,sizeof(header))<0||
		   !(ktool_pci_get(header,PCI_STATUS,2)&PCI_STATUS_CAP_LIST))return 0;
		next=header[(header[PCI_HEADER_TYPE]&PCI_HEADER_TYPE_MASK)==
			PCI_HEADER_TYPE_CARDBUS?0x14:PCI_CAPABILITY_LIST];
		ttl=48;
		while(ttl--&&next){
			uint8_t cap[2];
			next&=(uint8_t)~3U;
			if(next<0x40||next>0xfc||(visited&(1ULL<<(next>>2))))return 0;
			visited|=1ULL<<(next>>2);
			if(ktool_pci_config_read(fd,next,cap,sizeof(cap))<0)return 0;
			if(cap[0]==id&&seen_count++==nth)return next;
			next=cap[1];
		}
	}
	return 0;
}

typedef struct parsed_register{
	unsigned offset,size;
	bool capability,extended;
	uint16_t capability_id;
	unsigned instance;
}parsed_register;

static bool parse_register(char*text,parsed_register*out){
	const register_name*known;
	char*instance=strchr(text,'@'),*suffix,*addition;
	uint32_t value;
	if(instance){
		*instance++=0;
		if(!parse_hex(instance,255,&value))return false;
		out->instance=value;
	}
	suffix=strrchr(text,'.');
	if(suffix){
		if(suffix[2]||
		   (suffix[1]!='B'&&suffix[1]!='b'&&suffix[1]!='W'&&suffix[1]!='w'&&
		    suffix[1]!='L'&&suffix[1]!='l'))return false;
		out->size=(suffix[1]=='B'||suffix[1]=='b')?1:
			((suffix[1]=='W'||suffix[1]=='w')?2:4);
		*suffix=0;
	}
	addition=strchr(text,'+');
	if(addition){
		*addition++=0;
		if(!parse_hex(addition,0xfff,&value))return false;
		out->offset=value;
	}
	if(!strncasecmp(text,"ECAP",4)){
		out->capability=true,out->extended=true;
		if(!capability_id(text+4,true,&out->capability_id))return false;
	}else if(!strncasecmp(text,"CAP",3)){
		out->capability=true;
		if(!capability_id(text+3,false,&out->capability_id))return false;
	}else if((known=find_register(text))){
		out->offset+=known->offset;
		if(!out->size)out->size=known->size;
	}else{
		if(!parse_hex(text,0xfff,&value))return false;
		out->offset+=value;
	}
	return true;
}

static bool parse_value(char*text,unsigned size,uint32_t*value,uint32_t*mask){
	char*colon=strchr(text,':');
	uint32_t limit=size==1?0xff:(size==2?0xffff:0xffffffffU);
	if(colon)*colon++=0;
	if(!parse_hex(text,limit,value))return false;
	if(colon){if(!parse_hex(colon,limit,mask))return false;}
	else *mask=limit;
	return true;
}

static void encode(uint8_t*out,uint32_t value,unsigned size){
	for(unsigned i=0;i<size;i++)out[i]=(uint8_t)(value>>(i*8));
}

static int execute_operation(
	const ktool_pci_device*d,const char*argument,setpci_options*options
){
	char copy[512],address[24],*values,*next;
	parsed_register reg={0};
	unsigned offset;
	if(strlen(argument)>=sizeof(copy)){
		ktool_error("register operation is too long");return 1;
	}
	strlcpy(copy,argument,sizeof(copy));
	values=strchr(copy,'=');
	if(values)*values++=0;
	if(values&&!*values){ktool_error("missing register value");return 1;}
	if(!parse_register(copy,&reg)){
		ktool_error("invalid register '%s'",argument);return 1;
	}
	if(!reg.size){ktool_error("missing width in register '%s'",argument);return 1;}
	offset=reg.offset;
	if(reg.capability){
		unsigned base=find_capability_n(d->fd,reg.capability_id,
			reg.extended,reg.instance);
		if(!base){
			if(!options->force)ktool_error("%s: capability not found",argument);
			return options->force?0:1;
		}
		offset+=base;
	}
	if(offset>d->config_size||reg.size>d->config_size-offset){
		ktool_error("register offset exceeds configuration space");return 1;
	}
	ktool_pci_address(d,address,sizeof(address));
	if(!values){
		uint8_t raw[4];
		uint32_t value;
		if(ktool_pci_config_read(d->fd,offset,raw,reg.size)<0){
			ktool_perror(address);return 1;
		}
		value=ktool_pci_get(raw,0,reg.size);
		if(options->verbose)printf("%s @%03x = ",address,offset);
		printf("%0*x\n",(int)reg.size*2,value);
		return 0;
	}
	for(unsigned index=0;values&&*values;index++,values=next){
		uint8_t raw[4];
		uint32_t value,mask,old,new_value;
		next=strchr(values,',');
		if(next){
			*next++=0;
			if(!*next){ktool_error("missing register value");return 1;}
		}
		if(!parse_value(values,reg.size,&value,&mask)){
			ktool_error("invalid value '%s'",values);return 1;
		}
		if(index>(d->config_size-offset)/reg.size-1){
			ktool_error("register value list exceeds configuration space");return 1;
		}
		if(ktool_pci_config_read(d->fd,offset+index*reg.size,raw,reg.size)<0){
			ktool_perror(address);return 1;
		}
		old=ktool_pci_get(raw,0,reg.size);
		new_value=(old&~mask)|(value&mask);
		if(options->verbose||options->dry_run)
			printf("%s @%03x %0*x -> %0*x%s\n",address,
				offset+index*reg.size,(int)reg.size*2,old,
				(int)reg.size*2,new_value,options->dry_run?" (demo)":"");
		if(options->dry_run)continue;
		encode(raw,new_value,reg.size);
		if(ktool_pci_config_write(d->fd,offset+index*reg.size,raw,reg.size)<0){
			ktool_perror(address);return 1;
		}
	}
	return 0;
}

static int configure_device(const ktool_pci_device*d,void*data){
	setpci_group*group=data;
	setpci_options*options=group->options;
	if(!ktool_pci_match(d,&group->selector))return 0;
	group->matches++;
	for(int i=0;i<group->operation_count;i++)
		if(execute_operation(d,group->operations[i],options)!=0)
			options->status=1;
	return 0;
}

static bool group_writes(const setpci_group*group){
	for(int i=0;i<group->operation_count;i++)
		if(strchr(group->operations[i],'='))return true;
	return false;
}

int setpci_main(int argc,char**argv){
	setpci_options options={0};
	setpci_group*groups=calloc((size_t)argc,sizeof(*groups));
	char**operations=malloc((size_t)argc*sizeof(*operations));
	int option,result,group_count=1,operation_count=0;
	if(!groups||!operations){ktool_perror("setpci");free(groups),free(operations);return 1;}
	groups[0].operations=operations,groups[0].options=&options;
	optind=0;
	while((option=getopt_long(argc,argv,"-s:d:A:O:fvDrGhV",
	   long_options,NULL))>=0){
		setpci_group*group=&groups[group_count-1];
		if(option==1){
			operations[operation_count++]=optarg;
			group->operation_count++;
			continue;
		}
		if(option=='s'){
			if(group->operation_count){
				group=&groups[group_count++];
				group->operations=operations+operation_count,group->options=&options;
			}
			if(!ktool_pci_parse_bdf(optarg,&group->selector)){
				ktool_error("invalid -s selector");free(groups),free(operations);return 1;
			}
			group->selector_set=true;
		}else if(option=='d'){
			if(group->operation_count){
				group=&groups[group_count++];
				group->operations=operations+operation_count,group->options=&options;
			}
			if(!ktool_pci_parse_id(optarg,&group->selector)){
				ktool_error("invalid -d selector");free(groups),free(operations);return 1;
			}
			group->selector_set=true;
		}else if(option=='A'){
			if(!strcmp(optarg,"help")){
				puts("proc\tLinux /proc/bus/pci access");
				free(groups),free(operations);return 0;
			}
			if(strcmp(optarg,"proc")&&strcmp(optarg,"linux-proc")){
				ktool_error("unsupported PCI access method '%s'",optarg);
				free(groups),free(operations);return 1;
			}
		}else if(option=='O'){
			ktool_error("PCI access parameters are not supported");
			free(groups),free(operations);return 1;
		}else if(option=='f')options.force=true;
		else if(option=='v')options.verbose=true;
		else if(option=='D')options.dry_run=true;
		else if(option=='r'||option=='G')continue;
		else if(option==OPTION_DUMPREGS){
			dump_registers();free(groups),free(operations);return 0;
		}else if(option=='h'){
			usage();free(groups),free(operations);return 0;
		}else if(option=='V'){
			puts("setpci (ktools) 1.0");free(groups),free(operations);return 0;
		}else{usage();free(groups),free(operations);return 1;}
	}
	for(;optind<argc;optind++){
		setpci_group*group=&groups[group_count-1];
		operations[operation_count++]=argv[optind];
		group->operation_count++;
	}
	for(int i=0;i<group_count;i++)if(!groups[i].selector_set||
	   !groups[i].operation_count){
		ktool_error(!groups[i].selector_set?
			"filter specification expected":"register operation expected");
		free(groups),free(operations);
		return 1;
	}
	for(int i=0;i<group_count;i++){
		bool write=!options.dry_run&&group_writes(&groups[i]);
		result=ktool_pci_scan(write,configure_device,&groups[i]);
		if(result<0){
			ktool_perror("/proc/bus/pci");free(groups),free(operations);return 1;
		}
		if(!groups[i].matches&&!options.force){
			ktool_error("no devices selected");options.status=1;
		}
	}
	free(groups),free(operations);
	return options.status;
}
