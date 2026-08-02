/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

typedef struct input_reader{
	int fd;
	const char*name;
	unsigned char buf[1024];
	size_t at,len;
	char*previous;
	size_t previous_len;
	bool have_previous,unordered;
}input_reader;

typedef struct text_line{
	char*data;
	size_t len;
}text_line;

static int reader_byte(input_reader*reader,unsigned char*out){
	while(reader->at==reader->len){
		ssize_t got=read(reader->fd,reader->buf,sizeof(reader->buf));
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(got==0)return 0;
		reader->at=0;
		reader->len=(size_t)got;
	}
	*out=reader->buf[reader->at++];
	return 1;
}

static int reader_skip(input_reader*reader,unsigned long long count){
	unsigned char byte;
	while(count){
		int got=reader_byte(reader,&byte);
		if(got<=0)return got<0?-1:0;
		count--;
	}
	return 0;
}

static int open_reader(input_reader*reader,const char*path){
	memset(reader,0,sizeof(*reader));
	reader->name=path;
	reader->fd=!strcmp(path,"-")?0:open(path,O_RDONLY);
	return reader->fd<0?-1:0;
}

static void close_reader(input_reader*reader){
	if(reader->fd!=0)close(reader->fd);
	free(reader->previous);
}

typedef struct cmp_options{
	bool list,silent,print_bytes,ignore_set;
	unsigned long long limit,ignore1,ignore2;
	const char*operands[4];
	size_t operand_count;
}cmp_options;

static unsigned long long saturated_multiply(
	unsigned long long value,unsigned long long factor
){
	return value>UINT64_MAX/factor?UINT64_MAX:value*factor;
}

static bool cmp_quantity(
	const char*text,size_t length,unsigned long long*out
){
	static const char prefixes[]="KMGTPEZY";
	const char*limit=text+length,*prefix;
	char*end;
	unsigned long long value,factor=1,unit;
	unsigned power;
	if(!text||!length||*text=='-'||
	   (!isdigit((unsigned char)*text)&&*text!='+'))return false;
	errno=0;
	value=strtoull(text,&end,0);
	if(end==text||end>limit)return false;
	if(errno==ERANGE)value=UINT64_MAX;
	else if(errno)return false;
	if(end==limit){*out=value;return true;}
	if(*end=='k')prefix=prefixes;
	else prefix=strchr(prefixes,*end);
	if(!prefix)return false;
	power=(unsigned)(prefix-prefixes)+1;
	if(end+1==limit)unit=1024;
	else if(end+2==limit&&end[1]=='B')unit=1000;
	else if(end+3==limit&&end[1]=='i'&&end[2]=='B')unit=1024;
	else return false;
	factor=unit;
	for(unsigned at=1;at<power;at++)
		factor=saturated_multiply(factor,unit);
	*out=saturated_multiply(value,factor);
	return true;
}

static bool cmp_quantity_arg(const char*text,unsigned long long*out){
	return text&&cmp_quantity(text,strlen(text),out);
}

static bool cmp_ignore_value(
	const char*value,unsigned long long*first,unsigned long long*second
){
	const char*colon=value?strchr(value,':'):NULL;
	if(!colon){
		if(!cmp_quantity_arg(value,first))return false;
		*second=*first;
		return true;
	}
	return colon!=value&&colon[1]&&!strchr(colon+1,':')&&
		cmp_quantity(value,(size_t)(colon-value),first)&&
		cmp_quantity_arg(colon+1,second);
}

static const char*cmp_option_value(
	const char*arg,int*at,int argc,char**argv,int*index
){
	if(arg[*at+1]){
		const char*value=arg+*at+1;
		*at=(int)strlen(arg)-1;
		return value;
	}
	return *index+1<argc?argv[++*index]:NULL;
}

static int parse_cmp_long(
	const char*arg,int argc,char**argv,int*index,cmp_options*options
){
	const char*name=arg+2,*equal=strchr(name,'='),*value=NULL;
	size_t length=equal?(size_t)(equal-name):strlen(name);
#define CMP_LONG_FLAG(option,field) \
	if(length==sizeof(option)-1&&!memcmp(name,option,sizeof(option)-1)&&!equal){ \
		options->field=true;return 0; \
	}
	CMP_LONG_FLAG("print-bytes",print_bytes)
	CMP_LONG_FLAG("verbose",list)
	CMP_LONG_FLAG("quiet",silent)
	CMP_LONG_FLAG("silent",silent)
#undef CMP_LONG_FLAG
	if((length==5&&!memcmp(name,"bytes",5))||
	   (length==14&&!memcmp(name,"ignore-initial",14))){
		value=equal?equal+1:(*index+1<argc?argv[++*index]:NULL);
		if(!value){
			error_msg("option '--%.*s' requires an argument",(int)length,name);
			return -1;
		}
		if(length==5){
			if(!cmp_quantity_arg(value,&options->limit))goto invalid_value;
		}else{
			if(!cmp_ignore_value(value,&options->ignore1,&options->ignore2))
				goto invalid_value;
			options->ignore_set=true;
		}
		return 0;
	}
	error_msg("unrecognized option '--%.*s'",(int)length,name);
	return -1;
invalid_value:
	error_msg("invalid --%.*s value '%s'",(int)length,name,value);
	return -1;
}

static int parse_cmp_options(int argc,char**argv,cmp_options*options){
	bool parsing=true;
	int i;
	options->limit=UINT64_MAX;
	for(i=1;i<argc;i++){
		const char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){
			if(options->operand_count==ARRAY_SIZE(options->operands)){
				error_msg("extra operand '%s'",arg);return -1;
			}
			options->operands[options->operand_count++]=arg;
			continue;
		}
		if(arg[1]=='-'){
			if(parse_cmp_long(arg,argc,argv,&i,options)<0)return -1;
			continue;
		}
		for(int at=1;arg[at];at++){
			const char*value;
			char option=arg[at];
			if(option=='b'){options->print_bytes=true;continue;}
			if(option=='l'){options->list=true;continue;}
			if(option=='s'){options->silent=true;continue;}
			if(option!='n'&&option!='i'){
				error_msg("invalid option -- '%c'",option);return -1;
			}
			value=cmp_option_value(arg,&at,argc,argv,&i);
			if(!value){
				error_msg("option requires an argument -- '%c'",option);return -1;
			}
			if(option=='n'){
				if(!cmp_quantity_arg(value,&options->limit)){
					error_msg("invalid --bytes value '%s'",value);return -1;
				}
			}else{
				if(!cmp_ignore_value(value,&options->ignore1,&options->ignore2)){
					error_msg("invalid --ignore-initial value '%s'",value);return -1;
				}
				options->ignore_set=true;
			}
			break;
		}
	}
	return 0;
}

static void cmp_byte_text(unsigned char byte,char text[5]){
	char*at=text;
	if(byte&0x80){*at++='M';*at++='-';byte&=0x7f;}
	if(byte<0x20){*at++='^';*at++=(char)(byte+0x40);}
	else if(byte==0x7f){*at++='^';*at++='?';}
	else *at++=(char)byte;
	*at=0;
}

int cmp_main(int argc,char**argv){
	cmp_options options={0};
	bool different=false;
	unsigned long long skip1=0,skip2=0,pos=1,line=1,done=0;
	input_reader left,right;
	const char*path1,*path2;
	int a,b,status=0;
	if(parse_cmp_options(argc,argv,&options)<0)return 2;
	if(options.operand_count<1){
		if(!options.silent)error_msg("missing operand after '%s'",argc>1?argv[argc-1]:"cmp");
		return 2;
	}
	path1=options.operands[0];
	path2=options.operand_count>1?options.operands[1]:"-";
	if(options.operand_count>2&&!cmp_quantity_arg(options.operands[2],&skip1)){
		if(!options.silent)error_msg("invalid skip '%s'",options.operands[2]);
		return 2;
	}
	if(options.operand_count>3&&!cmp_quantity_arg(options.operands[3],&skip2)){
		if(!options.silent)error_msg("invalid skip '%s'",options.operands[3]);
		return 2;
	}
	if(options.ignore_set){skip1=options.ignore1;skip2=options.ignore2;}
	if(skip1>LONG_LONG_MAX||skip2>LONG_LONG_MAX){
		if(!options.silent){errno=EOVERFLOW;perror_msg(skip1>LONG_LONG_MAX?path1:path2);}
		return 2;
	}
	/* Both implementations treat the same standard-input descriptor as equal. */
	if(!strcmp(path1,"-")&&!strcmp(path2,"-"))return 0;
	if(open_reader(&left,path1)<0){if(!options.silent)perror_msg(path1);return 2;}
	if(open_reader(&right,path2)<0){
		if(!options.silent)perror_msg(path2);
		close_reader(&left);return 2;
	}
	if(reader_skip(&left,skip1)<0){
		if(!options.silent)perror_msg(path1);
		status=2;goto done;
	}
	if(reader_skip(&right,skip2)<0){
		if(!options.silent)perror_msg(path2);
		status=2;goto done;
	}
	while(done<options.limit){
		unsigned char ca=0,cb=0;
		a=reader_byte(&left,&ca);
		b=reader_byte(&right,&cb);
		if(a<0||b<0){
			if(!options.silent)perror_msg(a<0?path1:path2);
			status=2;break;
		}
		if(a==0||b==0){
			if(a!=b){
				different=true;
				if(!options.silent)error_msg("EOF on %s",a==0?path1:path2);
			}
			break;
		}
		if(ca!=cb){
			char left_text[5],right_text[5];
			different=true;
			if(options.silent)break;
			else{
				cmp_byte_text(ca,left_text);cmp_byte_text(cb,right_text);
				if(options.list){
					if(options.print_bytes)printf(
						"%llu %3o %-4s %3o %s\n",
						pos,ca,left_text,cb,right_text
					);
					else printf("%llu %03o %03o\n",pos,ca,cb);
				}
				else{
					printf("%s %s differ: byte %llu, line %llu",
						path1,path2,pos,line);
					if(options.print_bytes)printf(
						" is %3o %s %3o %s",ca,left_text,cb,right_text
					);
					put("\n");
					break;
				}
			}
		}
		if(ca=='\n')line++;
		pos++;done++;
	}
	if(!status&&different)status=1;
done:
	close_reader(&left);
	close_reader(&right);
	return status;
}

static int remember_line(input_reader*reader,const text_line*line){
	size_t common=MIN(reader->previous_len,line->len);
	int order=reader->have_previous&&common?
		memcmp(reader->previous,line->data,common):0;
	char*copy=NULL;
	if(reader->have_previous&&!order)
		order=reader->previous_len>line->len?1:
			reader->previous_len<line->len?-1:0;
	if(order>0)reader->unordered=true;
	if(line->len){
		if(!(copy=malloc(line->len)))return -1;
		memcpy(copy,line->data,line->len);
	}
	free(reader->previous);
	reader->previous=copy;
	reader->previous_len=line->len;
	reader->have_previous=true;
	return 0;
}

static int read_line(input_reader*reader,text_line*line,unsigned char delimiter){
	size_t cap=0;
	unsigned char byte;
	line->data=NULL;
	line->len=0;
	for(;;){
		int got=reader_byte(reader,&byte);
		if(got<0){free(line->data);line->data=NULL;return -1;}
		if(got==0){
			if(!line->len)return 0;
			return remember_line(reader,line)<0?-1:1;
		}
		if(byte==delimiter)return remember_line(reader,line)<0?-1:1;
		if(line->len==cap){
			char*next;
			cap=cap?cap*2:128;
			next=realloc(line->data,cap);
			if(!next){free(line->data);line->data=NULL;errno=ENOMEM;return -1;}
			line->data=next;
		}
		line->data[line->len++]=(char)byte;
	}
}

static int compare_lines(const text_line*left,const text_line*right){
	size_t common=MIN(left->len,right->len);
	int result=common?memcmp(left->data,right->data,common):0;
	if(result)return result;
	return left->len>right->len?1:left->len<right->len?-1:0;
}

static int comm_delimiter(const char*delimiter,size_t length,int count){
	while(count-->0)if(full_write(1,delimiter,length)<0)return -1;
	return 0;
}

static int write_line(
	const text_line*line,int column,const char*delimiter,size_t delimiter_length,
	unsigned char record_delimiter
){
	if(comm_delimiter(delimiter,delimiter_length,column)<0)return -1;
	if(line->len&&full_write(1,line->data,line->len)<0)return -1;
	return full_write(1,&record_delimiter,1);
}

static int write_comm_total(
	const unsigned long long counts[3],const char*delimiter,
	size_t delimiter_length,unsigned char record_delimiter
){
	char number[32];
	for(int at=0;at<3;at++){
		int length=snprintf(number,sizeof(number),"%llu",counts[at]);
		if(length<0||full_write(1,number,(size_t)length)<0||
		   comm_delimiter(delimiter,delimiter_length,1)<0)return -1;
	}
	return full_write(1,"total",5)<0||full_write(1,&record_delimiter,1)<0?-1:0;
}

int comm_main(int argc,char**argv){
	bool show[3]={true,true,true};
	bool check_order=true,total=false,parsing=true;
	unsigned char record_delimiter='\n';
	const char*delimiter="\t";
	size_t delimiter_length=1,path_count=0;
	char*paths[2];
	unsigned long long counts[3]={0,0,0};
	input_reader left,right;
	text_line a={0},b={0};
	int ha=0,hb=0,status=0;
	for(int i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){
			if(path_count==ARRAY_SIZE(paths)){error_msg("extra operand '%s'",arg);return 1;}
			paths[path_count++]=arg;
			continue;
		}
		for(int at=1;arg[at];at++){
			char option=arg[at];
			if(option>='1'&&option<='3'){show[option-'1']=false;continue;}
			if(option=='O'){check_order=true;continue;}
			if(option=='N'){check_order=false;continue;}
			if(option=='T'){total=true;continue;}
			if(option=='z'){record_delimiter='\0';continue;}
			if(option=='D'){
				delimiter=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
				if(!delimiter){error_msg("option requires an argument -- 'D'");return 1;}
				delimiter_length=strlen(delimiter);
				if(!delimiter_length)delimiter_length=1;
				break;
			}
			error_msg("invalid option -- '%c'",option);return 1;
		}
	}
	if(path_count!=2){error_msg("missing operand");return 1;}
	if(open_reader(&left,paths[0])<0){perror_msg(paths[0]);return 1;}
	if(open_reader(&right,paths[1])<0){perror_msg(paths[1]);close_reader(&left);return 1;}
	for(;;){
		int order,column;
		if(!ha&&(ha=read_line(&left,&a,record_delimiter))<0){perror_msg(paths[0]);status=1;break;}
		if(!hb&&(hb=read_line(&right,&b,record_delimiter))<0){perror_msg(paths[1]);status=1;break;}
		if(check_order&&(left.unordered||right.unordered)){
			error_msg("input is not in sorted order");status=1;break;
		}
		if(!ha&&!hb)break;
		order=!ha?1:!hb?-1:compare_lines(&a,&b);
		if(order<0){
			counts[0]++;
			if(show[0]&&write_line(&a,0,delimiter,delimiter_length,record_delimiter)<0)status=1;
			free(a.data);a.data=NULL;ha=0;
		}else if(order>0){
			counts[1]++;
			column=show[0]?1:0;
			if(show[1]&&write_line(&b,column,delimiter,delimiter_length,record_delimiter)<0)status=1;
			free(b.data);b.data=NULL;hb=0;
		}else{
			counts[2]++;
			column=(show[0]?1:0)+(show[1]?1:0);
			if(show[2]&&write_line(&a,column,delimiter,delimiter_length,record_delimiter)<0)status=1;
			free(a.data);free(b.data);a.data=b.data=NULL;ha=hb=0;
		}
		if(status){perror_msg("standard output");break;}
	}
	if(!status&&total&&write_comm_total(
		counts,delimiter,delimiter_length,record_delimiter
	)<0){perror_msg("standard output");status=1;}
	free(a.data);free(b.data);
	close_reader(&left);close_reader(&right);
	return status;
}
