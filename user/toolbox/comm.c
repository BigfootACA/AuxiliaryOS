/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"compare_reader.h"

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
		int got=input_reader_byte(reader,&byte);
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
	if(!strcmp(paths[0],"-")&&!strcmp(paths[1],"-")){
		error_msg("-");
		return 1;
	}
	if(input_reader_open(&left,paths[0])<0){perror_msg(paths[0]);return 1;}
	if(input_reader_open(&right,paths[1])<0){
		perror_msg(paths[1]);input_reader_close(&left);return 1;
	}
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
	input_reader_close(&left);input_reader_close(&right);
	return status;
}
