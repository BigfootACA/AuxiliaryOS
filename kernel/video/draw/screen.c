//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdbool.h>
#include<limits.h>
#include<value.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

bool screen_check(screen*scr){
	size_t bits,bytes,row_size;
	if(unlikely(!scr||!scr->buffer||!scr->buffer_size||!scr->stride))return false;
	if(unlikely(scr->width<=0||scr->height<=0))return false;
	bits=color_format_bits(scr->format);
	if(unlikely(!bits||(bits%8)))return false;
	bytes=bits/8;
	if(unlikely(scr->width>SIZE_MAX/bytes))return false;
	row_size=scr->width*bytes;
	if(unlikely(scr->stride<row_size))return false;
	if(unlikely(scr->height>scr->buffer_size/scr->stride))return false;
	return true;
}

int screen_flush(screen*scr){
	if(unlikely(!screen_check(scr)))RET(EINVAL);
	if(scr->flush)RET(scr->flush(scr));
	RET(0);
}
