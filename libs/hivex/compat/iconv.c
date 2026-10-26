/* The conversions hivex needs, without the rest of a system iconv. */
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include"iconv.h"

enum conversion_kind{
	CONVERSION_UTF8_TO_LATIN1,
	CONVERSION_LATIN1_TO_UTF8,
	CONVERSION_UTF8_TO_UTF16LE,
	CONVERSION_UTF16LE_TO_UTF8,
};

struct hivex_iconv{
	enum conversion_kind kind;
};

static int conversion_kind_for(const char*to,const char*from,enum conversion_kind*kind){
	if(!strcasecmp(to,"LATIN1")&&!strcasecmp(from,"UTF-8"))
		*kind=CONVERSION_UTF8_TO_LATIN1;
	else if(!strcasecmp(to,"UTF-8")&&!strcasecmp(from,"LATIN1"))
		*kind=CONVERSION_LATIN1_TO_UTF8;
	else if(!strcasecmp(to,"UTF-16LE")&&!strcasecmp(from,"UTF-8"))
		*kind=CONVERSION_UTF8_TO_UTF16LE;
	else if(!strcasecmp(to,"UTF-8")&&!strcasecmp(from,"UTF-16LE"))
		*kind=CONVERSION_UTF16LE_TO_UTF8;
	else return -1;
	return 0;
}

iconv_t iconv_open(const char*to,const char*from){
	enum conversion_kind kind;
	iconv_t conversion;
	if(!to||!from||conversion_kind_for(to,from,&kind)<0){
		errno=EINVAL;
		return (iconv_t)-1;
	}
	if(!(conversion=malloc(sizeof(*conversion)))){
		errno=ENOMEM;
		return (iconv_t)-1;
	}
	conversion->kind=kind;
	return conversion;
}

int iconv_close(iconv_t conversion){
	if(!conversion||conversion==(iconv_t)-1){
		errno=EBADF;
		return -1;
	}
	free(conversion);
	return 0;
}

static int utf8_decode(const unsigned char*s,size_t left,uint32_t*codepoint,size_t*used){
	uint32_t c;
	if(!left)return -1;
	c=s[0];
	if(c<0x80){
		*codepoint=c,*used=1;
		return 0;
	}
	if(c>=0xc2&&c<=0xdf){
		if(left<2||(s[1]&0xc0)!=0x80)return left<2?-2:-1;
		*codepoint=((c&0x1f)<<6)|(s[1]&0x3f),*used=2;
		return 0;
	}
	if(c>=0xe0&&c<=0xef){
		if(left<3)return -2;
		if((s[1]&0xc0)!=0x80||(s[2]&0xc0)!=0x80)return -1;
		if(c==0xe0&&s[1]<0xa0)return -1;
		if(c==0xed&&s[1]>=0xa0)return -1;
		*codepoint=((c&0x0f)<<12)|((s[1]&0x3f)<<6)|(s[2]&0x3f),*used=3;
		return 0;
	}
	if(c>=0xf0&&c<=0xf4){
		if(left<4)return -2;
		if((s[1]&0xc0)!=0x80||(s[2]&0xc0)!=0x80||(s[3]&0xc0)!=0x80)return -1;
		if(c==0xf0&&s[1]<0x90)return -1;
		if(c==0xf4&&s[1]>=0x90)return -1;
		*codepoint=((c&7)<<18)|((s[1]&0x3f)<<12)|((s[2]&0x3f)<<6)|(s[3]&0x3f),*used=4;
		return 0;
	}
	return -1;
}

static size_t utf8_encode(uint32_t c,unsigned char*out){
	if(c<0x80){
		out[0]=c;
		return 1;
	}
	if(c<0x800){
		out[0]=0xc0|(c>>6),out[1]=0x80|(c&0x3f);
		return 2;
	}
	if(c<0x10000){
		out[0]=0xe0|(c>>12),out[1]=0x80|((c>>6)&0x3f),out[2]=0x80|(c&0x3f);
		return 3;
	}
	out[0]=0xf0|(c>>18),out[1]=0x80|((c>>12)&0x3f);
	out[2]=0x80|((c>>6)&0x3f),out[3]=0x80|(c&0x3f);
	return 4;
}

static int read_utf16le(const unsigned char*s,size_t left,uint32_t*codepoint,size_t*used){
	uint32_t first,second;
	if(left<2)return -2;
	first=s[0]|((uint32_t)s[1]<<8);
	if(first>=0xd800&&first<=0xdbff){
		if(left<4)return -2;
		second=s[2]|((uint32_t)s[3]<<8);
		if(second<0xdc00||second>0xdfff)return -1;
		*codepoint=0x10000+((first-0xd800)<<10)+(second-0xdc00),*used=4;
		return 0;
	}
	if(first>=0xdc00&&first<=0xdfff)return -1;
	*codepoint=first,*used=2;
	return 0;
}

size_t iconv(
	iconv_t conversion,char**in,size_t*in_left,char**out,size_t*out_left
){
	unsigned char*input,*output;
	if(!conversion||conversion==(iconv_t)-1){
		errno=EBADF;
		return (size_t)-1;
	}
	if(!in||!*in)return 0;
	if(!in_left||!out||!*out||!out_left){
		errno=EINVAL;
		return (size_t)-1;
	}
	input=(unsigned char*)*in,output=(unsigned char*)*out;
	while(*in_left>0){
		uint32_t codepoint;
		size_t used,needed;
		unsigned char encoded[4];
		int status=0;
		switch(conversion->kind){
		case CONVERSION_LATIN1_TO_UTF8:
			codepoint=input[0],used=1;
			needed=utf8_encode(codepoint,encoded);
			if(*out_left<needed){errno=E2BIG;return (size_t)-1;}
			memcpy(output,encoded,needed);
		break;
		case CONVERSION_UTF16LE_TO_UTF8:
			status=read_utf16le(input,*in_left,&codepoint,&used);
			if(status==-2){errno=EINVAL;return (size_t)-1;}
			if(status<0){errno=EILSEQ;return (size_t)-1;}
			needed=utf8_encode(codepoint,encoded);
			if(*out_left<needed){errno=E2BIG;return (size_t)-1;}
			memcpy(output,encoded,needed);
		break;
		default:
			status=utf8_decode(input,*in_left,&codepoint,&used);
			if(status==-2){errno=EINVAL;return (size_t)-1;}
			if(status<0){errno=EILSEQ;return (size_t)-1;}
			if(conversion->kind==CONVERSION_UTF8_TO_LATIN1){
				if(codepoint>0xff){errno=EILSEQ;return (size_t)-1;}
				if(*out_left<1){errno=E2BIG;return (size_t)-1;}
				output[0]=codepoint,needed=1;
			}else{
				if(codepoint>0xffff){
					uint32_t value=codepoint-0x10000;
					needed=4;
					if(*out_left<needed){errno=E2BIG;return (size_t)-1;}
					output[0]=(0xd800|(value>>10))&0xff;
					output[1]=(0xd800|(value>>10))>>8;
					output[2]=(0xdc00|(value&0x3ff))&0xff;
					output[3]=(0xdc00|(value&0x3ff))>>8;
				}else{
					needed=2;
					if(*out_left<needed){errno=E2BIG;return (size_t)-1;}
					output[0]=codepoint&0xff,output[1]=codepoint>>8;
				}
			}
		}
		input+=used,*in_left-=used;
		output+=needed,*out_left-=needed;
	}
	*in=(char*)input,*out=(char*)output;
	return 0;
}
