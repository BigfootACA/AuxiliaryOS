/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct input_reader{
	int fd;
	const char*name;
	unsigned char buf[1024];
	size_t at,len;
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
}

static int parse_cmp_options(
	int argc,char**argv,int*index,bool*list,bool*silent,
	unsigned long long*limit
){
	int i=1;
	*limit=~0ULL;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		int j;
		if(option_end(arg)){i++;break;}
		for(j=1;arg[j];j++){
			if(arg[j]=='l')*list=true;
			else if(arg[j]=='s')*silent=true;
			else if(arg[j]=='n'){
				const char*value=arg[j+1]?arg+j+1:(i+1<argc?argv[++i]:NULL);
				if(!parse_ull(value,limit,10)){
					error_msg("invalid number '%s'",value?:"");return -1;
				}
				break;
			}
			else{error_msg("invalid option -- '%c'",arg[j]);return -1;}
		}
		i++;
	}
	*index=i;
	return 0;
}

int cmp_main(int argc,char**argv){
	bool list=false,silent=false,different=false;
	unsigned long long limit,skip1=0,skip2=0,pos=1,line=1,done=0;
	input_reader left,right;
	const char*path1,*path2;
	int i,a,b,status=0;
	if(parse_cmp_options(argc,argv,&i,&list,&silent,&limit)<0)return 2;
	if(argc-i<1||argc-i>4){
		if(!silent)error_msg("usage: cmp [-ls] [-n NUM] FILE1 [FILE2 [SKIP1 [SKIP2]]]");
		return 2;
	}
	path1=argv[i++];
	path2=i<argc?argv[i++]:"-";
	if(i<argc&&!parse_ull(argv[i++],&skip1,10)){
		if(!silent)error_msg("invalid skip '%s'",argv[i-1]);
		return 2;
	}
	if(i<argc&&!parse_ull(argv[i++],&skip2,10)){
		if(!silent)error_msg("invalid skip '%s'",argv[i-1]);
		return 2;
	}
	/* Both implementations treat the same standard-input descriptor as equal. */
	if(!strcmp(path1,"-")&&!strcmp(path2,"-"))return 0;
	if(open_reader(&left,path1)<0){if(!silent)perror_msg(path1);return 2;}
	if(open_reader(&right,path2)<0){
		if(!silent)perror_msg(path2);
		close_reader(&left);return 2;
	}
	if(reader_skip(&left,skip1)<0){
		if(!silent)perror_msg(path1);
		status=2;goto done;
	}
	if(reader_skip(&right,skip2)<0){
		if(!silent)perror_msg(path2);
		status=2;goto done;
	}
	while(done<limit){
		unsigned char ca=0,cb=0;
		a=reader_byte(&left,&ca);
		b=reader_byte(&right,&cb);
		if(a<0||b<0){
			if(!silent)perror_msg(a<0?path1:path2);
			status=2;break;
		}
		if(a==0||b==0){
			if(a!=b){
				different=true;
				if(!silent)error_msg("EOF on %s",a==0?path1:path2);
			}
			break;
		}
		if(ca!=cb){
			different=true;
			if(silent)break;
			else{
				if(list)printf("%llu %03o %03o\n",pos,ca,cb);
				else{
					printf("%s %s differ: char %llu, line %llu\n",path1,path2,pos,line);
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

static int read_line(input_reader*reader,text_line*line){
	size_t cap=0;
	unsigned char byte;
	line->data=NULL;
	line->len=0;
	for(;;){
		int got=reader_byte(reader,&byte);
		if(got<0){free(line->data);line->data=NULL;return -1;}
		if(got==0)return line->len?1:0;
		if(byte=='\n')return 1;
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

static int write_line(const text_line*line,int column){
	static const char tabs[]="\t\t";
	if(column&&full_write(1,tabs,(size_t)column)<0)return -1;
	if(line->len&&full_write(1,line->data,line->len)<0)return -1;
	return full_write(1,"\n",1);
}

int comm_main(int argc,char**argv){
	bool show[3]={true,true,true};
	input_reader left,right;
	text_line a={0},b={0};
	int i=1,ha=0,hb=0,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]>='1'&&argv[i][j]<='3')show[argv[i][j]-'1']=false;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return 1;}
		}
		i++;
	}
	if(argc-i!=2){error_msg("usage: comm [-123] FILE1 FILE2");return 1;}
	if(open_reader(&left,argv[i])<0){perror_msg(argv[i]);return 1;}
	if(open_reader(&right,argv[i+1])<0){perror_msg(argv[i+1]);close_reader(&left);return 1;}
	for(;;){
		int order,column;
		if(!ha&&(ha=read_line(&left,&a))<0){perror_msg(argv[i]);status=1;break;}
		if(!hb&&(hb=read_line(&right,&b))<0){perror_msg(argv[i+1]);status=1;break;}
		if(!ha&&!hb)break;
		order=!ha?1:!hb?-1:compare_lines(&a,&b);
		if(order<0){
			if(show[0]&&write_line(&a,0)<0)status=1;
			free(a.data);a.data=NULL;ha=0;
		}else if(order>0){
			column=show[0]?1:0;
			if(show[1]&&write_line(&b,column)<0)status=1;
			free(b.data);b.data=NULL;hb=0;
		}else{
			column=(show[0]?1:0)+(show[1]?1:0);
			if(show[2]&&write_line(&a,column)<0)status=1;
			free(a.data);free(b.data);a.data=b.data=NULL;ha=hb=0;
		}
		if(status){perror_msg("standard output");break;}
	}
	free(a.data);free(b.data);
	close_reader(&left);close_reader(&right);
	return status;
}
