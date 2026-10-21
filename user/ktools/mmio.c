/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Based on mmio by BigfootACA, commit 7bc4979873caef33f6adc6faec0296b9be25b2a6.
 * Modified in 2026 for ktools and for exact positioned I/O instead of mmap.
 */

#include"ktools.h"
#include<limits.h>
#include<time.h>

#define MMIO_DEVICE "/dev/mem"
#define MMIO_BUFFER 2048
#define MMIO_TTY_LIMIT 4096

typedef enum mmio_type{
	MMIO_TYPE_INVALID=0,
	MMIO_TYPE_8=1,
	MMIO_TYPE_16=2,
	MMIO_TYPE_32=4,
	MMIO_TYPE_64=8,
}mmio_type;

typedef struct mmio_table{
	const char*horizontal;
	const char*vertical;
	const char*top_left;
	const char*top_middle;
	const char*top_right;
	const char*bottom_left;
	const char*bottom_middle;
	const char*bottom_right;
}mmio_table;

typedef struct mmio_context{
	const char*device;
	const mmio_table*table;
	uint64_t step;
	bool force;
	bool decode_ascii;
	bool show_header;
}mmio_context;

static const mmio_table mmio_ascii_table={
	"-","|","+","+","+","+","+","+",
};

static const mmio_table mmio_unicode_table={
	"─","│","┌","┬","┐","└","┴","┘",
};

static const mmio_table mmio_unicode_fat_table={
	"═","║","╔","╦","╗","╚","╩","╝",
};

static void mmio_usage(void){
	puts("Usage: mmio [OPTION...] ACTION [ARGUMENT...]\n\n"
	     "Read, modify, copy, display, or watch memory-mapped device data.\n\n"
	     "Options:\n"
	     "  -d, --device=DEV        device or regular file (default /dev/mem)\n"
	     "  -f, --force             allow binary read output on a terminal\n"
	     "  -s, --step=BYTES        bytes per line for show and watch (default 8)\n"
	     "  -F, --dump-unicode-fat  draw display tables with heavy Unicode lines\n"
	     "  -U, --dump-unicode      draw display tables with Unicode lines\n"
	     "  -A, --dump-ascii        draw display tables with ASCII lines\n"
	     "  -D, --no-decode-ascii   omit the decoded character column\n"
	     "  -H, --no-show-header    omit the byte-offset header\n"
	     "  -h, --help              display this help and exit\n\n"
	     "Actions:\n"
	     "  load TYPE ADDR              read one value and print it in hexadecimal\n"
	     "  store TYPE ADDR VALUE       write one value\n"
	     "  set TYPE ADDR MASK          set the selected bits\n"
	     "  clr TYPE ADDR MASK          clear the selected bits\n"
	     "  fill TYPE ADDR LEN VALUE    fill a range with a repeated value\n"
	     "  zero ADDR LEN               fill a range with zero bytes\n"
	     "  read ADDR LEN [FILE]        copy a range to FILE or standard output\n"
	     "  write ADDR LEN [FILE]       copy FILE or standard input to a range\n"
	     "  show ADDR LEN               display a range as hexadecimal and text\n"
	     "  watch ADDR LEN [HZ]         display each change (default 1000 Hz)\n"
	     "  help                        display this help and exit\n\n"
	     "TYPE is b or 8, s or 16, l or 32, or q or 64.  Numeric arguments\n"
	     "accept decimal, octal with a leading 0, and hexadecimal with 0x.");
}

static const struct option mmio_long_options[]={
	{"device",required_argument,NULL,'d'},
	{"force",no_argument,NULL,'f'},
	{"step",required_argument,NULL,'s'},
	{"dump-unicode-fat",no_argument,NULL,'F'},
	{"dump-unicode",no_argument,NULL,'U'},
	{"dump-ascii",no_argument,NULL,'A'},
	{"no-decode-ascii",no_argument,NULL,'D'},
	{"no-show-header",no_argument,NULL,'H'},
	{"help",no_argument,NULL,'h'},
	{NULL,0,NULL,0},
};

static bool mmio_parse_number(const char*text,uint64_t*value,const char*what){
	if(ktool_parse_u64(text,value,0))return true;
	ktool_error("invalid %s '%s'",what,text?:"");
	return false;
}

static mmio_type mmio_parse_type(const char*text){
	if(!text)return MMIO_TYPE_INVALID;
	if(!strcmp(text,"8")||!strcasecmp(text,"b"))return MMIO_TYPE_8;
	if(!strcmp(text,"16")||!strcasecmp(text,"s"))return MMIO_TYPE_16;
	if(!strcmp(text,"32")||!strcasecmp(text,"l"))return MMIO_TYPE_32;
	if(!strcmp(text,"64")||!strcasecmp(text,"q"))return MMIO_TYPE_64;
	ktool_error("unknown operation type '%s'",text);
	return MMIO_TYPE_INVALID;
}

static bool mmio_check_range(uint64_t address,uint64_t length){
	if(address>(uint64_t)INT64_MAX||length>(uint64_t)INT64_MAX-address){
		ktool_error("address range is too large");
		return false;
	}
	return true;
}

static bool mmio_check_alignment(
	uint64_t address,uint64_t length,mmio_type type,bool check_length
){
	if(address%(uint64_t)type){
		ktool_error("address 0x%llx is not aligned to %u bytes",
			(unsigned long long)address,(unsigned)type);
		return false;
	}
	if(check_length&&length%(uint64_t)type){
		ktool_error("length 0x%llx is not aligned to %u bytes",
			(unsigned long long)length,(unsigned)type);
		return false;
	}
	return true;
}

static int mmio_open_device(const mmio_context*context,bool writing){
	int fd=open(context->device,(writing?O_RDWR:O_RDONLY)|O_SYNC);
	if(fd<0)ktool_perror(context->device);
	return fd;
}

static int mmio_seek(int fd,uint64_t address){
	if(address>(uint64_t)INT64_MAX){errno=EOVERFLOW;return -1;}
	return lseek(fd,(off_t)address,SEEK_SET)<0?-1:0;
}

/* Return one for an unexpected end of file and minus one for an I/O error. */
static int mmio_read_full(int fd,void*buffer,size_t length){
	unsigned char*at=buffer;
	while(length){
		ssize_t done=read(fd,at,length);
		if(done<0&&errno==EINTR)continue;
		if(done<0)return -1;
		if(!done)return 1;
		at+=done,length-=(size_t)done;
	}
	return 0;
}

static int mmio_read_at(int fd,uint64_t address,void*buffer,size_t length){
	if(mmio_seek(fd,address)<0)return -1;
	return mmio_read_full(fd,buffer,length);
}

static int mmio_write_full(int fd,const void*buffer,size_t length){
	const unsigned char*at=buffer;
	while(length){
		ssize_t done=write(fd,at,length);
		if(done<0&&errno==EINTR)continue;
		if(done<=0){if(!done)errno=EIO;return -1;}
		at+=done,length-=(size_t)done;
	}
	return 0;
}

static int mmio_write_at(int fd,uint64_t address,const void*buffer,size_t length){
	if(mmio_seek(fd,address)<0)return -1;
	return mmio_write_full(fd,buffer,length);
}

static uint64_t mmio_decode_value(const void*data,mmio_type type){
	uint8_t value8;
	uint16_t value16;
	uint32_t value32;
	uint64_t value64;
	switch(type){
	case MMIO_TYPE_8:memcpy(&value8,data,sizeof(value8));return value8;
	case MMIO_TYPE_16:memcpy(&value16,data,sizeof(value16));return value16;
	case MMIO_TYPE_32:memcpy(&value32,data,sizeof(value32));return value32;
	case MMIO_TYPE_64:memcpy(&value64,data,sizeof(value64));return value64;
	default:return 0;
	}
}

static void mmio_encode_value(void*data,mmio_type type,uint64_t value){
	uint8_t value8=(uint8_t)value;
	uint16_t value16=(uint16_t)value;
	uint32_t value32=(uint32_t)value;
	uint64_t value64=value;
	switch(type){
	case MMIO_TYPE_8:memcpy(data,&value8,sizeof(value8));break;
	case MMIO_TYPE_16:memcpy(data,&value16,sizeof(value16));break;
	case MMIO_TYPE_32:memcpy(data,&value32,sizeof(value32));break;
	case MMIO_TYPE_64:memcpy(data,&value64,sizeof(value64));break;
	default:break;
	}
}

static void mmio_print_value(uint64_t value,mmio_type type){
	switch(type){
	case MMIO_TYPE_8:printf("0x%02llx\n",(unsigned long long)value);break;
	case MMIO_TYPE_16:printf("0x%04llx\n",(unsigned long long)value);break;
	case MMIO_TYPE_32:printf("0x%08llx\n",(unsigned long long)value);break;
	case MMIO_TYPE_64:printf("0x%016llx\n",(unsigned long long)value);break;
	default:break;
	}
}

static int mmio_report_read(const char*path,int result){
	if(result<0)ktool_perror(path);
	else ktool_error("unexpected end of file while reading %s",path);
	return 1;
}

static int mmio_load_action(const mmio_context*context,int argc,char**argv){
	unsigned char data[8];
	uint64_t address;
	mmio_type type;
	int fd,result;
	if(argc!=3){ktool_error("usage: mmio load TYPE ADDR");return 1;}
	if((type=mmio_parse_type(argv[1]))==MMIO_TYPE_INVALID||
	   !mmio_parse_number(argv[2],&address,"address")||
	   !mmio_check_range(address,(uint64_t)type)||
	   !mmio_check_alignment(address,0,type,false))return 1;
	if((fd=mmio_open_device(context,false))<0)return 1;
	result=mmio_read_at(fd,address,data,(size_t)type);
	close(fd);
	if(result)return mmio_report_read(context->device,result);
	mmio_print_value(mmio_decode_value(data,type),type);
	return 0;
}

static int mmio_store_action(const mmio_context*context,int argc,char**argv){
	unsigned char data[8];
	uint64_t address,value;
	mmio_type type;
	int fd,result;
	if(argc!=4){ktool_error("usage: mmio store TYPE ADDR VALUE");return 1;}
	if((type=mmio_parse_type(argv[1]))==MMIO_TYPE_INVALID||
	   !mmio_parse_number(argv[2],&address,"address")||
	   !mmio_parse_number(argv[3],&value,"value")||
	   !mmio_check_range(address,(uint64_t)type)||
	   !mmio_check_alignment(address,0,type,false))return 1;
	mmio_encode_value(data,type,value);
	if((fd=mmio_open_device(context,true))<0)return 1;
	result=mmio_write_at(fd,address,data,(size_t)type);
	close(fd);
	if(result<0){ktool_perror(context->device);return 1;}
	return 0;
}

static int mmio_mask_action(
	const mmio_context*context,int argc,char**argv,bool set
){
	unsigned char data[8];
	uint64_t address,mask,value;
	mmio_type type;
	int fd,result;
	if(argc!=4){
		ktool_error("usage: mmio %s TYPE ADDR MASK",set?"set":"clr");
		return 1;
	}
	if((type=mmio_parse_type(argv[1]))==MMIO_TYPE_INVALID||
	   !mmio_parse_number(argv[2],&address,"address")||
	   !mmio_parse_number(argv[3],&mask,"mask")||
	   !mmio_check_range(address,(uint64_t)type)||
	   !mmio_check_alignment(address,0,type,false))return 1;
	if((fd=mmio_open_device(context,true))<0)return 1;
	result=mmio_read_at(fd,address,data,(size_t)type);
	if(result){close(fd);return mmio_report_read(context->device,result);}
	value=mmio_decode_value(data,type);
	value=set?value|mask:value&~mask;
	mmio_encode_value(data,type,value);
	result=mmio_write_at(fd,address,data,(size_t)type);
	close(fd);
	if(result<0){ktool_perror(context->device);return 1;}
	return 0;
}

static int mmio_fill_action(
	const mmio_context*context,int argc,char**argv,bool zero
){
	unsigned char buffer[MMIO_BUFFER];
	uint64_t address,length,value=0,remaining;
	mmio_type type=MMIO_TYPE_8;
	int fd;
	if((zero&&argc!=3)||(!zero&&argc!=5)){
		ktool_error("usage: mmio %s %s",zero?"zero":"fill",
			zero?"ADDR LEN":"TYPE ADDR LEN VALUE");
		return 1;
	}
	if(!zero&&(type=mmio_parse_type(argv[1]))==MMIO_TYPE_INVALID)return 1;
	if(!mmio_parse_number(argv[zero?1:2],&address,"address")||
	   !mmio_parse_number(argv[zero?2:3],&length,"length")||
	   (!zero&&!mmio_parse_number(argv[4],&value,"value"))||
	   !mmio_check_range(address,length)||
	   !mmio_check_alignment(address,length,type,true))return 1;
	if(zero)memset(buffer,0,sizeof(buffer));
	else for(size_t at=0;at<sizeof(buffer);at+=(size_t)type)
		mmio_encode_value(buffer+at,type,value);
	if((fd=mmio_open_device(context,true))<0)return 1;
	if(mmio_seek(fd,address)<0){ktool_perror(context->device);close(fd);return 1;}
	remaining=length;
	while(remaining){
		size_t chunk=(size_t)MIN(remaining,(uint64_t)sizeof(buffer));
		if(mmio_write_full(fd,buffer,chunk)<0){
			ktool_perror(context->device);close(fd);return 1;
		}
		remaining-=chunk;
	}
	close(fd);
	return 0;
}

static int mmio_copy_action(
	const mmio_context*context,int argc,char**argv,bool to_device
){
	unsigned char buffer[MMIO_BUFFER];
	const char*file,*read_name,*write_name;
	uint64_t address,length,remaining;
	bool close_file=false;
	int device,other;
	if(argc<3||argc>4){
		ktool_error("usage: mmio %s ADDR LEN [FILE]",to_device?"write":"read");
		return 1;
	}
	if(!mmio_parse_number(argv[1],&address,"address")||
	   !mmio_parse_number(argv[2],&length,"length")||
	   !mmio_check_range(address,length))return 1;
	if((device=mmio_open_device(context,to_device))<0)return 1;
	if(mmio_seek(device,address)<0){
		ktool_perror(context->device);close(device);return 1;
	}
	file=argc==4?argv[3]:"-";
	if(!strcmp(file,"-"))other=to_device?STDIN_FILENO:STDOUT_FILENO;
	else{
		other=open(file,to_device?O_RDONLY:O_WRONLY|O_CREAT|O_TRUNC,0600);
		if(other<0){ktool_perror(file);close(device);return 1;}
		close_file=true;
	}
	if(!to_device&&other==STDOUT_FILENO&&!context->force&&isatty(other)){
		if(length>MMIO_TTY_LIMIT){
			ktool_error("refusing to write binary data to a terminal; use --force");
			close(device);if(close_file)close(other);
			return 1;
		}
		ktool_error("warning: writing binary data to a terminal; use --force to suppress");
	}
	read_name=to_device?file:context->device;
	write_name=to_device?context->device:file;
	remaining=length;
	while(remaining){
		size_t chunk=(size_t)MIN(remaining,(uint64_t)sizeof(buffer));
		int result=mmio_read_full(to_device?other:device,buffer,chunk);
		if(result){
			if(result<0)ktool_perror(read_name);
			else ktool_error("unexpected end of file while reading %s",read_name);
			close(device);if(close_file)close(other);return 1;
		}
		if(mmio_write_full(to_device?device:other,buffer,chunk)<0){
			ktool_perror(write_name);
			close(device);if(close_file)close(other);return 1;
		}
		remaining-=chunk;
	}
	close(device);
	if(close_file)close(other);
	return 0;
}

static void mmio_repeat(const char*text,uint64_t count){
	while(count--)put(text);
}

static void mmio_dump_begin(const mmio_context*context){
	const mmio_table*table=context->table;
	if(context->show_header){
		mmio_repeat(" ",7);
		for(uint64_t at=0;at<context->step;at++)printf("%02llX ",
			(unsigned long long)at);
		if(context->decode_ascii)puts("  ASCII");
		else putchar('\n');
	}
	mmio_repeat(" ",5);
	put(table->top_left);
	mmio_repeat(table->horizontal,context->step*3+1);
	if(context->decode_ascii){
		put(table->top_middle);
		mmio_repeat(table->horizontal,context->step+2);
	}
	puts(table->top_right);
}

static void mmio_dump_row(
	const mmio_context*context,uint64_t offset,const unsigned char*data,size_t length
){
	printf("%04llX %s ",(unsigned long long)offset,context->table->vertical);
	for(size_t at=0;at<(size_t)context->step;at++){
		if(at<length)printf("%02X ",(unsigned)data[at]);
		else put("   ");
	}
	if(context->decode_ascii){
		printf("%s ",context->table->vertical);
		for(size_t at=0;at<(size_t)context->step;at++){
			if(at<length)putchar(isprint(data[at])?(char)data[at]:'.');
			else putchar(' ');
		}
		printf(" %s",context->table->vertical);
	}else put(context->table->vertical);
	putchar('\n');
}

static void mmio_dump_end(const mmio_context*context){
	const mmio_table*table=context->table;
	mmio_repeat(" ",5);
	put(table->bottom_left);
	mmio_repeat(table->horizontal,context->step*3+1);
	if(context->decode_ascii){
		put(table->bottom_middle);
		mmio_repeat(table->horizontal,context->step+2);
	}
	puts(table->bottom_right);
}

static void mmio_dump_memory(
	const mmio_context*context,const unsigned char*data,size_t length
){
	uint64_t offset=0;
	if(!length)return;
	mmio_dump_begin(context);
	while(offset<length){
		size_t chunk=MIN((size_t)context->step,length-(size_t)offset);
		mmio_dump_row(context,offset,data+(size_t)offset,chunk);
		offset+=chunk;
	}
	mmio_dump_end(context);
}

static int mmio_show_action(const mmio_context*context,int argc,char**argv){
	unsigned char buffer[256];
	uint64_t address,length,offset=0;
	int fd,result;
	if(argc!=3){ktool_error("usage: mmio show ADDR LEN");return 1;}
	if(!mmio_parse_number(argv[1],&address,"address")||
	   !mmio_parse_number(argv[2],&length,"length")||
	   !mmio_check_range(address,length))return 1;
	if(!length)return 0;
	if((fd=mmio_open_device(context,false))<0)return 1;
	mmio_dump_begin(context);
	while(offset<length){
		size_t chunk=(size_t)MIN(context->step,length-offset);
		result=mmio_read_at(fd,address+offset,buffer,chunk);
		if(result){
			close(fd);return mmio_report_read(context->device,result);
		}
		mmio_dump_row(context,offset,buffer,chunk);
		offset+=chunk;
	}
	mmio_dump_end(context);
	close(fd);
	return 0;
}

static mmio_type mmio_size_type(size_t length){
	switch(length){
	case 1:return MMIO_TYPE_8;
	case 2:return MMIO_TYPE_16;
	case 4:return MMIO_TYPE_32;
	case 8:return MMIO_TYPE_64;
	default:return MMIO_TYPE_INVALID;
	}
}

static int mmio_watch_action(const mmio_context*context,int argc,char**argv){
	struct timespec delay,remaining;
	unsigned char*current,*next,*swap;
	uint64_t address,length,hz=1000;
	mmio_type type;
	int fd,result;
	if(argc<3||argc>4){ktool_error("usage: mmio watch ADDR LEN [HZ]");return 1;}
	if(!mmio_parse_number(argv[1],&address,"address")||
	   !mmio_parse_number(argv[2],&length,"length")||
	   (argc==4&&!mmio_parse_number(argv[3],&hz,"frequency"))||
	   !mmio_check_range(address,length))return 1;
	if(!length){ktool_error("watch length must be greater than zero");return 1;}
	if(!hz||hz>1000000000ULL){
		ktool_error("watch frequency must be between 1 and 1000000000 Hz");return 1;
	}
	if(length>SIZE_MAX){ktool_error("watch range is too large");return 1;}
	current=malloc((size_t)length);
	next=malloc((size_t)length);
	if(!current||!next){
		free(current);free(next);ktool_error("out of memory");return 1;
	}
	if((fd=mmio_open_device(context,false))<0){free(current);free(next);return 1;}
	result=mmio_read_at(fd,address,current,(size_t)length);
	if(result){close(fd);free(current);free(next);
		return mmio_report_read(context->device,result);}
	printf("Watch 0x%llx length 0x%llx with %lluHz\n",
		(unsigned long long)address,(unsigned long long)length,
		(unsigned long long)hz);
	// a watch runs until it is killed: what it says goes out as it says it, into a file or a pipe too
	fflush(stdout);
	delay.tv_sec=0;
	delay.tv_nsec=(int64_t)(1000000000ULL/hz);
	type=mmio_size_type((size_t)length);
	if(address%length)type=MMIO_TYPE_INVALID;
	for(;;){
		remaining=delay;
		while(nanosleep(&remaining,&remaining)<0){
			if(errno==EINTR)continue;
			ktool_perror("nanosleep");
			close(fd);free(current);free(next);return 1;
		}
		result=mmio_read_at(fd,address,next,(size_t)length);
		if(result){close(fd);free(current);free(next);
			return mmio_report_read(context->device,result);}
		if(memcmp(current,next,(size_t)length)){
			if(type!=MMIO_TYPE_INVALID)
				mmio_print_value(mmio_decode_value(next,type),type);
			else mmio_dump_memory(context,next,(size_t)length);
			fflush(stdout);
			swap=current,current=next,next=swap;
		}
	}
}

int mmio_main(int argc,char**argv){
	mmio_context context={
		.device=MMIO_DEVICE,
		.step=8,
		.decode_ascii=true,
		.show_header=true,
	};
	const char*action;
	int option,remaining;
	context.table=isatty(STDOUT_FILENO)?&mmio_unicode_table:&mmio_ascii_table;
	optind=0;
	while((option=getopt_long(argc,argv,"d:fs:hFUADH",mmio_long_options,NULL))>=0)
		switch(option){
		case 'd':context.device=optarg;break;
		case 'f':context.force=true;break;
		case 's':
			if(!mmio_parse_number(optarg,&context.step,"step"))return 1;
			if(!context.step||context.step>256){
				ktool_error("step must be between 1 and 256 bytes");return 1;
			}
			break;
		case 'F':context.table=&mmio_unicode_fat_table;break;
		case 'U':context.table=&mmio_unicode_table;break;
		case 'A':context.table=&mmio_ascii_table;break;
		case 'D':context.decode_ascii=false;break;
		case 'H':context.show_header=false;break;
		case 'h':mmio_usage();return 0;
		default:mmio_usage();return 1;
		}
	remaining=argc-optind;
	if(remaining<1){mmio_usage();return 1;}
	action=argv[optind];
	argv+=optind,argc=remaining;
	if(!strcasecmp(action,"load"))return mmio_load_action(&context,argc,argv);
	if(!strcasecmp(action,"store"))return mmio_store_action(&context,argc,argv);
	if(!strcasecmp(action,"set"))return mmio_mask_action(&context,argc,argv,true);
	if(!strcasecmp(action,"clr"))return mmio_mask_action(&context,argc,argv,false);
	if(!strcasecmp(action,"fill"))return mmio_fill_action(&context,argc,argv,false);
	if(!strcasecmp(action,"zero"))return mmio_fill_action(&context,argc,argv,true);
	if(!strcasecmp(action,"read"))return mmio_copy_action(&context,argc,argv,false);
	if(!strcasecmp(action,"write"))return mmio_copy_action(&context,argc,argv,true);
	if(!strcasecmp(action,"show"))return mmio_show_action(&context,argc,argv);
	if(!strcasecmp(action,"watch"))return mmio_watch_action(&context,argc,argv);
	if(!strcasecmp(action,"help")){
		if(argc!=1){ktool_error("usage: mmio help");return 1;}
		mmio_usage();return 0;
	}
	ktool_error("unknown action '%s'",action);
	return 1;
}
