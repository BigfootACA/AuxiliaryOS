#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<limits.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include "thin-ascii-private.h"

static const char char_124[]={
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
};

static const char char_125[]={
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,1,1,1,0,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,0,1,1,1,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,0,0,1,1,0,0,0),
	P(0,1,1,1,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
};

static const char char_126[]={
	P(0,0,0,0,0,0,0,0),
	P(0,1,1,1,0,1,1,0),
	P(1,1,0,1,1,1,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
	P(0,0,0,0,0,0,0,0),
};

static const char char_bad[]={
	P(0,0,0,0,0,0,0,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,1,1,1,1,1,1,0),
	P(0,0,0,0,0,0,0,0),
};

static int thin_ascii_get_bitmap(font*font,uint64_t code,void**bitmap){
	const void*glyph=NULL;
	(void)font;
	if(unlikely(!bitmap))RET(EINVAL);
	if(code>=32&&code<=54)glyph=thin_ascii_lookup_32_54(code);
	else if(code<=77)glyph=thin_ascii_lookup_55_77(code);
	else if(code<=100)glyph=thin_ascii_lookup_78_100(code);
	else if(code<=123)glyph=thin_ascii_lookup_101_123(code);
	else if(code==124)glyph=char_124;
	else if(code==125)glyph=char_125;
	else if(code==126)glyph=char_126;
	*bitmap=(void*)(glyph?:char_bad);
	return 0;
}

REGISTER_FONT_DESC(thin_ascii){
	.id="thin-ascii",
	.width=8,
	.height=16,
	.format=FORMAT_1BIT,
	.encode=ENCODE_ASCII,
	.code_min=0,
	.code_max=UCHAR_MAX,
	.code_cnt=UCHAR_MAX+1,
	.get_bitmap=thin_ascii_get_bitmap,
};
