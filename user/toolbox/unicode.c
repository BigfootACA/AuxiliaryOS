/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

extern int __wcwidth32(uint32_t codepoint);

size_t utf8_decode(const char*data,size_t length,uint32_t*out,bool*valid){
	const unsigned char*s=(const unsigned char*)data;
	uint32_t value;
	size_t count;
	if(!length)return 0;
	if(s[0]<0x80){*out=s[0];*valid=true;return 1;}
	if(s[0]>=0xc2&&s[0]<=0xdf){value=s[0]&0x1f;count=2;}
	else if(s[0]>=0xe0&&s[0]<=0xef){value=s[0]&0x0f;count=3;}
	else if(s[0]>=0xf0&&s[0]<=0xf4){value=s[0]&7;count=4;}
	else goto invalid;
	if(length<count)goto invalid;
	for(size_t at=1;at<count;at++){
		if((s[at]&0xc0)!=0x80)goto invalid;
		value=(value<<6)|(s[at]&0x3f);
	}
	if((count==3&&value<0x800)||(count==4&&value<0x10000)||
	   (value>=0xd800&&value<=0xdfff)||value>0x10ffff)goto invalid;
	*out=value;*valid=true;return count;
invalid:
	*out=s[0];*valid=false;return 1;
}

int unicode_width(uint32_t codepoint){return __wcwidth32(codepoint);}

bool unicode_space(uint32_t codepoint){
	return codepoint<128?isspace((unsigned char)codepoint):
		codepoint==0x85||codepoint==0xa0||codepoint==0x1680||
		(codepoint>=0x2000&&codepoint<=0x200a)||
		codepoint==0x2028||codepoint==0x2029||codepoint==0x202f||
		codepoint==0x205f||codepoint==0x3000;
}
