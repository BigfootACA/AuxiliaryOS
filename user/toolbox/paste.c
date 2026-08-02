/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct paste_reader{
	int fd;
	const char*name;
	bool eof;
}paste_reader;

typedef struct paste_line{
	char*data;
	size_t len;
}paste_line;

typedef struct delimiter_list{
	int*items;
	size_t count;
}delimiter_list;

static int read_byte(int fd,unsigned char*out){
	for(;;){
		ssize_t got=read(fd,out,1);
		if(got<0&&errno==EINTR)continue;
		return got<0?-1:got?1:0;
	}
}

static int read_line(
	paste_reader*reader,paste_line*line,unsigned char record_delimiter
){
	size_t capacity=0;
	line->data=NULL;
	line->len=0;
	if(reader->eof)return 0;
	for(;;){
		unsigned char byte;
		int got=read_byte(reader->fd,&byte);
		if(got<0){free(line->data);line->data=NULL;return -1;}
		if(got==0){reader->eof=true;return line->len?1:0;}
		if(byte==record_delimiter)return 1;
		if(line->len==capacity){
			char*next;
			capacity=capacity?capacity*2:128;
			next=realloc(line->data,capacity);
			if(!next){free(line->data);line->data=NULL;errno=ENOMEM;return -1;}
			line->data=next;
		}
		line->data[line->len++]=(char)byte;
	}
}

static int parse_delimiters(const char*value,delimiter_list*list){
	size_t at=0,count=0,length=strlen(value);
	if(!length)return 0;
	if(!(list->items=malloc(length*sizeof(*list->items))))return -1;
	while(at<length){
		int delimiter=(unsigned char)value[at++];
		if(delimiter=='\\'&&at<length){
			switch(value[at++]){
				case'n':delimiter='\n';break;
				case't':delimiter='\t';break;
				case'0':delimiter=-1;break;
				case'\\':delimiter='\\';break;
				default:delimiter=(unsigned char)value[at-1];break;
			}
		}
		list->items[count++]=delimiter;
	}
	list->count=count;
	return 0;
}

static int write_delimiter(const delimiter_list*list,size_t index){
	if(!list->count)return 0;
	int delimiter=list->items[index%list->count];
	if(delimiter<0)return 0;
	{
		unsigned char byte=(unsigned char)delimiter;
		return full_write(1,&byte,1);
	}
}

static int open_readers(
	paste_reader**out,int count,char**paths
){
	paste_reader*readers;
	int i;
	if(!(readers=calloc((size_t)count,sizeof(*readers))))return -1;
	for(i=0;i<count;i++){
		readers[i].name=paths[i];
		readers[i].fd=!strcmp(paths[i],"-")?0:open(paths[i],O_RDONLY);
		if(readers[i].fd<0){
			perror_msg(paths[i]);
			while(i--)if(readers[i].fd!=0)close(readers[i].fd);
			free(readers);
			return -1;
		}
	}
	*out=readers;
	return 0;
}

static void close_readers(paste_reader*readers,int count){
	int i;
	for(i=0;i<count;i++)if(readers[i].fd!=0)close(readers[i].fd);
	free(readers);
}

static int paste_parallel(
	paste_reader*readers,int count,const delimiter_list*delimiters,
	unsigned char record_delimiter
){
	for(;;){
		paste_line*lines;
		bool any=false;
		int i,status=0;
		if(!(lines=calloc((size_t)count,sizeof(*lines))))return -1;
		for(i=0;i<count;i++){
			int got=read_line(&readers[i],&lines[i],record_delimiter);
			if(got<0){perror_msg(readers[i].name);errno=0;status=-1;break;}
			if(got)any=true;
		}
		if(!status&&any)for(i=0;i<count;i++){
			if(lines[i].len&&full_write(1,lines[i].data,lines[i].len)<0){status=-1;break;}
			if(i+1<count&&write_delimiter(delimiters,(size_t)i)<0){status=-1;break;}
		}
		for(i=0;i<count;i++)free(lines[i].data);
		free(lines);
		if(status)return -1;
		if(!any)return 0;
		if(full_write(1,&record_delimiter,1)<0)return -1;
	}
}

static int paste_serial(
	paste_reader*readers,int count,const delimiter_list*delimiters,
	unsigned char record_delimiter
){
	int i;
	for(i=0;i<count;i++){
		bool wrote=false;
		size_t delimiter=0;
		for(;;){
			paste_line line;
			int got=read_line(&readers[i],&line,record_delimiter);
			if(got<0){perror_msg(readers[i].name);errno=0;return -1;}
			if(!got)break;
			if(wrote&&write_delimiter(delimiters,delimiter++)<0){free(line.data);return -1;}
			if(line.len&&full_write(1,line.data,line.len)<0){free(line.data);return -1;}
			free(line.data);
			wrote=true;
		}
		if(wrote&&full_write(1,&record_delimiter,1)<0)return -1;
	}
	return 0;
}

int paste_main(int argc,char**argv){
	delimiter_list delimiters={0};
	paste_reader*readers;
	const char*delimiter="\t";
	bool serial=false,parsing=true;
	unsigned char record_delimiter='\n';
	char**files;
	size_t file_count=0;
	char*stdin_path="-";
	int count,result;
	if(!(files=calloc((size_t)argc,sizeof(*files)))){perror_msg(NULL);return 1;}
	for(int i=1;i<argc;i++){
		const char*arg=argv[i];
		int at;
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){files[file_count++]=argv[i];continue;}
		for(at=1;arg[at];at++){
			if(arg[at]=='s'){serial=true;continue;}
			if(arg[at]=='z'){record_delimiter='\0';continue;}
			if(arg[at]=='d'){
				delimiter=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
				if(!delimiter){
					error_msg("option requires an argument -- 'd'");
					free(files);
					return 1;
				}
				break;
			}
			error_msg("invalid option -- '%c'",arg[at]);free(files);return 1;
		}
	}
	count=(int)file_count;
	if(!count){count=1;free(files);files=&stdin_path;}
	if(parse_delimiters(delimiter,&delimiters)<0){
		if(errno)perror_msg(NULL);
		if(files!=&stdin_path)free(files);
		return 1;
	}
	if(open_readers(&readers,count,files)<0){
		free(delimiters.items);
		if(files!=&stdin_path)free(files);
		return 1;
	}
	result=serial?paste_serial(readers,count,&delimiters,record_delimiter):
		paste_parallel(readers,count,&delimiters,record_delimiter);
	if(result<0&&errno)perror_msg("standard output");
	close_readers(readers,count);
	free(delimiters.items);
	if(files!=&stdin_path)free(files);
	return result<0?1:0;
}
