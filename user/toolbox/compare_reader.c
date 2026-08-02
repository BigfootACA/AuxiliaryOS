/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"compare_reader.h"

int input_reader_byte(input_reader*reader,unsigned char*out){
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

int input_reader_open(input_reader*reader,const char*path){
	memset(reader,0,sizeof(*reader));
	reader->name=path;
	reader->fd=!strcmp(path,"-")?0:open(path,O_RDONLY);
	return reader->fd<0?-1:0;
}

void input_reader_close(input_reader*reader){
	if(reader->fd!=0)close(reader->fd);
	free(reader->previous);
}
