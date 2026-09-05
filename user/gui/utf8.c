/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/font.h>
#include<errno.h>

int gui_utf8_decode(
	const char*text,size_t length,size_t*used,uint32_t*code
){
	const uint8_t*input=(const uint8_t*)text;
	uint32_t value,minimum;
	size_t count;
	if(!text||!length||!used||!code){errno=EINVAL;return -1;}
	if(input[0]<0x80)value=input[0],count=1,minimum=0;
	else if((input[0]&0xe0)==0xc0)value=input[0]&0x1f,count=2,minimum=0x80;
	else if((input[0]&0xf0)==0xe0)value=input[0]&0x0f,count=3,minimum=0x800;
	else if((input[0]&0xf8)==0xf0)value=input[0]&0x07,count=4,minimum=0x10000;
	else {errno=EILSEQ;return -1;}
	if(count>length){errno=EILSEQ;return -1;}
	for(size_t index=1;index<count;index++){
		if((input[index]&0xc0)!=0x80){errno=EILSEQ;return -1;}
		value=(value<<6)|(input[index]&0x3f);
	}
	if(value<minimum||value>0x10ffff||(value>=0xd800&&value<=0xdfff)){
		errno=EILSEQ;
		return -1;
	}
	*used=count,*code=value;
	return 0;
}
