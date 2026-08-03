/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ktools.h"

#define HD_MAX_DISPLAYS 32
#define HD_MAX_UNITS 64
#define HD_MAX_FORMAT_FILE (64U*1024U)

typedef enum hd_mode{
	HD_CUSTOM,
	HD_BYTE_OCTAL,
	HD_BYTE_HEX,
	HD_BYTE_CHAR,
	HD_CANONICAL,
	HD_WORD_DECIMAL,
	HD_WORD_OCTAL,
	HD_WORD_HEX,
}hd_mode;

typedef enum hd_conversion{
	HD_CONV_NONE,
	HD_CONV_NUMBER,
	HD_CONV_CHAR,
	HD_CONV_PRINT,
	HD_CONV_ASCII_NAME,
	HD_CONV_OFFSET,
}hd_conversion;

typedef struct hd_unit{
	unsigned repeat,bytes;
	hd_conversion conversion;
	bool final_offset;
	char radix;
	char*prefix,*suffix,*format;
}hd_unit;

typedef struct hd_display{
	hd_mode mode;
	size_t block_size,unit_count;
	hd_unit units[HD_MAX_UNITS];
}hd_display;

typedef struct hd_reader{
	int argc,index,fd,status;
	char**argv;
	const char*name;
	bool stdin_only,done;
}hd_reader;

static void usage(void){
	puts("Usage: hexdump [OPTIONS] [FILE...]\n\n"
	     "Display file contents in hexadecimal, decimal, octal, or ASCII.\n\n"
	     "  -b, --one-byte-octal      one-byte octal display\n"
	     "  -X, --one-byte-hex        one-byte hexadecimal display\n"
	     "  -c, --one-byte-char       one-byte character display\n"
	     "  -C, --canonical           canonical hexadecimal and ASCII display\n"
	     "  -d, --two-bytes-decimal   two-byte decimal display\n"
	     "  -o, --two-bytes-octal     two-byte octal display\n"
	     "  -x, --two-bytes-hex       two-byte hexadecimal display\n"
	     "  -e, --format FORMAT       use quoted integer, character, or offset formats\n"
	     "  -f, --format-file FILE    read one format from each line of FILE\n"
	     "  -n, --length LENGTH       interpret only LENGTH input bytes\n"
	     "  -s, --skip OFFSET         skip OFFSET input bytes\n"
	     "  -v, --no-squeezing        show all duplicate lines\n"
	     "  -h, --help                display this help\n"
	     "  -V, --version             display version information\n\n"
	     "LENGTH and OFFSET accept K, M, G, T, P, E, Z, or Y suffixes;\n"
	     "an optional iB or B may follow the suffix.");
}

static const struct option long_options[]={
	{"one-byte-octal",no_argument,NULL,'b'},
	{"one-byte-hex",no_argument,NULL,'X'},
	{"one-byte-char",no_argument,NULL,'c'},
	{"canonical",no_argument,NULL,'C'},
	{"two-bytes-decimal",no_argument,NULL,'d'},
	{"two-bytes-octal",no_argument,NULL,'o'},
	{"two-bytes-hex",no_argument,NULL,'x'},
	{"format",required_argument,NULL,'e'},
	{"format-file",required_argument,NULL,'f'},
	{"length",required_argument,NULL,'n'},
	{"skip",required_argument,NULL,'s'},
	{"no-squeezing",no_argument,NULL,'v'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static void free_unit(hd_unit*unit){
	free(unit->prefix);free(unit->suffix);free(unit->format);
	memset(unit,0,sizeof(*unit));
}

static void free_displays(hd_display*displays,size_t count){
	for(size_t i=0;i<count;i++)
		for(size_t j=0;j<displays[i].unit_count;j++)
			free_unit(&displays[i].units[j]);
}

static bool parse_size(const char*text,uint64_t*value){
	unsigned long long number;
	unsigned power=0;
	char*end;
	if(!text||!*text||*text=='-')return false;
	errno=0,number=strtoull(text,&end,0);
	if(errno||end==text)return false;
	if(*end){
		char unit=(char)toupper((unsigned char)*end++);
		const char*units="KMGTPEZY";
		const char*at=strchr(units,unit);
		if(!at)return false;
		power=(unsigned)(at-units)+1;
		if(*end=='i'){
			end++;
			if(*end!='b'&&*end!='B')return false;
			end++;
		}else if(*end=='b'||*end=='B')end++;
		if(*end)return false;
	}
	while(power--){
		if(number>(~(uint64_t)0)/1024ULL)return false;
		number*=1024ULL;
	}
	*value=(uint64_t)number;
	return true;
}

static char*copy_literal(const char*start,size_t length){
	char*out=malloc(length+1);
	size_t used=0;
	if(!out)return NULL;
	for(size_t i=0;i<length;i++){
		if(start[i]=='%'&&i+1<length&&start[i+1]=='%')i++;
		out[used++]=start[i];
	}
	out[used]=0;
	return out;
}

static bool decode_quoted(const char**at,char**decoded){
	const char*p=*at;
	char*out;
	size_t used=0,capacity;
	if(*p!='"')return false;
	capacity=strlen(++p)+1;
	if(!(out=malloc(capacity)))return false;
	while(*p&&*p!='"'){
		unsigned value;
		if(*p!='\\'){out[used++]=*p++;continue;}
		p++;
		if(!*p){free(out);return false;}
		switch(*p){
			case 'a':out[used++]='\a',p++;break;
			case 'b':out[used++]='\b',p++;break;
			case 'f':out[used++]='\f',p++;break;
			case 'n':out[used++]='\n',p++;break;
			case 'r':out[used++]='\r',p++;break;
			case 't':out[used++]='\t',p++;break;
			case 'v':out[used++]='\v',p++;break;
			case 'x':
				p++,value=0;
				if(!isxdigit((unsigned char)*p)){free(out);return false;}
				for(unsigned n=0;n<2&&isxdigit((unsigned char)*p);n++,p++)
					value=value*16U+(unsigned)(isdigit((unsigned char)*p)?
						*p-'0':tolower((unsigned char)*p)-'a'+10);
				out[used++]=(char)value;
				break;
			default:
				if(*p<'0'||*p>'7'){out[used++]=*p++;break;}
				value=0;
				for(unsigned n=0;n<3&&*p>='0'&&*p<='7';n++,p++)
					value=value*8U+(unsigned)(*p-'0');
				out[used++]=(char)value;
				break;
		}
	}
	if(*p!='"'){free(out);return false;}
	out[used]=0,*decoded=out,*at=p+1;
	return true;
}

static bool parse_conversion(hd_unit*unit,const char*text){
	const char*percent=NULL,*end=NULL,*p;
	for(p=text;*p;p++)if(*p=='%'){
		if(p[1]=='%'){p++;continue;}
		if(percent)return false;
		percent=p;
	}
	if(!percent){
		unit->conversion=HD_CONV_NONE;
		unit->prefix=copy_literal(text,strlen(text));
		return unit->prefix!=NULL;
	}
	p=percent+1;
	while(*p&&strchr("#0-+ ",*p))p++;
	while(isdigit((unsigned char)*p))p++;
	if(*p=='.'){p++;while(isdigit((unsigned char)*p))p++;}
	if(*p=='_'){
		const char*underscore=p;
		p++;
		if(*p=='a'||*p=='A'){
			size_t length;
			unit->conversion=HD_CONV_OFFSET;
			unit->final_offset=*p++=='A';
			if(!strchr("dox",*p))return false;
			unit->radix=*p++;
			length=(size_t)(underscore-percent);
			if(!(unit->format=malloc(length+4)))return false;
			memcpy(unit->format,percent,length);
			unit->format[length++]='l',unit->format[length++]='l';
			unit->format[length++]=unit->radix,unit->format[length]=0;
		}else{
			switch(*p++){
				case 'c':unit->conversion=HD_CONV_CHAR;break;
				case 'p':unit->conversion=HD_CONV_PRINT;break;
				case 'u':unit->conversion=HD_CONV_ASCII_NAME;break;
				default:return false;
			}
		}
	}else{
		if(!strchr("diouxXc",*p))return false;
		unit->conversion=HD_CONV_NUMBER,end=p+1;
		if(!(unit->format=strndup(percent,(size_t)(end-percent))))return false;
		p=end;
	}
	end=p;
	for(;*p;p++)if(*p=='%'){
		if(p[1]=='%'){p++;continue;}
		return false;
	}
	unit->prefix=copy_literal(text,(size_t)(percent-text));
	unit->suffix=copy_literal(end,strlen(end));
	return unit->prefix&&unit->suffix;
}

static bool parse_format(const char*format,hd_display*display){
	const char*p=format;
	size_t total=0;
	display->mode=HD_CUSTOM;
	while(isspace((unsigned char)*p))p++;
	while(*p){
		hd_unit*unit;
		unsigned long long count=1,bytes=0;
		bool number=false,explicit_bytes=false;
		char*end,*decoded=NULL;
		if(display->unit_count>=HD_MAX_UNITS)return false;
		if(isdigit((unsigned char)*p)){
			errno=0,count=strtoull(p,&end,10);
			if(errno||end==p||!count||count>4096)return false;
			p=end,number=true;
			if(*p=='/'){
				p++,errno=0,bytes=strtoull(p,&end,10);
				if(errno||end==p||!bytes||bytes>8)return false;
				p=end,explicit_bytes=true;
			}
			while(isspace((unsigned char)*p))p++;
		}
		if(!decode_quoted(&p,&decoded))return false;
		unit=&display->units[display->unit_count];
		unit->repeat=(unsigned)count;
		if(!parse_conversion(unit,decoded)){free(decoded);free_unit(unit);return false;}
		free(decoded);
		if(unit->conversion==HD_CONV_NONE||unit->conversion==HD_CONV_OFFSET){
			if(number||explicit_bytes){free_unit(unit);return false;}
			unit->repeat=1,unit->bytes=0;
		}else{
			unit->bytes=explicit_bytes?(unsigned)bytes:1;
			if(unit->conversion!=HD_CONV_NUMBER&&unit->bytes!=1){
				free_unit(unit);return false;
			}
			if(unit->conversion==HD_CONV_NUMBER&&unit->bytes>4){
				free_unit(unit);return false;
			}
			if(unit->repeat>4096/unit->bytes||
			   total>4096-(size_t)unit->repeat*unit->bytes){
				free_unit(unit);return false;
			}
			total+=(size_t)unit->repeat*unit->bytes;
		}
		display->unit_count++;
		while(isspace((unsigned char)*p))p++;
	}
	if(!display->unit_count)return false;
	display->block_size=total;
	return true;
}

static bool add_custom(
	hd_display*displays,size_t*count,const char*format,const char*source
){
	hd_display*display;
	if(*count>=HD_MAX_DISPLAYS){ktool_error("too many display formats");return false;}
	display=&displays[*count];
	if(!parse_format(format,display)){
		for(size_t i=0;i<display->unit_count;i++)free_unit(&display->units[i]);
		memset(display,0,sizeof(*display));
		ktool_error("%s: invalid format",source);
		return false;
	}
	(*count)++;
	return true;
}

static bool add_builtin(hd_display*displays,size_t*count,hd_mode mode){
	if(*count>=HD_MAX_DISPLAYS){ktool_error("too many display formats");return false;}
	displays[*count].mode=mode,displays[*count].block_size=16;
	(*count)++;
	return true;
}

static char*read_format_file(const char*path){
	char*data=NULL;
	size_t used=0,capacity=1024;
	int fd=open(path,O_RDONLY);
	if(fd<0){ktool_perror(path);return NULL;}
	if(!(data=malloc(capacity+1))){close(fd);ktool_perror(path);return NULL;}
	for(;;){
		ssize_t got;
		if(used==capacity){
			char*larger;
			if(capacity>=HD_MAX_FORMAT_FILE){
				ktool_error("%s: format file is too large",path);
				free(data),close(fd);return NULL;
			}
			capacity*=2;
			if(capacity>HD_MAX_FORMAT_FILE)capacity=HD_MAX_FORMAT_FILE;
			if(!(larger=realloc(data,capacity+1))){
				free(data),close(fd);ktool_perror(path);return NULL;
			}
			data=larger;
		}
		got=read(fd,data+used,capacity-used);
		if(got<0&&errno==EINTR)continue;
		if(got<0){ktool_perror(path);free(data),close(fd);return NULL;}
		if(!got)break;
		used+=(size_t)got;
	}
	close(fd),data[used]=0;
	return data;
}

static bool add_format_file(
	hd_display*displays,size_t*count,const char*path
){
	char*data=read_format_file(path),*line,*next;
	bool any=false,ok=true;
	if(!data)return false;
	for(line=data;line;line=next){
		char*end;
		next=strchr(line,'\n');
		if(next)*next++=0;
		while(isspace((unsigned char)*line))line++;
		end=line+strlen(line);
		while(end>line&&isspace((unsigned char)end[-1]))*--end=0;
		if(!*line)continue;
		any=true;
		if(!add_custom(displays,count,line,path)){ok=false;break;}
	}
	if(!any&&ok)ktool_error("%s: no formats",path),ok=false;
	free(data);
	return ok;
}

static void reader_init(hd_reader*reader,int argc,char**argv){
	memset(reader,0,sizeof(*reader));
	reader->argc=argc,reader->argv=argv,reader->fd=-1;
	reader->stdin_only=argc==0;
}

static bool reader_open_next(hd_reader*reader){
	while(!reader->done&&reader->fd<0){
		if(reader->stdin_only){
			reader->fd=STDIN_FILENO,reader->name="standard input";
			reader->done=true;
			return true;
		}
		if(reader->index>=reader->argc){reader->done=true;break;}
		reader->name=reader->argv[reader->index++];
		if(!strcmp(reader->name,"-"))reader->fd=STDIN_FILENO;
		else reader->fd=open(reader->name,O_RDONLY);
		if(reader->fd>=0)return true;
		ktool_perror(reader->name),reader->status=1;
	}
	return reader->fd>=0;
}

static void reader_advance(hd_reader*reader){
	if(reader->fd>=0&&reader->fd!=STDIN_FILENO)close(reader->fd);
	reader->fd=-1;
}

static size_t reader_read(hd_reader*reader,void*buffer,size_t length){
	char*out=buffer;
	size_t used=0;
	while(used<length&&reader_open_next(reader)){
		ssize_t got=read(reader->fd,out+used,length-used);
		if(got<0&&errno==EINTR)continue;
		if(got<0){
			ktool_perror(reader->name),reader->status=1,reader_advance(reader);
			continue;
		}
		if(!got){reader_advance(reader);continue;}
		used+=(size_t)got;
	}
	return used;
}

static uint64_t reader_skip(hd_reader*reader,uint64_t amount){
	uint8_t buffer[1024];
	uint64_t skipped=0;
	while(skipped<amount){
		struct stat state;
		uint64_t left=amount-skipped,step=left;
		off_t position;
		bool stat_ok;
		size_t want,got;
		if(!reader_open_next(reader))break;
		if(step>((~(uint64_t)0)>>1))step=(~(uint64_t)0)>>1;
		position=lseek(reader->fd,0,SEEK_CUR);
		stat_ok=fstat(reader->fd,&state)==0;
		if(position>=0&&stat_ok&&S_ISREG(state.st_mode)&&state.st_size>0){
			uint64_t available=state.st_size>position?
				(uint64_t)(state.st_size-position):0;
			if(!available){reader_advance(reader);continue;}
			if(step>available)step=available;
			if(lseek(reader->fd,(off_t)step,SEEK_CUR)>=0){
				skipped+=step;continue;
			}
		}else if(position>=0&&stat_ok&&!S_ISREG(state.st_mode)&&
		         lseek(reader->fd,(off_t)step,SEEK_CUR)>=0){
			skipped+=step;continue;
		}
		want=sizeof(buffer);
		if(left<want)want=(size_t)left;
		if(!(got=reader_read(reader,buffer,want)))break;
		skipped+=got;
	}
	return skipped;
}

static void print_character(uint8_t value){
	const char*escape=NULL;
	switch(value){
		case 0:escape="\\0";break;
		case '\a':escape="\\a";break;
		case '\b':escape="\\b";break;
		case '\t':escape="\\t";break;
		case '\n':escape="\\n";break;
		case '\v':escape="\\v";break;
		case '\f':escape="\\f";break;
		case '\r':escape="\\r";break;
	}
	if(escape)printf("%3s",escape);
	else if(isprint(value))printf("%3c",value);
	else printf("%03o",value);
}

static void print_builtin(
	hd_mode mode,const uint8_t*data,size_t length,uint64_t offset
){
	if(mode==HD_CANONICAL){
		printf("%08llx  ",(unsigned long long)offset);
		for(size_t i=0;i<16;i++){
			if(i<length)printf("%02x ",data[i]);else put("   ");
			if(i==7)putchar(' ');
		}
		put(" |");
		for(size_t i=0;i<length;i++)
			putchar(isprint(data[i])?(char)data[i]:'.');
		puts("|");
		return;
	}
	printf("%07llx",(unsigned long long)offset);
	if(mode==HD_BYTE_OCTAL||mode==HD_BYTE_HEX||mode==HD_BYTE_CHAR){
		for(size_t i=0;i<length;i++){
			if(mode==HD_BYTE_OCTAL)printf(" %03o",data[i]);
			else if(mode==HD_BYTE_HEX)printf("  %02x",data[i]);
			else putchar(' '),print_character(data[i]);
		}
	}else for(size_t i=0;i<length;i+=2){
		uint16_t value;
		value=data[i];
		if(i+1<length)value|=(uint16_t)data[i+1]<<8;
		if(mode==HD_WORD_DECIMAL)printf("   %05u",value);
		else if(mode==HD_WORD_OCTAL)printf("  %06o",value);
		else printf("    %04x",value);
	}
	putchar('\n');
}

static uint32_t load_number(const uint8_t*data,size_t available,unsigned bytes){
	uint32_t value=0;
	for(unsigned i=0;i<bytes&&i<available;i++)value|=(uint32_t)data[i]<<(i*8);
	return value;
}

static int32_t signed_number(uint32_t value,unsigned bytes){
	if(bytes<4&&(value&(1U<<(bytes*8-1))))
		value|=~((1U<<(bytes*8))-1U);
	return (int32_t)value;
}

static void print_ascii_name(uint8_t value){
	static const char*names[]={
		"nul","soh","stx","etx","eot","enq","ack","bel",
		"bs","ht","lf","vt","ff","cr","so","si",
		"dle","dc1","dc2","dc3","dc4","nak","syn","etb",
		"can","em","sub","esc","fs","gs","rs","us",
	};
	if(value<ARRAY_SIZE(names))put(names[value]);
	else if(value==0x7f)put("del");
	else if(isprint(value))putchar((char)value);
	else printf("%02x",value);
}

static void print_offset(const hd_unit*unit,uint64_t offset){
	printf(unit->format,(unsigned long long)offset);
}

static void blank_conversion(const hd_unit*unit,uint32_t value){
	char output[128];
	int length;
	if(unit->conversion==HD_CONV_NUMBER){
		char conversion=unit->format[strlen(unit->format)-1];
		if(conversion=='d'||conversion=='i')
			length=(int)snprintf(output,sizeof(output),unit->format,
				signed_number(value,unit->bytes));
		else if(conversion=='c')
			length=(int)snprintf(output,sizeof(output),unit->format,(int)value);
		else length=(int)snprintf(output,sizeof(output),unit->format,(unsigned)value);
	}else if(unit->conversion==HD_CONV_ASCII_NAME)length=3;
	else if(unit->conversion==HD_CONV_CHAR)length=3;
	else length=1;
	if(length<0)return;
	while(length--)putchar(' ');
}

static void print_custom(
	const hd_display*display,const uint8_t*data,size_t length,uint64_t offset
){
	size_t cursor=0;
	for(size_t i=0;i<display->unit_count;i++){
		const hd_unit*unit=&display->units[i];
		if(unit->final_offset)continue;
		for(unsigned repeat=0;repeat<unit->repeat;repeat++){
			uint32_t value=0;
			if(unit->prefix)put(unit->prefix);
			if(unit->conversion==HD_CONV_NONE){
				if(unit->suffix)put(unit->suffix);
				continue;
			}
			if(unit->conversion==HD_CONV_OFFSET){
				print_offset(unit,offset+cursor);
				if(unit->suffix)put(unit->suffix);
				continue;
			}
			if(cursor<length){
				value=load_number(data+cursor,length-cursor,unit->bytes);
				switch(unit->conversion){
					case HD_CONV_NUMBER:{
						char conversion=unit->format[strlen(unit->format)-1];
						if(conversion=='d'||conversion=='i')
							printf(unit->format,signed_number(value,unit->bytes));
						else if(conversion=='c')printf(unit->format,(int)value);
						else printf(unit->format,(unsigned)value);
						break;
					}
					case HD_CONV_CHAR:print_character((uint8_t)value);break;
					case HD_CONV_PRINT:
						putchar(isprint((uint8_t)value)?(char)value:'.');break;
					case HD_CONV_ASCII_NAME:print_ascii_name((uint8_t)value);break;
					default:break;
				}
			}else blank_conversion(unit,value);
			if(unit->suffix)put(unit->suffix);
			cursor+=unit->bytes;
		}
	}
}

static void print_final_formats(
	const hd_display*displays,size_t count,uint64_t offset
){
	int builtin_width=0;
	for(size_t i=0;i<count;i++){
		const hd_display*display=&displays[i];
		if(display->mode!=HD_CUSTOM){
			builtin_width=display->mode==HD_CANONICAL?8:7;
			continue;
		}
		for(size_t j=0;j<display->unit_count;j++){
			const hd_unit*unit=&display->units[j];
			if(!unit->final_offset)continue;
			if(unit->prefix)put(unit->prefix);
			print_offset(unit,offset);
			if(unit->suffix)put(unit->suffix);
		}
	}
	if(builtin_width==8)printf("%08llx\n",(unsigned long long)offset);
	else if(builtin_width==7)printf("%07llx\n",(unsigned long long)offset);
}

int hexdump_main(int argc,char**argv){
	hd_display*displays=NULL;
	hd_reader reader;
	uint8_t*current=NULL,*previous=NULL;
	uint64_t skip=0,limit=0,offset,remaining=0;
	size_t display_count=0,block_size=0,previous_length=0;
	bool limit_set=false,no_squeezing=false,squeezing=false,ok=true,processed=false;
	int option,result=1;
	if(!(displays=calloc(HD_MAX_DISPLAYS,sizeof(*displays)))){
		ktool_perror("display formats");return 1;
	}
	optind=0;
	while((option=getopt_long(argc,argv,"bXcCdoe:f:n:s:xvhV",long_options,NULL))>=0){
		switch(option){
			case 'b':ok=add_builtin(displays,&display_count,HD_BYTE_OCTAL);break;
			case 'X':ok=add_builtin(displays,&display_count,HD_BYTE_HEX);break;
			case 'c':ok=add_builtin(displays,&display_count,HD_BYTE_CHAR);break;
			case 'C':ok=add_builtin(displays,&display_count,HD_CANONICAL);break;
			case 'd':ok=add_builtin(displays,&display_count,HD_WORD_DECIMAL);break;
			case 'o':ok=add_builtin(displays,&display_count,HD_WORD_OCTAL);break;
			case 'x':ok=add_builtin(displays,&display_count,HD_WORD_HEX);break;
			case 'e':ok=add_custom(displays,&display_count,optarg,optarg);break;
			case 'f':ok=add_format_file(displays,&display_count,optarg);break;
			case 'n':
				if(!(ok=parse_size(optarg,&limit)))
					ktool_error("invalid length '%s'",optarg);
				else limit_set=true;
				break;
			case 's':
				if(!(ok=parse_size(optarg,&skip)))
					ktool_error("invalid offset '%s'",optarg);
				break;
			case 'v':no_squeezing=true;break;
			case 'h':usage();result=0;goto out;
			case 'V':puts("hexdump (ktools) 1.0");result=0;goto out;
			default:usage();goto out;
		}
		if(!ok)goto out;
	}
	if(!display_count&&!add_builtin(displays,&display_count,HD_WORD_HEX))goto out;
	for(size_t i=0;i<display_count;i++)
		if(displays[i].block_size>block_size)block_size=displays[i].block_size;
	if(!block_size){result=0;goto out;}
	if(!(current=malloc(block_size))||!(previous=malloc(block_size))){
		ktool_perror("display buffer");goto out;
	}
	reader_init(&reader,argc-optind,argv+optind);
	offset=reader_skip(&reader,skip);
	processed=offset!=0;
	remaining=limit;
	for(;;){
		size_t want=block_size,length;
		if(limit_set&&remaining<want)want=(size_t)remaining;
		if(!want)break;
		length=reader_read(&reader,current,want);
		if(!length)break;
		processed=true;
		if(limit_set)remaining-=length;
		if(!no_squeezing&&length==block_size&&previous_length==block_size&&
		   !memcmp(current,previous,block_size)){
			if(!squeezing)puts("*"),squeezing=true;
		}else{
			for(size_t i=0;i<display_count;i++){
				if(displays[i].mode==HD_CUSTOM)
					print_custom(&displays[i],current,length,offset);
				else print_builtin(displays[i].mode,current,length,offset);
			}
			squeezing=false;
		}
		memcpy(previous,current,length),previous_length=length;
		offset+=length;
	}
	if(processed)print_final_formats(displays,display_count,offset);
	result=reader.status;
	reader_advance(&reader);
	out:
	free(current),free(previous),free_displays(displays,display_count),free(displays);
	return result;
}
