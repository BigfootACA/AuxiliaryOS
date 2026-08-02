/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef struct base64_options{
	bool decode;
	bool ignore_garbage;
	unsigned wrap;
	const char*file;
}base64_options;

typedef struct output_buffer{
	unsigned char data[1024];
	size_t used;
}output_buffer;

static const char base64_alphabet[]=
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int output_flush(output_buffer*out){
	if(!out->used)return 0;
	if(full_write(1,out->data,out->used)<0)return -1;
	out->used=0;
	return 0;
}

static int output_byte(output_buffer*out,unsigned char byte){
	if(out->used==sizeof(out->data)&&output_flush(out)<0)return -1;
	out->data[out->used++]=byte;
	return 0;
}

static int encode_byte(
	output_buffer*out,unsigned char byte,unsigned wrap,unsigned*column
){
	if(output_byte(out,byte)<0)return -1;
	if(wrap&&++*column>=wrap){
		if(output_byte(out,'\n')<0)return -1;
		*column=0;
	}
	return 0;
}

static int encode_group(
	output_buffer*out,const unsigned char in[3],unsigned count,
	unsigned wrap,unsigned*column
){
	unsigned char encoded[4];
	encoded[0]=(unsigned char)base64_alphabet[in[0]>>2];
	encoded[1]=(unsigned char)base64_alphabet[
		((in[0]&0x03)<<4)|(count>1?in[1]>>4:0)
	];
	encoded[2]=count>1?(unsigned char)base64_alphabet[
		((in[1]&0x0f)<<2)|(count>2?in[2]>>6:0)
	]:'=';
	encoded[3]=count>2?(unsigned char)base64_alphabet[in[2]&0x3f]:'=';
	for(unsigned i=0;i<4;i++)
		if(encode_byte(out,encoded[i],wrap,column)<0)return -1;
	return 0;
}

static int encode_stream(int fd,unsigned wrap){
	unsigned char input[1024],group[3];
	output_buffer output={0};
	unsigned have=0,column=0;
	for(;;){
		ssize_t got=read(fd,input,sizeof(input));
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(got==0)break;
		for(ssize_t i=0;i<got;i++){
			group[have++]=input[i];
			if(have==3){
				if(encode_group(&output,group,have,wrap,&column)<0)return -1;
				have=0;
			}
		}
	}
	if(have&&encode_group(&output,group,have,wrap,&column)<0)return -1;
	if(wrap&&column&&output_byte(&output,'\n')<0)return -1;
	return output_flush(&output);
}

static int decode_value(unsigned char byte){
	if(byte>='A'&&byte<='Z')return byte-'A';
	if(byte>='a'&&byte<='z')return byte-'a'+26;
	if(byte>='0'&&byte<='9')return byte-'0'+52;
	if(byte=='+')return 62;
	if(byte=='/')return 63;
	return -1;
}

static int decode_full(output_buffer*out,const unsigned char value[4]){
	if(output_byte(out,(unsigned char)((value[0]<<2)|(value[1]>>4)))<0||
	   output_byte(out,(unsigned char)((value[1]<<4)|(value[2]>>2)))<0||
	   output_byte(out,(unsigned char)((value[2]<<6)|value[3]))<0)return -1;
	return 0;
}

static int decode_two(output_buffer*out,const unsigned char value[4]){
	if(output_byte(out,(unsigned char)((value[0]<<2)|(value[1]>>4)))<0||
	   output_byte(out,(unsigned char)((value[1]<<4)|(value[2]>>2)))<0)return -1;
	return 0;
}

static int decode_one(output_buffer*out,const unsigned char value[4]){
	return output_byte(out,(unsigned char)((value[0]<<2)|(value[1]>>4)));
}

static int truncated_input(output_buffer*out){
	return output_flush(out)<0?-1:1;
}

static int finish_partial(
	output_buffer*out,const unsigned char value[4],unsigned count
){
	bool valid;
	if(count==2){
		valid=(value[1]&0x0f)==0;
		if(decode_one(out,value)<0)return -1;
	}else if(count==3){
		valid=(value[2]&0x03)==0;
		if(decode_two(out,value)<0)return -1;
	}else return truncated_input(out);
	if(output_flush(out)<0)return -1;
	return valid?0:1;
}

static int decode_stream(int fd,bool ignore_garbage){
	unsigned char input[1024],value[4];
	output_buffer output={0};
	unsigned count=0;
	bool second_padding=false,padded=false;
	for(;;){
		ssize_t got=read(fd,input,sizeof(input));
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(got==0)break;
		for(ssize_t i=0;i<got;i++){
			unsigned char byte=input[i];
			int decoded;
			if(second_padding){
				if(byte!='='){
					if(byte=='\n'||(ignore_garbage&&decode_value(byte)<0))continue;
					if(finish_partial(&output,value,2)<0)return -1;
					return 1;
				}
				decoded=finish_partial(&output,value,2);
				if(decoded)return decoded;
				second_padding=false,padded=true,count=0;
				continue;
			}
			if(padded){
				decoded=decode_value(byte);
				if(byte=='\n'||(ignore_garbage&&decoded<0&&byte!='='))continue;
				if(decoded<0)return truncated_input(&output);
				padded=false;
			}
			decoded=decode_value(byte);
			if(decoded>=0){
				value[count++]=(unsigned char)decoded;
				if(count==4){
					if(decode_full(&output,value)<0)return -1;
					count=0;
				}
				continue;
			}
			if(byte!='='){
				if(byte=='\n'||ignore_garbage)continue;
				return truncated_input(&output);
			}
			if(count<2)return truncated_input(&output);
			if(count==2){second_padding=true;continue;}
			if(count==3){
				decoded=finish_partial(&output,value,3);
				if(decoded)return decoded;
				padded=true,count=0;
				continue;
			}
			return truncated_input(&output);
		}
	}
	if(second_padding){
		if(finish_partial(&output,value,2)<0)return -1;
		return 1;
	}
	if(count)return finish_partial(&output,value,count);
	return output_flush(&output);
}

static int parse_wrap(const char*value,unsigned*out){
	unsigned long long number;
	if(value[0]<'0'||value[0]>'9'||
	   !parse_ull(value,&number,10)||number>UINT_MAX){
		error_msg("invalid number '%s'",value);
		return -1;
	}
	if(number>INT_MAX){
		error_msg("number %s is not in 0..%d range",value,INT_MAX);
		return -1;
	}
	*out=(unsigned)number;
	return 0;
}

static int parse_base64(int argc,char**argv,base64_options*options){
	static const struct option long_options[]={
		{"decode",no_argument,NULL,'d'},
		{"ignore-garbage",no_argument,NULL,'i'},
		{"wrap",required_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	int option;
	options->wrap=76;
	optind=0;
	while((option=getopt_long(argc,argv,"diw:",long_options,NULL))!=-1)
		switch(option){
			case 'd':options->decode=true;break;
			case 'i':options->ignore_garbage=true;break;
			case 'w':if(parse_wrap(optarg,&options->wrap)<0)return -1;break;
			default:return -1;
		}
	if(argc-optind>1){
		error_msg("extra operand '%s'",argv[optind+1]);
		return -1;
	}
	if(optind<argc)options->file=argv[optind];
	return 0;
}

int base64_main(int argc,char**argv){
	base64_options options={0};
	bool close_input=false;
	int fd=0,result,saved;
	if(parse_base64(argc,argv,&options)<0)return 1;
	if(options.file&&strcmp(options.file,"-")){
		fd=open(options.file,O_RDONLY);
		if(fd<0){perror_msg(options.file);return 1;}
		close_input=true;
	}
	result=options.decode?decode_stream(fd,options.ignore_garbage):
		encode_stream(fd,options.wrap);
	saved=errno;
	if(close_input&&close(fd)<0&&result==0){result=-1;saved=errno;}
	errno=saved;
	if(result<0){perror_msg(NULL);return 1;}
	if(result>0){error_msg("truncated input");return 1;}
	return 0;
}
