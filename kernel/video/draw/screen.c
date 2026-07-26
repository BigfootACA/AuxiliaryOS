//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdbool.h>
#include<value.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

bool screen_check(screen*scr){
	if(unlikely(!scr||!scr->buffer||scr->stride<=0))return false;
	if(unlikely(scr->width<=0||scr->height<=0))return false;
	if(unlikely(color_format_bits(scr->format)==0))return false;
	return true;
}

int screen_flush(screen*scr){
	if(unlikely(!screen_check(scr)))RET(EINVAL);
	if(scr->flush)RET(scr->flush(scr));
	RET(0);
}
