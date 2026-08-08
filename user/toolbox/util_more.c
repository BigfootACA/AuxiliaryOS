/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

#define BIT_WORDS 128

typedef struct util_buffer{
	char*data;
	size_t length,capacity;
}util_buffer;

static int util_read_fd(int fd,util_buffer*buffer){
	for(;;){
		ssize_t got;
		if(buffer->capacity-buffer->length<2048){
			size_t capacity=buffer->capacity?buffer->capacity*2:4096;
			char*data=realloc(buffer->data,capacity+1);
			if(!data)return -1;
			buffer->data=data,buffer->capacity=capacity;
		}
		got=read(fd,buffer->data+buffer->length,buffer->capacity-buffer->length);
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got){buffer->data[buffer->length]=0;return 0;}
		buffer->length+=(size_t)got;
	}
}

typedef enum bits_mode{BITS_MASK,BITS_GROUPED,BITS_BINARY,BITS_LIST}bits_mode;

static bool bits_set_range(uint64_t words[BIT_WORDS],unsigned first,unsigned last,unsigned width){
	if(first>last||last>=width)return false;
	for(unsigned bit=first;bit<=last;bit++)words[bit/64]|=UINT64_C(1)<<(bit%64);
	return true;
}

static bool bits_parse(const char*text,uint64_t words[BIT_WORDS],unsigned width){
	if(!text||!*text)return false;
	if(!strncasecmp(text,"0x",2)){
		const char*at=text+strlen(text);
		unsigned bit=0;
		while(at>text+2){
			unsigned digit;
			char value=*--at;
			if(value>='0'&&value<='9')digit=(unsigned)(value-'0');
			else if(value>='a'&&value<='f')digit=(unsigned)(value-'a'+10);
			else if(value>='A'&&value<='F')digit=(unsigned)(value-'A'+10);
			else if(value==',')continue;
			else return false;
			for(unsigned n=0;n<4;n++,bit++)if(digit&(1U<<n)){
				if(bit>=width)return false;
				words[bit/64]|=UINT64_C(1)<<(bit%64);
			}
		}
		return true;
	}
	{
		char*copy=strdup(text),*save=NULL,*item;
		bool valid=true;
		if(!copy)return false;
		for(item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
			char*dash=strchr(item,'-'),*end;
			unsigned long first=strtoul(item,&end,10),last=first;
			if(end==item){valid=false;break;}
			if(dash){
				if(end!=dash){valid=false;break;}
				last=strtoul(dash+1,&end,10);
			}
			if(*end||!bits_set_range(words,(unsigned)first,(unsigned)last,width)){
				valid=false;break;
			}
		}
		free(copy);return valid;
	}
}

static int bits_print(const uint64_t words[BIT_WORDS],unsigned width,bits_mode mode){
	int highest=-1;
	for(int bit=(int)width-1;bit>=0;bit--)if(words[bit/64]&(UINT64_C(1)<<(bit%64))){highest=bit;break;}
	if(mode==BITS_LIST){
		bool first=true;
		for(unsigned bit=0;bit<width;){
			unsigned end;
			if(!(words[bit/64]&(UINT64_C(1)<<(bit%64)))){bit++;continue;}
			end=bit;
			while(end+1<width&&(words[(end+1)/64]&(UINT64_C(1)<<((end+1)%64))))end++;
			if(printf(first?"%u":",%u",bit)<0)return -1;
			if(end>bit&&printf("-%u",end)<0)return -1;
			first=false,bit=end+1;
		}
		return putchar('\n')<0?-1:0;
	}
	if(mode==BITS_BINARY){
		if(full_write(1,"0b",2)<0)return -1;
		if(highest<0)highest=0;
		for(int bit=highest;bit>=0;bit--){
			char c=words[bit/64]&(UINT64_C(1)<<(bit%64))?'1':'0';
			if(full_write(1,&c,1)<0)return -1;
		}
		return full_write(1,"\n",1)<0?-1:0;
	}
	if(full_write(1,"0x",2)<0)return -1;
	if(mode==BITS_GROUPED){
		unsigned groups=highest<0?1:(unsigned)highest/32+1;
		for(unsigned group=groups;group>0;group--){
			uint32_t value=(uint32_t)(words[(group-1)/2]>>(((group-1)%2)*32));
			if(printf(group==groups?"%x":",%08x",value)<0)return -1;
		}
	}else{
		unsigned digits=highest<0?1:(unsigned)highest/4+1;
		for(unsigned digit=digits;digit>0;digit--){
			unsigned bit=(digit-1)*4;
			unsigned value=(unsigned)(words[bit/64]>>(bit%64))&15;
			char c=(char)(value<10?'0'+value:'a'+value-10);
			if(full_write(1,&c,1)<0)return -1;
		}
	}
	return full_write(1,"\n",1)<0?-1:0;
}

int bits_main(int argc,char**argv){
	static const struct option long_options[]={
		{"binary",no_argument,NULL,'b'},
		{"grouped-mask",no_argument,NULL,'g'},
		{"help",no_argument,NULL,'h'},
		{"list",no_argument,NULL,'l'},
		{"mask",no_argument,NULL,'m'},
		{"width",required_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	bits_mode mode=BITS_MASK;
	unsigned width=8192;
	uint64_t words[BIT_WORDS]={0};
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"bghlmw:",long_options,NULL))!=-1)switch(option){
		case 'b':mode=BITS_BINARY;break;
		case 'g':mode=BITS_GROUPED;break;
		case 'h':return toolbox_print_help("bits")<0?1:0;
		case 'l':mode=BITS_LIST;break;
		case 'm':mode=BITS_MASK;break;
		case 'w':width=(unsigned)strtoul(optarg,NULL,10);if(!width||width>8192)return 1;break;
		default:return 1;
	}
	if(optind==argc){
		util_buffer input={0};
		char*save=NULL,*line;
		if(util_read_fd(STDIN_FILENO,&input)<0){perror_msg(NULL);return 1;}
		for(line=strtok_r(input.data,"\r\n",&save);line;line=strtok_r(NULL,"\r\n",&save)){
			memset(words,0,sizeof(words));
			if(!bits_parse(line,words,width)){error_msg("invalid bit mask '%s'",line);status=1;continue;}
			if(bits_print(words,width,mode)<0){perror_msg(NULL);free(input.data);return 1;}
		}
		free(input.data);
		return status;
	}
	for(;optind<argc;optind++){
		memset(words,0,sizeof(words));
		if(!bits_parse(argv[optind],words,width)){error_msg("invalid bit mask '%s'",argv[optind]);status=1;continue;}
		if(bits_print(words,width,mode)<0){perror_msg(NULL);return 1;}
	}
	return status;
}

static bool leap_year(int year){return year%4==0&&(year%100!=0||year%400==0);}

static unsigned month_days(int year,unsigned month){
	static const unsigned days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	return days[month-1]+(month==2&&leap_year(year));
}

static unsigned weekday(int year,unsigned month,unsigned day){
	if(month<3)year--,month+=12;
	return (day+13*(month+1)/5+(unsigned)year+(unsigned)year/4-
	   (unsigned)year/100+(unsigned)year/400+6)%7;
}

static unsigned year_day(int year,unsigned month,unsigned day){
	unsigned value=day;
	for(unsigned at=1;at<month;at++)value+=month_days(year,at);
	return value;
}

static int print_month(int year,unsigned month,bool monday,bool julian){
	static const char*names[]={"January","February","March","April","May","June",
		"July","August","September","October","November","December"};
	unsigned first=weekday(year,month,1),days=month_days(year,month),column;
	if(monday)first=(first+6)%7;
	if(printf("     %s %d\n",names[month-1],year)<0)return -1;
	if(puts(monday?"Mo Tu We Th Fr Sa Su":"Su Mo Tu We Th Fr Sa")==EOF)return -1;
	column=first;
	for(unsigned blank=0;blank<first;blank++)if(printf(julian?"    ":"   ")<0)return -1;
	for(unsigned day=1;day<=days;day++){
		if(printf(julian?"%3u":"%2u",julian?year_day(year,month,day):day)<0)return -1;
		if(++column==7){if(putchar('\n')<0)return -1;column=0;}
		else if(putchar(' ')<0)return -1;
	}
	if(column&&putchar('\n')<0)return -1;
	return 0;
}

static int parse_month_name(const char*text){
	static const char*names[]={"jan","feb","mar","apr","may","jun","jul","aug","sep","oct","nov","dec"};
	for(unsigned i=0;i<12;i++)if(!strncasecmp(text,names[i],3))return (int)i+1;
	return 0;
}

int cal_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"julian",no_argument,NULL,'j'},
		{"monday",no_argument,NULL,'m'},
		{"months",required_argument,NULL,'n'},
		{"one",no_argument,NULL,'1'},
		{"sunday",no_argument,NULL,'s'},
		{"three",no_argument,NULL,'3'},
		{"year",no_argument,NULL,'y'},
		{"twelve",no_argument,NULL,'Y'},
		{NULL,0,NULL,0},
	};
	struct tm now={0};
	time_t timestamp=time(NULL);
	bool monday=false,julian=false,whole_year=false;
	unsigned months=1,month;
	int year,option;
	if(gmtime_r(&timestamp,&now)==NULL){now.tm_year=126;now.tm_mon=0;}
	year=now.tm_year+1900,month=(unsigned)now.tm_mon+1;
	optind=0;
	while((option=getopt_long(argc,argv,"13hjmn:sYy",long_options,NULL))!=-1)switch(option){
		case '1':months=1;break;
		case '3':months=3;if(month==1)month=12,year--;else month--;break;
		case 'h':return toolbox_print_help("cal")<0?1:0;
		case 'j':julian=true;break;
		case 'm':monday=true;break;
		case 'n':months=(unsigned)strtoul(optarg,NULL,10);if(!months)return 1;break;
		case 's':monday=false;break;
		case 'Y':months=12;break;
		case 'y':whole_year=true;months=12;month=1;break;
		default:return 1;
	}
	if(argc-optind==1){
		int named=parse_month_name(argv[optind]);
		long value=strtol(argv[optind],NULL,10);
		if(named)month=(unsigned)named;
		else if(value>=1&&value<=9999)year=(int)value,month=1,months=12;
		else{error_msg("illegal year value: '%s'",argv[optind]);return 1;}
	}else if(argc-optind==2){
		int named=parse_month_name(argv[optind]);
		month=named?(unsigned)named:(unsigned)strtoul(argv[optind],NULL,10);
		year=(int)strtol(argv[optind+1],NULL,10);
		if(month<1||month>12||year<1||year>9999){error_msg("illegal month or year");return 1;}
	}else if(argc-optind>2){error_msg("too many arguments");return 1;}
	if(whole_year)month=1;
	for(unsigned at=0;at<months;at++){
		if(at&&putchar('\n')<0)return 1;
		if(print_month(year,month,monday,julian)<0){perror_msg(NULL);return 1;}
		if(++month>12)month=1,year++;
	}
	return 0;
}

int colrm_main(int argc,char**argv){
	static const struct option long_options[]={{"help",no_argument,NULL,'h'},{NULL,0,NULL,0}};
	unsigned first=0,last=UINT_MAX,column=1;
	unsigned char input[2048];
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"h",long_options,NULL))!=-1)
		if(option=='h')return toolbox_print_help("colrm")<0?1:0;else return 1;
	if(optind<argc)first=(unsigned)strtoul(argv[optind++],NULL,10);
	if(optind<argc)last=(unsigned)strtoul(argv[optind++],NULL,10);
	if(optind<argc||(!first&&argc>1)||last<first){error_msg("invalid column range");return 1;}
	for(;;){
		ssize_t got=read(STDIN_FILENO,input,sizeof(input));
		if(got<0&&errno==EINTR)continue;
		if(got<0){perror_msg(NULL);return 1;}
		if(!got)return 0;
		for(ssize_t at=0;at<got;at++){
			unsigned char c=input[at];
			unsigned next=column;
			if(c=='\n'||c=='\r')next=1;
			else if(c=='\t')next=(column+7)&~7U;
			else if(c=='\b')next=column>1?column-1:1;
			else next=column+1;
			if((!first||column<first||column>last)&&full_write(STDOUT_FILENO,&c,1)<0){
				perror_msg(NULL);return 1;
			}
			column=next;
		}
	}
}

typedef struct string_list{char**items;size_t count,capacity;}string_list;

static int string_list_add(string_list*list,const char*text,size_t length){
	char*copy;
	if(list->count==list->capacity){
		size_t capacity=list->capacity?list->capacity*2:32;
		char**items=realloc(list->items,capacity*sizeof(*items));
		if(!items)return -1;
		list->items=items,list->capacity=capacity;
	}
	if(!(copy=malloc(length+1)))return -1;
	memcpy(copy,text,length),copy[length]=0,list->items[list->count++]=copy;
	return 0;
}

static void string_list_free(string_list*list){
	for(size_t i=0;i<list->count;i++)free(list->items[i]);
	free(list->items);
}

static int collect_lines(int fd,string_list*list){
	util_buffer input={0};
	const char*start;
	if(util_read_fd(fd,&input)<0)return -1;
	start=input.data;
	for(size_t at=0;at<=input.length;at++)if(at==input.length||input.data[at]=='\n'){
		const char*end=input.data+at;
		if(end>start&&end[-1]=='\r')end--;
		if(at<input.length||end>start)
			if(string_list_add(list,start,(size_t)(end-start))<0){free(input.data);return -1;}
		start=input.data+at+1;
	}
	free(input.data);
	if(fd!=STDIN_FILENO&&close(fd)<0)return -1;
	return 0;
}

int column_main(int argc,char**argv){
	static const struct option long_options[]={
		{"fillrows",no_argument,NULL,'x'},
		{"help",no_argument,NULL,'h'},
		{"keep-empty-lines",no_argument,NULL,'L'},
		{"output-separator",required_argument,NULL,'o'},
		{"output-width",required_argument,NULL,'c'},
		{"separator",required_argument,NULL,'s'},
		{"table",no_argument,NULL,'t'},
		{NULL,0,NULL,0},
	};
	string_list lines={0};
	bool table=false,fillrows=false,keep_empty=false;
	const char*separator=NULL,*output="  ";
	unsigned width=80;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"c:hLo:s:tx",long_options,NULL))!=-1)switch(option){
		case 'c':width=(unsigned)strtoul(optarg,NULL,10);if(!width)return 1;break;
		case 'h':return toolbox_print_help("column")<0?1:0;
		case 'L':keep_empty=true;break;
		case 'o':output=optarg;break;
		case 's':separator=optarg;break;
		case 't':table=true;break;
		case 'x':fillrows=true;break;
		default:return 1;
	}
	if(optind==argc){if(collect_lines(STDIN_FILENO,&lines)<0){perror_msg(NULL);return 1;}}
	else for(;optind<argc;optind++){
		int fd=!strcmp(argv[optind],"-")?STDIN_FILENO:open(argv[optind],O_RDONLY);
		if(fd<0){perror_msg(argv[optind]);status=1;continue;}
		if(collect_lines(fd,&lines)<0){perror_msg(argv[optind]);status=1;}
	}
	if(table){
		size_t columns=0,*widths=NULL;
		for(size_t i=0;i<lines.count;i++){
			char*copy=strdup(lines.items[i]),*save=NULL,*field;
			size_t column=0;
			if(!copy)goto fail;
			for(field=strtok_r(copy,separator?:" \t",&save);field;field=strtok_r(NULL,separator?:" \t",&save)){
				if(column>=columns){
					size_t*next=realloc(widths,(column+1)*sizeof(*next));
					if(!next){free(copy);goto fail;}
					widths=next,widths[column]=0,columns=column+1;
				}
				widths[column]=MAX(widths[column],strlen(field));column++;
			}
			free(copy);
		}
		for(size_t i=0;i<lines.count;i++){
			char*copy=strdup(lines.items[i]),*save=NULL,*field;
			size_t column=0;
			if(!copy)goto fail;
			for(field=strtok_r(copy,separator?:" \t",&save);field;field=strtok_r(NULL,separator?:" \t",&save)){
				if(column&&full_write(STDOUT_FILENO,output,strlen(output))<0){free(copy);goto fail;}
				if(full_write(STDOUT_FILENO,field,strlen(field))<0){free(copy);goto fail;}
				if(column+1<columns)for(size_t pad=strlen(field);pad<widths[column];pad++)if(putchar(' ')==EOF){free(copy);goto fail;}
				column++;
			}
			if((column||keep_empty)&&putchar('\n')==EOF){free(copy);goto fail;}
			free(copy);
		}
		free(widths);
	}else{
		size_t maximum=0;
		for(size_t i=0;i<lines.count;i++)maximum=MAX(maximum,strlen(lines.items[i]));
		{
			size_t cell=maximum+2,columns=MAX((size_t)1,width/cell),rows=(lines.count+columns-1)/columns;
			for(size_t row=0;row<rows;row++){
				for(size_t column=0;column<columns;column++){
					size_t index=fillrows?row*columns+column:column*rows+row;
					if(index>=lines.count)continue;
					if(full_write(STDOUT_FILENO,lines.items[index],strlen(lines.items[index]))<0)goto fail;
					if(column+1<columns)for(size_t pad=strlen(lines.items[index]);pad<cell;pad++)if(putchar(' ')==EOF)goto fail;
				}
				if(putchar('\n')==EOF)goto fail;
			}
		}
	}
	string_list_free(&lines);return status;
	fail:perror_msg(NULL);string_list_free(&lines);return 1;
}

static int quote_argument(const char*argument,bool quoted){
	if(!quoted)return printf(" %s",argument)<0?-1:0;
	if(full_write(1," '",2)<0)return -1;
	for(const char*at=argument;*at;at++){
		if(*at=='\''){if(full_write(1,"'\\''",4)<0)return -1;}
		else if(full_write(1,at,1)<0)return -1;
	}
	return full_write(1,"'",1)<0?-1:0;
}

typedef struct getopt_specs{
	struct option*items;
	char**names;
	size_t count;
}getopt_specs;

static void getopt_specs_free(getopt_specs*specs){
	for(size_t i=0;i<specs->count;i++)free(specs->names[i]);
	free(specs->names),free(specs->items);
}

static int getopt_specs_parse(const char*text,getopt_specs*specs){
	char*copy=strdup(text),*save=NULL,*item;
	if(!copy)return -1;
	for(item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
		size_t length=strlen(item);
		int has_arg=no_argument;
		struct option*items;
		char**names;
		if(length&&item[length-1]==':'){has_arg=required_argument;item[--length]=0;
			if(length&&item[length-1]==':')has_arg=optional_argument,item[--length]=0;}
		if(!length){free(copy);return -1;}
		items=realloc(specs->items,(specs->count+2)*sizeof(*items));
		names=realloc(specs->names,(specs->count+1)*sizeof(*names));
		if(!items||!names){free(items),free(names),free(copy);return -1;}
		specs->items=items,specs->names=names;
		if(!(specs->names[specs->count]=strdup(item))){free(copy);return -1;}
		specs->items[specs->count]=(struct option){specs->names[specs->count],has_arg,NULL,256+(int)specs->count};
		specs->count++;
		specs->items[specs->count]=(struct option){0};
	}
	free(copy);return 0;
}

int getopt_main(int argc,char**argv){
	static const struct option own_options[]={
		{"alternative",no_argument,NULL,'a'},
		{"help",no_argument,NULL,'h'},
		{"longoptions",required_argument,NULL,'l'},
		{"name",required_argument,NULL,'n'},
		{"options",required_argument,NULL,'o'},
		{"quiet",no_argument,NULL,'q'},
		{"quiet-output",no_argument,NULL,'Q'},
		{"shell",required_argument,NULL,'s'},
		{"test",no_argument,NULL,'T'},
		{"unquoted",no_argument,NULL,'u'},
		{NULL,0,NULL,0},
	};
	getopt_specs specs={0};
	const char*short_options=NULL,*name="getopt";
	char**target_argv;
	bool alternative=false,quiet=false,quiet_output=false,quoted=true;
	int option,long_index,target_argc,result=0;
	optind=0;
	while((option=getopt_long(argc,argv,"+ahl:n:o:qQs:Tu",own_options,NULL))!=-1)switch(option){
		case 'a':alternative=true;break;
		case 'h':return toolbox_print_help("getopt")<0?1:0;
		case 'l':if(getopt_specs_parse(optarg,&specs)<0){perror_msg(NULL);goto fail;}break;
		case 'n':name=optarg;break;
		case 'o':short_options=optarg;break;
		case 'q':quiet=true;break;
		case 'Q':quiet_output=true;break;
		case 's':
			if(strcmp(optarg,"sh")&&strcmp(optarg,"bash")){error_msg("unknown shell '%s'",optarg);goto fail;}
			break;
		case 'T':getopt_specs_free(&specs);return 4;
		case 'u':quoted=false;break;
		default:goto fail;
	}
	if(!short_options){
		if(optind>=argc){error_msg("missing optstring argument");goto fail;}
		short_options=argv[optind++];
	}
	target_argc=argc-optind+1;
	argv[optind-1]=(char*)name;
	target_argv=argv+optind-1;
	opterr=quiet?0:1,optind=0;
	while((option=(alternative?getopt_long_only:getopt_long)(
		target_argc,target_argv,short_options,specs.items,&long_index
	))!=-1){
		if(option=='?'||option==':'){result=1;break;}
		if(quiet_output)continue;
		if(option>=256){
			char long_name[256];
			snprintf(long_name,sizeof(long_name),"--%s",specs.items[long_index].name);
			if(quote_argument(long_name,quoted)<0)goto io_fail;
		}else{
			char short_name[3]={'-',(char)option,0};
			if(quote_argument(short_name,quoted)<0)goto io_fail;
		}
		if(optarg&&quote_argument(optarg,quoted)<0)goto io_fail;
	}
	if(!result&&!quiet_output){
		if(full_write(1," --",3)<0)goto io_fail;
		for(;optind<target_argc;optind++)if(quote_argument(target_argv[optind],quoted)<0)goto io_fail;
		if(full_write(1,"\n",1)<0)goto io_fail;
	}
	getopt_specs_free(&specs);return result;
	io_fail:perror_msg(NULL);
	fail:getopt_specs_free(&specs);return 1;
}

static bool look_equal(unsigned char a,unsigned char b,bool fold){
	return fold?tolower(a)==tolower(b):a==b;
}

static bool look_prefix(const char*line,const char*key,bool dictionary,bool fold,char terminate){
	while(*key&&(!terminate||*key!=terminate)){
		if(dictionary)while(*key&&!isalnum((unsigned char)*key)&&!isspace((unsigned char)*key))key++;
		if(dictionary)while(*line&&!isalnum((unsigned char)*line)&&!isspace((unsigned char)*line))line++;
		if(!*key|| (terminate&&*key==terminate))break;
		if(!*line||!look_equal((unsigned char)*line,(unsigned char)*key,fold))return false;
		line++,key++;
	}
	return true;
}

int look_main(int argc,char**argv){
	static const struct option long_options[]={
		{"alphanum",no_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{"ignore-case",no_argument,NULL,'f'},
		{"terminate",required_argument,NULL,'t'},
		{NULL,0,NULL,0},
	};
	bool dictionary=false,fold=false;
	char terminate=0;
	int option,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"dfht:",long_options,NULL))!=-1)switch(option){
		case 'd':dictionary=true;break;
		case 'f':fold=true;break;
		case 'h':return toolbox_print_help("look")<0?1:0;
		case 't':terminate=*optarg;break;
		default:return 1;
	}
	if(argc-optind<1||argc-optind>2){error_msg("missing string operand");return 1;}
	{
		const char*key=argv[optind++],*file=optind<argc?argv[optind]:"/usr/share/dict/words";
		int fd=!strcmp(file,"-")?STDIN_FILENO:open(file,O_RDONLY);
		util_buffer input={0};
		const char*start;
		if(fd<0){perror_msg(file);return 1;}
		if(util_read_fd(fd,&input)<0){perror_msg(file);if(fd!=STDIN_FILENO)close(fd);return 1;}
		if(fd!=STDIN_FILENO)close(fd);
		start=input.data;
		for(size_t at=0;at<=input.length;at++)if(at==input.length||input.data[at]=='\n'){
			char saved=input.data[at];
			input.data[at]=0;
			if(look_prefix(start,key,dictionary,fold,terminate)){
				if(full_write(STDOUT_FILENO,start,strlen(start))<0||
				   (saved&&full_write(STDOUT_FILENO,"\n",1)<0)){status=2;break;}
				status=0;
			}
			input.data[at]=saved,start=input.data+at+1;
		}
		free(input.data);
	}
	return status;
}

static char mode_type(mode_t mode){
	if(S_ISDIR(mode))return 'd';
	if(S_ISLNK(mode))return 'l';
	if(S_ISCHR(mode))return 'c';
	if(S_ISBLK(mode))return 'b';
	if(S_ISFIFO(mode))return 'p';
	if(S_ISSOCK(mode))return 's';
	return '-';
}

static void mode_text(mode_t mode,char out[11]){
	static const mode_t bits[]={0400,0200,0100,0040,0020,0010,0004,0002,0001};
	static const char chars[]="rwxrwxrwx";
	out[0]=mode_type(mode);for(unsigned i=0;i<9;i++)out[i+1]=mode&bits[i]?chars[i]:'-';out[10]=0;
}

int namei_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"long",no_argument,NULL,'l'},
		{"modes",no_argument,NULL,'m'},
		{"nosymlinks",no_argument,NULL,'n'},
		{"owners",no_argument,NULL,'o'},
		{"vertical",no_argument,NULL,'v'},
		{NULL,0,NULL,0},
	};
	bool modes=false,owners=false,nosymlinks=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"hlmnov",long_options,NULL))!=-1)switch(option){
		case 'h':return toolbox_print_help("namei")<0?1:0;
		case 'l':modes=owners=true;break;
		case 'm':modes=true;break;
		case 'n':nosymlinks=true;break;
		case 'o':owners=true;break;
		case 'v':break;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		typedef struct namei_work{
			char path[4096],input[4096],target[4096],link_target[4096],next[4096];
		}namei_work;
		namei_work*work=malloc(sizeof(*work));
		char*save=NULL,*part;
		if(!work){perror_msg(NULL);return 1;}
		printf("f: %s\n",argv[optind]);
		strlcpy(work->path,argv[optind][0]=='/'?"/":".",sizeof(work->path));
		strlcpy(work->input,argv[optind],sizeof(work->input));
		for(part=strtok_r(work->input,"/",&save);part;part=strtok_r(NULL,"/",&save)){
			struct stat st;char mode[11];ssize_t length;
			if(join_path(work->target,sizeof(work->target),work->path,part)<0||
			   lstat(work->target,&st)<0){
				printf(" ? %s - %s\n",part,strerror(errno));status=1;break;
			}
			mode_text(st.st_mode,mode);
			if(modes||owners)printf(" %s%s%s%s %s",modes?mode:"",modes&&owners?" ":"",
			   owners?"root root":"",owners?"":"",part);
			else printf(" %c %s",mode_type(st.st_mode),part);
			if(S_ISLNK(st.st_mode)&&(length=readlink(
				work->target,work->link_target,sizeof(work->link_target)-1
			))>=0){
				work->link_target[length]=0;printf(" -> %s",work->link_target);
			}
			putchar('\n');
			if(nosymlinks&&S_ISLNK(st.st_mode))break;
			if(join_path(work->next,sizeof(work->next),work->path,part)<0){status=1;break;}
			strlcpy(work->path,work->next,sizeof(work->path));
		}
		free(work);
	}
	return status;
}

int nologin_main(int argc,char**argv){
	static const struct option long_options[]={
		{"command",required_argument,NULL,'c'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	char*message;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"c:h",long_options,NULL))!=-1)switch(option){
		case 'c':break;
		case 'h':return toolbox_print_help("nologin")<0?1:0;
		default:return 1;
	}
	message=read_all("/etc/nologin.txt",NULL);
	if(message){(void)full_write(STDERR_FILENO,message,strlen(message));free(message);}
	else (void)full_write(STDERR_FILENO,"This account is currently not available.\n",41);
	return 1;
}

static char*replace_name(const char*name,const char*from,const char*to,bool all,bool last){
	const char*match=last?NULL:strstr(name,from),*at;
	size_t from_length=strlen(from),to_length=strlen(to),count=0,length=strlen(name);
	char*out,*write;
	if(!from_length)return strdup(name);
	if(last)for(at=name;(at=strstr(at,from));at++)match=at;
	if(!match)return strdup(name);
	if(all&&!last)for(at=name;(at=strstr(at,from));at+=from_length)count++;
	else count=1;
	if(to_length>from_length){if(count>(SIZE_MAX-length)/(to_length-from_length)){errno=ENOMEM;return NULL;}length+=count*(to_length-from_length);}
	else length-=count*(from_length-to_length);
	if(!(out=malloc(length+1)))return NULL;
	write=out,at=name;
	while((match=last?match:strstr(at,from))){
		size_t prefix=(size_t)(match-at);memcpy(write,at,prefix),write+=prefix;
		memcpy(write,to,to_length),write+=to_length,at=match+from_length;
		if(!all||last)break;
	}
	strcpy(write,at);return out;
}

int rename_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"help",no_argument,NULL,'h'},
		{"last",no_argument,NULL,'l'},
		{"no-act",no_argument,NULL,'n'},
		{"no-overwrite",no_argument,NULL,'o'},
		{"verbose",no_argument,NULL,'v'},
		{NULL,0,NULL,0},
	};
	bool all=false,last=false,dry=false,no_overwrite=false,verbose=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"ahlnov",long_options,NULL))!=-1)switch(option){
		case 'a':all=true;break;case 'h':return toolbox_print_help("rename")<0?1:0;
		case 'l':last=true;break;case 'n':dry=true;break;case 'o':no_overwrite=true;break;
		case 'v':verbose=true;break;default:return 1;
	}
	if(argc-optind<3){error_msg("not enough arguments");return 1;}
	{
		const char*from=argv[optind++],*to=argv[optind++];
		for(;optind<argc;optind++){
			char*new_name=replace_name(argv[optind],from,to,all,last);
			struct stat st;
			if(!new_name){perror_msg(NULL);return 1;}
			if(!strcmp(new_name,argv[optind])){free(new_name);continue;}
			if(no_overwrite&&lstat(new_name,&st)==0){error_msg("'%s' already exists",new_name);status=1;free(new_name);continue;}
			if(verbose||dry)printf("`%s' -> `%s'\n",argv[optind],new_name);
			if(!dry&&rename(argv[optind],new_name)<0){perror_msg(argv[optind]);status=1;}
			free(new_name);
		}
	}
	return status;
}

static uint64_t uuid_state;

static uint64_t uuid_random_word(void){
	uuid_state^=uuid_state<<13;uuid_state^=uuid_state>>7;uuid_state^=uuid_state<<17;return uuid_state;
}

static void uuid_generate(unsigned char uuid[16],unsigned version){
	int fd=open("/dev/urandom",O_RDONLY);
	ssize_t got=fd>=0?read(fd,uuid,16):-1;
	if(fd>=0)close(fd);
	if(got!=16){
		struct timespec now;clock_gettime(CLOCK_REALTIME,&now);
		uuid_state=(uint64_t)now.tv_sec^(uint64_t)now.tv_nsec<<17^(uint64_t)getpid()<<32;
		for(unsigned i=0;i<16;i+=8){uint64_t word=uuid_random_word();memcpy(uuid+i,&word,8);}
	}
	if(version==7){
		struct timespec now;uint64_t ms;
		clock_gettime(CLOCK_REALTIME,&now),ms=(uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
		for(unsigned i=0;i<6;i++)uuid[5-i]=(unsigned char)(ms>>(i*8));
	}
	uuid[6]=(uuid[6]&15)|(unsigned char)(version<<4);
	uuid[8]=(uuid[8]&63)|128;
}

static int uuid_print(const unsigned char uuid[16]){
	return printf("%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x\n",
	   uuid[0],uuid[1],uuid[2],uuid[3],uuid[4],uuid[5],uuid[6],uuid[7],
	   uuid[8],uuid[9],uuid[10],uuid[11],uuid[12],uuid[13],uuid[14],uuid[15])<0?-1:0;
}

int uuidgen_main(int argc,char**argv){
	static const struct option long_options[]={
		{"count",required_argument,NULL,'C'},
		{"help",no_argument,NULL,'h'},
		{"random",no_argument,NULL,'r'},
		{"time",no_argument,NULL,'t'},
		{"time-v6",no_argument,NULL,'6'},
		{"time-v7",no_argument,NULL,'7'},
		{NULL,0,NULL,0},
	};
	unsigned version=4,count=1;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"67C:hrt",long_options,NULL))!=-1)switch(option){
		case '6':version=6;break;case '7':version=7;break;
		case 'C':count=(unsigned)strtoul(optarg,NULL,10);if(!count)return 1;break;
		case 'h':return toolbox_print_help("uuidgen")<0?1:0;
		case 'r':version=4;break;case 't':version=1;break;default:return 1;
	}
	if(optind<argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	while(count--){unsigned char uuid[16];uuid_generate(uuid,version);if(uuid_print(uuid)<0)return 1;}
	return 0;
}

static int hex_digit(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static bool uuid_parse_value(const char*text,unsigned char uuid[16]){
	unsigned byte=0,nibble=0;
	memset(uuid,0,16);
	if(*text=='{')text++;
	for(;*text&&*text!='}';text++){
		int digit;if(*text=='-')continue;if((digit=hex_digit(*text))<0||byte>=16)return false;
		if(!nibble)uuid[byte]=(unsigned char)(digit<<4),nibble=1;
		else uuid[byte++]|=(unsigned char)digit,nibble=0;
	}
	return byte==16&&!nibble&&(!*text||(*text=='}'&&!text[1]));
}

int uuidparse_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"noheadings",no_argument,NULL,'n'},
		{"raw",no_argument,NULL,'r'},
		{NULL,0,NULL,0},
	};
	bool headings=true,raw=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"hnr",long_options,NULL))!=-1)switch(option){
		case 'h':return toolbox_print_help("uuidparse")<0?1:0;
		case 'n':headings=false;break;case 'r':raw=true;break;default:return 1;
	}
	if(optind==argc){error_msg("missing uuid");return 1;}
	if(headings&&!raw)puts("UUID                                 VARIANT TYPE");
	for(;optind<argc;optind++){
		unsigned char uuid[16];unsigned version;
		if(!uuid_parse_value(argv[optind],uuid)){error_msg("invalid UUID: %s",argv[optind]);status=1;continue;}
		version=uuid[6]>>4;
		if(raw)printf("%s %s %s\n",argv[optind],(uuid[8]&0xc0)==0x80?"DCE":"NCS",
		   version==1?"time":version==4?"random":version==6?"time-v6":version==7?"time-v7":"unknown");
		else printf("%-36s %-7s %s\n",argv[optind],(uuid[8]&0xc0)==0x80?"DCE":"NCS",
		   version==1?"time":version==4?"random":version==6?"time-v6":version==7?"time-v7":"unknown");
	}
	return status;
}

int waitpid_main(int argc,char**argv){
	static const struct option long_options[]={
		{"count",required_argument,NULL,'c'},
		{"exited",no_argument,NULL,'e'},
		{"help",no_argument,NULL,'h'},
		{"timeout",required_argument,NULL,'t'},
		{"verbose",no_argument,NULL,'v'},
		{NULL,0,NULL,0},
	};
	double timeout=-1.0;
	unsigned count=UINT_MAX;
	bool verbose=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"c:eht:v",long_options,NULL))!=-1)switch(option){
		case 'c':count=(unsigned)strtoul(optarg,NULL,10);if(!count)return 1;break;
		case 'e':break;case 'h':return toolbox_print_help("waitpid")<0?1:0;
		case 't':{const char*end;if(!parse_decimal(optarg,&end,&timeout)||*end||timeout<0)return 1;break;}
		case 'v':verbose=true;break;default:return 1;
	}
	if(optind==argc){error_msg("missing pid");return 1;}
	{
		struct timespec start,now;unsigned exited=0;
		clock_gettime(CLOCK_MONOTONIC,&start);
		for(;;){
			for(int i=optind;i<argc;i++)if(argv[i]){
				pid_t pid=(pid_t)strtol(argv[i],NULL,10);
				if(pid<=0){error_msg("invalid pid '%s'",argv[i]);return 1;}
				if(kill(pid,0)<0&&errno==ESRCH){
					if(verbose)printf("PID %lld exited\n",(long long)pid);
					argv[i]=NULL;exited++;
				}
			}
			if(exited>=count||exited>=(unsigned)(argc-optind))return 0;
			if(timeout>=0){clock_gettime(CLOCK_MONOTONIC,&now);
				if((double)(now.tv_sec-start.tv_sec)+(double)(now.tv_nsec-start.tv_nsec)/1e9>=timeout)return 1;}
			usleep(10000);
		}
	}
}

static bool regular_executable(const char*path){
	struct stat st;return stat(path,&st)==0&&S_ISREG(st.st_mode)&&(st.st_mode&0111);
}

int whereis_main(int argc,char**argv){
	static const struct option long_options[]={
		{"binaries",no_argument,NULL,'b'},
		{"help",no_argument,NULL,'h'},
		{"list",no_argument,NULL,'l'},
		{NULL,0,NULL,0},
	};
	static const char*paths[]={"/bin","/sbin","/usr/bin","/usr/sbin","/usr/local/bin","/usr/local/sbin"};
	bool list=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"bhl",long_options,NULL))!=-1)switch(option){
		case 'b':break;case 'h':return toolbox_print_help("whereis")<0?1:0;
		case 'l':list=true;break;default:return 1;
	}
	if(list){for(size_t i=0;i<ARRAY_SIZE(paths);i++)puts(paths[i]);return 0;}
	if(optind==argc){error_msg("missing name");return 1;}
	for(;optind<argc;optind++){
		const char*name=base_name(argv[optind]);
		printf("%s:",name);
		for(size_t i=0;i<ARRAY_SIZE(paths);i++){
			char candidate[2048];
			if(join_path(candidate,sizeof(candidate),paths[i],name)==0&&regular_executable(candidate))
				printf(" %s",candidate);
		}
		putchar('\n');
	}
	return 0;
}
