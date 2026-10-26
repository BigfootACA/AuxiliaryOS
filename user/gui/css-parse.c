/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"css-private.h"
#include<ctype.h>
#include<errno.h>
#include<math.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>

typedef struct css_parser{
	const char*text;
	size_t length,position;
	aux_css_sheet*sheet;
	aux_css_diag*diag;
	size_t declarations;
}css_parser;

static const struct{
	const char*name;
	css_prop prop;
}css_props[]={
	{"background-color",CSS_PROP_BG_COLOR},{"background-opacity",CSS_PROP_BG_OPA},
	{"color",CSS_PROP_TEXT_COLOR},{"opacity",CSS_PROP_OPA},{"text-opacity",CSS_PROP_TEXT_OPA},
	{"text-align",CSS_PROP_TEXT_ALIGN},{"text-decoration",CSS_PROP_TEXT_DECOR},
	{"line-height",CSS_PROP_LINE_HEIGHT},{"letter-spacing",CSS_PROP_LETTER_SPACE},
	{"width",CSS_PROP_WIDTH},{"height",CSS_PROP_HEIGHT},
	{"min-width",CSS_PROP_MIN_WIDTH},{"max-width",CSS_PROP_MAX_WIDTH},
	{"min-height",CSS_PROP_MIN_HEIGHT},{"max-height",CSS_PROP_MAX_HEIGHT},
	{"padding-top",CSS_PROP_PAD_TOP},{"padding-bottom",CSS_PROP_PAD_BOTTOM},
	{"padding-left",CSS_PROP_PAD_LEFT},{"padding-right",CSS_PROP_PAD_RIGHT},
	{"padding-row",CSS_PROP_PAD_ROW},{"padding-column",CSS_PROP_PAD_COLUMN},
	{"margin-top",CSS_PROP_MARGIN_TOP},{"margin-bottom",CSS_PROP_MARGIN_BOTTOM},
	{"margin-left",CSS_PROP_MARGIN_LEFT},{"margin-right",CSS_PROP_MARGIN_RIGHT},
	{"radius",CSS_PROP_RADIUS},{"border-width",CSS_PROP_BORDER_WIDTH},
	{"border-color",CSS_PROP_BORDER_COLOR},{"border-opacity",CSS_PROP_BORDER_OPA},
	{"border-side",CSS_PROP_BORDER_SIDE},{"outline-width",CSS_PROP_OUTLINE_WIDTH},
	{"outline-color",CSS_PROP_OUTLINE_COLOR},{"outline-opacity",CSS_PROP_OUTLINE_OPA},
	{"outline-pad",CSS_PROP_OUTLINE_PAD},{"shadow-width",CSS_PROP_SHADOW_WIDTH},
	{"shadow-color",CSS_PROP_SHADOW_COLOR},{"shadow-opacity",CSS_PROP_SHADOW_OPA},
	{"shadow-offset-x",CSS_PROP_SHADOW_OFFSET_X},{"shadow-offset-y",CSS_PROP_SHADOW_OFFSET_Y},
	{"shadow-spread",CSS_PROP_SHADOW_SPREAD},{"font-size",CSS_PROP_FONT_SIZE},
	{"font-family",CSS_PROP_FONT_MONO},{"transform-scale",CSS_PROP_TRANSFORM_SCALE},
	{"transform-rotation",CSS_PROP_TRANSFORM_ROTATION},
	{"transform-width",CSS_PROP_TRANSFORM_WIDTH},{"transform-height",CSS_PROP_TRANSFORM_HEIGHT},
	{"transition",CSS_PROP_TRANSITION},
};

static void css_location(
	const char*text,size_t length,size_t at,unsigned*line,unsigned*column
){
	unsigned result_line=1,result_column=1;
	if(at>length)at=length;
	for(size_t index=0;index<at;index++){
		if(text[index]=='\n')result_line++,result_column=1;
		else result_column++;
	}
	*line=result_line;*column=result_column;
}

static void css_diag_text(
	const char*text,size_t length,size_t at,const char*path,int error,
	const char*message,aux_css_diag*diag
){
	if(!diag)return;
	css_location(text,length,at,&diag->line,&diag->column);
	diag->error=error;
	snprintf(diag->path,sizeof(diag->path),"%s",path?path:"");
	if(message)snprintf(diag->message,sizeof(diag->message),"%s",message);
	else snprintf(diag->message,sizeof(diag->message),"%s",strerror(error));
}

static void css_diag_set(css_parser*p,size_t at,int error,const char*message){
	if(!p||!p->diag)return;
	css_diag_text(
		p->text,p->length,at,p->sheet?p->sheet->path:NULL,error,message,p->diag
	);
}

static void css_diag_path(css_parser*p,const char*path){
	if(!p->diag)return;
	if(!path)path="";
	snprintf(p->diag->path,sizeof(p->diag->path),"%s",path);
	p->diag->error=0;
	p->diag->line=p->diag->column=0;
	p->diag->message[0]=0;
}

static bool css_ident_char(char c){
	return isalnum((unsigned char)c)||c=='_'||c=='-';
}

static int css_hex(char c);

static char css_peek(const css_parser*p,size_t offset){
	return p->position+offset<p->length?p->text[p->position+offset]:0;
}

static int css_skip_space(css_parser*p,bool*had_space){
	bool space=false;
	for(;;){
		while(p->position<p->length&&isspace((unsigned char)p->text[p->position])){
			p->position++;space=true;
		}
		if(css_peek(p,0)!='/'||css_peek(p,1)!='*')break;
		p->position+=2;
		while(p->position+1<p->length&&
			(p->text[p->position]!='*'||p->text[p->position+1]!='/'))p->position++;
		if(p->position+1>=p->length){errno=EINVAL;return -1;}
		p->position+=2;space=true;
	}
	if(had_space)*had_space=space;
	return 0;
}

static int css_read_escape(const char**at,char*out){
	const char*p=*at;
	unsigned value=0,digits=0;
	if(!*p){errno=EINVAL;return -1;}
	while(digits<6&&css_hex(*p)>=0){
		value=value*16U+(unsigned)css_hex(*p++);
		digits++;
	}
	if(digits){
		if(*p=='\r'&&p[1]=='\n')p+=2;
		else if(isspace((unsigned char)*p))p++;
		if(!value||value>0x7f){errno=ENOTSUP;return -1;}
		*out=(char)value;
	}else if(*p=='\r'||*p=='\n'||*p=='\f'){errno=EINVAL;return -1;}
	else *out=*p++;
	*at=p;
	return 0;
}

static int css_read_ident_at(const char**at,char*out,size_t size){
	const char*p=*at;
	size_t used=0;
	while(*p&&(css_ident_char(*p)||*p=='\\')){
		if(used+1>=size){errno=ENAMETOOLONG;return -1;}
		if(*p=='\\'){
			p++;
			if(css_read_escape(&p,&out[used++])<0)return -1;
		}else out[used++]=*p++;
	}
	out[used]=0;
	*at=p;
	return used?0:-1;
}

static int css_read_ident(css_parser*p,char*out,size_t size){
	const char*at=p->text+p->position;
	int result=css_read_ident_at(&at,out,size);
	if(result==0)p->position=(size_t)(at-p->text);
	return result;
}

static int css_skip_block(css_parser*p){
	unsigned depth=0;
	char quote=0;
	bool comment=false;
	if(p->position>=p->length||p->text[p->position]!='{'){errno=EINVAL;return -1;}
	while(p->position<p->length){
		char c=p->text[p->position++];
		if(comment){
			if(c=='*'&&css_peek(p,0)=='/')p->position++,comment=false;
			continue;
		}
		if(quote){
			if(c=='\\'&&p->position<p->length)p->position++;
			else if(c==quote)quote=0;
			continue;
		}
		if(c=='/'&&css_peek(p,0)=='*'){p->position++,comment=true;continue;}
		if(c=='\''||c=='"'){quote=c;continue;}
		if(c=='{')depth++;
		else if(c=='}'&&!--depth)return 0;
	}
	errno=EINVAL;return -1;
}

static int css_skip_at_rule(css_parser*p){
	char quote=0;
	bool comment=false;
	while(p->position<p->length){
		char c=p->text[p->position];
		if(comment){
			p->position++;
			if(c=='*'&&css_peek(p,0)=='/')p->position++,comment=false;
			continue;
		}
		if(quote){
			p->position++;
			if(c=='\\'&&p->position<p->length)p->position++;
			else if(c==quote)quote=0;
			continue;
		}
		if(c=='/'&&css_peek(p,1)=='*'){p->position+=2;comment=true;continue;}
		if(c=='\''||c=='"'){quote=c;p->position++;continue;}
		if(c=='{')return css_skip_block(p);
		if(c==';'){p->position++;return 0;}
		p->position++;
	}
	errno=EINVAL;
	return -1;
}

static int css_skip_declaration(css_parser*p){
	unsigned parens=0;
	char quote=0;
	bool comment=false;
	while(p->position<p->length){
		char c=p->text[p->position];
		if(comment){
			p->position++;
			if(c=='*'&&css_peek(p,0)=='/')p->position++,comment=false;
			continue;
		}
		if(quote){
			p->position++;
			if(c=='\\'&&p->position<p->length)p->position++;
			else if(c==quote)quote=0;
			continue;
		}
		if(c=='/'&&css_peek(p,1)=='*'){p->position+=2;comment=true;continue;}
		if(c=='\''||c=='"'){quote=c;p->position++;continue;}
		if(c=='(')parens++;
		else if(c==')'&&parens)parens--;
		else if(!parens&&c==';'){p->position++;return 0;}
		else if(!parens&&c=='}')return 0;
		p->position++;
	}
	errno=EINVAL;
	return -1;
}

static int css_read_raw(css_parser*p,char*out,size_t size){
	size_t used=0;
	unsigned parens=0;
	char quote=0;
	bool comment=false;
	while(p->position<p->length){
		char c=p->text[p->position];
		if(comment){
			p->position++;
			if(c=='*'&&css_peek(p,0)=='/')p->position++,comment=false;
			continue;
		}
		if(quote){
			p->position++;
			if(used+1>=size){errno=EOVERFLOW;return -1;}
			out[used++]=c;
			if(c=='\\'&&p->position<p->length){
				if(used+1>=size){errno=EOVERFLOW;return -1;}
				out[used++]=p->text[p->position++];
			}else if(c==quote)quote=0;
			continue;
		}
		if(c=='/'&&css_peek(p,1)=='*'){p->position+=2;comment=true;continue;}
		if(c=='\''||c=='"'){quote=c;p->position++;if(used+1>=size){errno=EOVERFLOW;return -1;}out[used++]=c;continue;}
		if(c=='(')parens++;
		else if(c==')'&&parens)parens--;
		if(!parens&&(c==';'||c=='}')){
			out[used]=0;
			return 0;
		}
		p->position++;
		if(used+1>=size){errno=EOVERFLOW;return -1;}
		out[used++]=c;
	}
	errno=EINVAL;return -1;
}

static char*css_trim(char*text){
	while(*text&&isspace((unsigned char)*text))text++;
	char*end=text+strlen(text);
	while(end>text&&isspace((unsigned char)end[-1]))end--;
	*end=0;
	return text;
}

static int css_hex(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static void css_warn(css_parser*p,size_t at,const char*message){
	unsigned line,column;
	size_t index;
	if(!p||!p->sheet)return;
	index=p->sheet->warnings++;
	css_location(p->text,p->length,at,&line,&column);
	if(index<AUX_CSS_WARNING_MAX)
		css_diag_text(
			p->text,p->length,at,p->sheet->path,0,message,
			&p->sheet->warning[index]
		);
	fprintf(stderr,"%s:%u:%u: warning: %s\n",p->sheet->path,line,column,message);
}

static int css_color_number(const char**at,double*number,char*unit){
	const char*start=*at;
	char*end;
	while(isspace((unsigned char)*start))start++;
	errno=0;
	*number=strtod(start,&end);
	if(errno||end==start||!(*number>=0)||*number>1000000.0){errno=EINVAL;return -1;}
	if(*end=='%')*unit='%',end++;
	else *unit=0;
	*at=end;
	return 0;
}

static int css_rgb_channel(const char**at,uint8_t*channel){
	double number;
	char unit;
	if(css_color_number(at,&number,&unit)<0)return -1;
	if(unit=='%'){
		if(number>100.0){errno=EINVAL;return -1;}
		*channel=(uint8_t)(number*255.0/100.0+0.5);
	}else{
		if(number>255.0){errno=EINVAL;return -1;}
		*channel=(uint8_t)(number+0.5);
	}
	return 0;
}

static int css_rgb_alpha(const char**at,uint8_t*alpha){
	double number;
	char unit;
	if(css_color_number(at,&number,&unit)<0)return -1;
	if(unit=='%'){
		if(number>100.0){errno=EINVAL;return -1;}
		number=number*255.0/100.0;
	}else if(number<=1.0)number*=255.0;
	else if(number>255.0||number!=(double)(unsigned)number){errno=EINVAL;return -1;}
	*alpha=(uint8_t)(number+0.5);
	return 0;
}

static int css_rgb_modern(const char*inside,uint8_t channels[4]){
	const char*at=inside;
	for(unsigned index=0;index<3;index++){
		while(isspace((unsigned char)*at))at++;
		if(css_rgb_channel(&at,&channels[index])<0)return -1;
		if(index<2&&!isspace((unsigned char)*at))return -1;
	}
	while(isspace((unsigned char)*at))at++;
	if(*at=='/'){
		at++;
		while(isspace((unsigned char)*at))at++;
		if(!*at||css_rgb_alpha(&at,&channels[3])<0)return -1;
	}
	while(isspace((unsigned char)*at))at++;
	return *at?-1:0;
}

static int css_rgb_legacy(const char*inside,uint8_t channels[4]){
	const char*at=inside;
	unsigned count=0;
	for(;;){
		while(isspace((unsigned char)*at))at++;
		if(count>=4||(count<3?css_rgb_channel(&at,&channels[count]):
			css_rgb_alpha(&at,&channels[count]))<0)return -1;
		count++;
		while(isspace((unsigned char)*at))at++;
		if(!*at)break;
		if(*at++!=',')return -1;
	}
	return count<3?-1:0;
}

int css_value_color(const char*text,size_t length,css_value*value){
	char buffer[64];
	if(!text||!value||!length||length>=sizeof(buffer)){errno=EINVAL;return -1;}
	memcpy(buffer,text,length);buffer[length]=0;
	char*clean=css_trim(buffer);
	size_t len=strlen(clean);
	*value=(css_value){.alpha=255};
	if(clean[0]=='#'){
		if(len==4||len==5){
			for(unsigned index=1;index<len;index++){
				int digit=css_hex(clean[index]);
				if(digit<0){errno=EINVAL;return -1;}
				buffer[index]=(char)(digit*17);
			}
			value->red=(uint8_t)buffer[1],value->green=(uint8_t)buffer[2];
			value->blue=(uint8_t)buffer[3];
			if(len==5)value->alpha=(uint8_t)buffer[4];
			return 0;
		}
		if(len!=7&&len!=9){errno=EINVAL;return -1;}
		for(unsigned index=1;index<len;index+=2){
			int high=css_hex(clean[index]),low=css_hex(clean[index+1]);
			if(high<0||low<0){errno=EINVAL;return -1;}
			buffer[index]=(char)(high*16+low);
		}
		value->red=(uint8_t)buffer[1],value->green=(uint8_t)buffer[3],value->blue=(uint8_t)buffer[5];
		if(len==9)value->alpha=(uint8_t)buffer[7];
		return 0;
	}
	if(!strncasecmp(clean,"rgb(",4)||!strncasecmp(clean,"rgba(",5)){
		char*open=strchr(clean,'('),*close=strrchr(clean,')');
		uint8_t channels[4]={0,0,0,255};
		if(!open||!close||close<open||(open-clean!=3&&open-clean!=4)){
			errno=EINVAL;return -1;
		}
		for(char*tail=close+1;*tail;tail++)
			if(!isspace((unsigned char)*tail)){errno=EINVAL;return -1;}
		*close=0;
		if((strchr(open+1,',')?css_rgb_legacy:css_rgb_modern)(
			open+1,channels)<0)return -1;
		value->red=channels[0],value->green=channels[1];
		value->blue=channels[2],value->alpha=channels[3];
		return 0;
	}
	if(!strcasecmp(clean,"transparent")){value->red=value->green=value->blue=value->alpha=0;return 0;}
	if(!strcasecmp(clean,"black")){value->red=value->green=value->blue=0;return 0;}
	if(!strcasecmp(clean,"white")){value->red=value->green=value->blue=255;return 0;}
	if(!strcasecmp(clean,"red")){value->red=255,value->green=value->blue=0;return 0;}
	if(!strcasecmp(clean,"green")){value->red=0,value->green=128,value->blue=0;return 0;}
	if(!strcasecmp(clean,"blue")){value->red=0,value->green=value->blue=255;return 0;}
	errno=EINVAL;return -1;
}

int css_value_size(const char*text,size_t length,css_value*value){
	char buffer[64];
	char*end;
	if(!text||!value||!length||length>=sizeof(buffer)){errno=EINVAL;return -1;}
	memcpy(buffer,text,length);buffer[length]=0;
	char*clean=css_trim(buffer);
	*value=(css_value){.alpha=255,.unit=CSS_UNIT_PX};
	if(!strcmp(clean,"auto")){value->unit=CSS_UNIT_AUTO;return 0;}
	if(!strcmp(clean,"content")){value->unit=CSS_UNIT_CONTENT;return 0;}
	errno=0;
	long number=strtol(clean,&end,10);
	if(errno||end==clean||number<0||number>1000000){errno=EINVAL;return -1;}
	if(!*end||!strcmp(end,"px"))value->unit=CSS_UNIT_PX;
	else if(!strcmp(end,"%"))value->unit=CSS_UNIT_PCT;
	else{errno=EINVAL;return -1;}
	value->num=(int32_t)number;
	return 0;
}

int css_value_opa(const char*text,size_t length,css_value*value){
	char buffer[32];
	char*end;
	if(!text||!value||!length||length>=sizeof(buffer)){errno=EINVAL;return -1;}
	memcpy(buffer,text,length);buffer[length]=0;
	char*clean=css_trim(buffer);
	errno=0;
	long number=strtol(clean,&end,10);
	if(errno||end==clean||number<0){errno=EINVAL;return -1;}
	if(!*end){
		if(number>255)number=255;
	}else if(!strcmp(end,"%")){
		if(number>100){errno=EINVAL;return -1;}
		number=(number*255+50)/100;
	}else{errno=EINVAL;return -1;}
	value->num=(int32_t)number;
	return 0;
}

bool css_value_equal(const css_value*first,const css_value*second){
	return !memcmp(first,second,sizeof(*first));
}

css_prop css_prop_from_name(const char*name,size_t length){
	for(size_t index=0;index<sizeof(css_props)/sizeof(css_props[0]);index++)
		if(strlen(css_props[index].name)==length&&!strncasecmp(css_props[index].name,name,length))
			return css_props[index].prop;
	return CSS_PROP_NONE;
}

const char*css_prop_name(css_prop prop){
	for(size_t index=0;index<sizeof(css_props)/sizeof(css_props[0]);index++)
		if(css_props[index].prop==prop)return css_props[index].name;
	return "unknown";
}

static const char*css_token_value(css_parser*p,const char*name){
	for(size_t index=0;index<p->sheet->token_count;index++)
		if(!strcmp(p->sheet->tokens[index].name,name))return p->sheet->tokens[index].value;
	return NULL;
}

static const char*css_matching_paren(const char*text){
	unsigned depth=1;
	char quote=0;
	for(;*text;text++){
		if(quote){
			if(*text=='\\'&&text[1])text++;
			else if(*text==quote)quote=0;
		}else if(*text=='\''||*text=='"')quote=*text;
		else if(*text=='(')depth++;
		else if(*text==')'&&!--depth)return text;
	}
	return NULL;
}

static const char*css_var_at(const char*input){
	char quote=0;
	for(;*input;input++){
		if(quote){
			if(*input=='\\'&&input[1])input++;
			else if(*input==quote)quote=0;
		}else if(*input=='\''||*input=='"')quote=*input;
		else if(!strncasecmp(input,"var(",4))return input;
	}
	return NULL;
}

static int css_expand_vars(
	css_parser*p,const char*input,char*out,size_t out_size,unsigned depth
){
	size_t used=0;
	if(depth>8U){errno=ELOOP;return -1;}
	while(*input){
		const char*at=css_var_at(input);
		if(!at){
			size_t length=strlen(input);
			if(used+length+1>out_size){errno=EOVERFLOW;return -1;}
			memcpy(out+used,input,length+1);
			return 0;
		}
		size_t prefix=(size_t)(at-input);
		if(used+prefix+1>out_size){errno=EOVERFLOW;return -1;}
		memcpy(out+used,input,prefix);used+=prefix;
		const char*close=css_matching_paren(at+4);
		if(!close){errno=EINVAL;return -1;}
		char inside[AUX_CSS_TOKEN_VALUE_MAX];
		size_t length=(size_t)(close-(at+4));
		if(length>=sizeof(inside)){errno=EOVERFLOW;return -1;}
		memcpy(inside,at+4,length);inside[length]=0;
		char*name=css_trim(inside);
		char*fallback=strchr(name,',');
		if(fallback)*fallback++=0;
		if(name[0]!='-'||name[1]!='-'){errno=ENOTSUP;return -1;}
		name+=2;
		const char*value=css_token_value(p,name);
		if(!value){
			if(!fallback){errno=ENOENT;return -1;}
			value=css_trim(fallback);
		}
		char expanded[AUX_CSS_TOKEN_VALUE_MAX*2U];
		if(css_expand_vars(p,value,expanded,sizeof(expanded),depth+1)<0)return -1;
		size_t value_length=strlen(expanded);
		if(used+value_length+1>out_size){errno=EOVERFLOW;return -1;}
		memcpy(out+used,expanded,value_length);used+=value_length;
		input=close+1;
	}
	out[used]=0;
	return 0;
}

/* Tokens are collected first, so a later :root can still be used by earlier rules. */
static int css_collect_tokens(css_parser*p){
	p->position=0;
	while(p->position<p->length){
		if(css_skip_space(p,NULL)<0)return -1;
		if(p->position>=p->length)break;
		if(p->text[p->position]=='@'){
			if(css_skip_at_rule(p)<0)return -1;
			continue;
		}
		if(!strncmp(p->text+p->position,":root",5)&&
			(p->position+5>=p->length||!css_ident_char(p->text[p->position+5]))){
			p->position+=5;
			if(css_skip_space(p,NULL)<0||p->position>=p->length||p->text[p->position]!='{'){
				errno=EINVAL;return -1;
			}
			p->position++;
			for(;;){
				if(css_skip_space(p,NULL)<0)return -1;
				if(p->position>=p->length){errno=EINVAL;return -1;}
				if(p->text[p->position]=='}'){p->position++;break;}
				if(p->text[p->position]==';'){p->position++;continue;}
				if(p->text[p->position]!='-'||css_peek(p,1)!='-'){
					size_t skipped_at=p->position;
					css_warn(p,skipped_at,"custom properties are only allowed in :root");
					if(css_skip_declaration(p)<0)return -1;
					continue;
				}
				p->position+=2;
				char name[AUX_CSS_TOKEN_NAME_MAX],value[AUX_CSS_TOKEN_VALUE_MAX];
				if(css_read_ident(p,name,sizeof(name))<0)return -1;
				if(css_skip_space(p,NULL)<0||p->position>=p->length||p->text[p->position]!=':'){
					errno=EINVAL;return -1;
				}
				p->position++;
				if(css_read_raw(p,value,sizeof(value))<0)return -1;
				char*clean=css_trim(value);
				size_t index;
				for(index=0;index<p->sheet->token_count;index++)
					if(!strcmp(p->sheet->tokens[index].name,name))break;
				if(index==p->sheet->token_count){
					if(p->sheet->token_count>=AUX_CSS_MAX_TOKENS){errno=E2BIG;return -1;}
					p->sheet->token_count++;
				}
				snprintf(p->sheet->tokens[index].name,sizeof(p->sheet->tokens[index].name),"%s",name);
				snprintf(p->sheet->tokens[index].value,sizeof(p->sheet->tokens[index].value),"%s",clean);
				if(p->position<p->length&&p->text[p->position]==';')p->position++;
			}
			continue;
		}
		while(p->position<p->length&&p->text[p->position]!='{')p->position++;
		if(p->position>=p->length){errno=EINVAL;return -1;}
		if(css_skip_block(p)<0)return -1;
	}
	for(size_t index=0;index<p->sheet->token_count;index++){
		char expanded[AUX_CSS_TOKEN_VALUE_MAX*2U];
		if(css_expand_vars(p,p->sheet->tokens[index].value,expanded,sizeof(expanded),0)<0)return -1;
		snprintf(
			p->sheet->tokens[index].value,
			sizeof(p->sheet->tokens[index].value),"%s",css_trim(expanded)
		);
	}
	p->position=0;
	return 0;
}

static int css_state_name(const char*name,uint8_t*state){
	if(!strcmp(name,"pressed"))*state=CSS_STATE_PRESSED;
	else if(!strcmp(name,"checked"))*state=CSS_STATE_CHECKED;
	else if(!strcmp(name,"focused"))*state=CSS_STATE_FOCUSED;
	else if(!strcmp(name,"disabled"))*state=CSS_STATE_DISABLED;
	else{errno=ENOTSUP;return -1;}
	return 0;
}

static int css_part_name(const char*name,uint8_t*part){
	if(!strcmp(name,"main"))*part=CSS_PART_MAIN;
	else if(!strcmp(name,"indicator"))*part=CSS_PART_INDICATOR;
	else if(!strcmp(name,"knob"))*part=CSS_PART_KNOB;
	else if(!strcmp(name,"scrollbar"))*part=CSS_PART_SCROLLBAR;
	else if(!strcmp(name,"selected"))*part=CSS_PART_SELECTED;
	else if(!strcmp(name,"cursor"))*part=CSS_PART_CURSOR;
	else if(!strcmp(name,"items"))*part=CSS_PART_ITEMS;
	else if(!strcmp(name,"placeholder"))*part=CSS_PART_PLACEHOLDER;
	else{errno=ENOTSUP;return -1;}
	return 0;
}

static int css_parse_compound(const char**at,css_compound*compound){
	const char*p=*at;
	bool any=false;
	*compound=(css_compound){0};
	if(*p=='*'){compound->universal=1;p++;any=true;}
	else if(css_ident_char(*p)||*p=='\\'){
		if(css_read_ident_at(&p,compound->type,sizeof(compound->type))<0)return -1;
		any=true;
	}
	while(*p=='.'||*p=='#'||*p==':'){
		char kind=*p++;any=true;
		if(kind==':'&&*p==':')p++,kind='p';
		char name[64];
		if(css_read_ident_at(&p,name,sizeof(name))<0){errno=EINVAL;return -1;}
		if(kind=='.'){
			if(compound->class_count>=AUX_CSS_MAX_CLASSES){errno=E2BIG;return -1;}
			if(strlen(name)>=sizeof(compound->classes[0])){errno=ENAMETOOLONG;return -1;}
			memcpy(
				compound->classes[compound->class_count],name,strlen(name)+1
			);
			compound->class_count++;
		}else if(kind=='#'){
			if(compound->id[0]){errno=EINVAL;return -1;}
			snprintf(compound->id,sizeof(compound->id),"%s",name);
		}else if(kind==':'){
			uint8_t state;
			if(css_state_name(name,&state)<0)return -1;
			compound->states|=(uint8_t)state;
		}else{
			uint8_t part;
			if(compound->part){errno=ENOTSUP;return -1;}
			if(css_part_name(name,&part)<0)return -1;
			compound->part=(uint8_t)(part+1U);
		}
	}
	*at=p;
	return any?0:-1;
}

static int css_parse_selector(const char*text,css_selector*selector){
	const char*p=text;
	*selector=(css_selector){0};
	for(;;){
		while(*p&&isspace((unsigned char)*p))p++;
		if(!*p)break;
		if(selector->count>=AUX_CSS_MAX_COMPOUNDS){errno=E2BIG;return -1;}
		css_compound*compound=&selector->compounds[selector->count];
		if(css_parse_compound(&p,compound)<0)return -1;
		if(compound->id[0])selector->ids++;
		if(compound->type[0])selector->types++;
		if(compound->part)selector->types++;
		selector->classes=(uint8_t)(selector->classes+compound->class_count);
		uint8_t states=compound->states;
		while(states)selector->classes+=(uint8_t)(states&1U),states>>=1U;
		selector->count++;
		if(*p&&!isspace((unsigned char)*p)){
			errno=strchr(">+~[|",*p)?ENOTSUP:EINVAL;
			return -1;
		}
	}
	for(unsigned index=0;index+1<selector->count;index++)
		if(selector->compounds[index].states||selector->compounds[index].part){
			errno=ENOTSUP;
			return -1;
		}
	return selector->count?0:-1;
}

static int css_parse_selectors(const char*text,css_rule*rule){
	const char*start=text;
	for(;;){
		const char*comma=strchr(start,',');
		char buffer[AUX_CSS_SELECTOR_MAX];
		size_t length=comma?(size_t)(comma-start):strlen(start);
		if(!length){errno=EINVAL;return -1;}
		if(length>=sizeof(buffer)){errno=E2BIG;return -1;}
		memcpy(buffer,start,length);buffer[length]=0;
		char*clean=css_trim(buffer);
		if(rule->selector_count>=AUX_CSS_MAX_SELECTORS){errno=E2BIG;return -1;}
		if(css_parse_selector(clean,&rule->selectors[rule->selector_count])<0)return -1;
		rule->selector_count++;
		if(!comma)break;
		start=comma+1;
	}
	return 0;
}

static int css_rule_add_decl(css_parser*p,css_rule*rule,css_prop prop,const css_value*value){
	if(p->declarations>=AUX_CSS_MAX_DECLS||rule->decl_count>=65536U){errno=E2BIG;return -1;}
	if(rule->decl_count==rule->decl_capacity){
		size_t capacity=rule->decl_capacity?rule->decl_capacity*2U:16U;
		css_decl*next=realloc(rule->decls,capacity*sizeof(*next));
		if(!next){errno=ENOMEM;return -1;}
		rule->decls=next;rule->decl_capacity=capacity;
	}
	rule->decls[rule->decl_count++]=(css_decl){
		.prop=prop,.value=*value,.order=p->sheet->next_order++,
	};
	p->declarations++;
	return 0;
}

static bool css_is_color(css_prop prop){
	return prop==CSS_PROP_BG_COLOR||prop==CSS_PROP_TEXT_COLOR||
		prop==CSS_PROP_BORDER_COLOR||prop==CSS_PROP_OUTLINE_COLOR||
		prop==CSS_PROP_SHADOW_COLOR;
}

static bool css_is_opa(css_prop prop){
	return prop==CSS_PROP_BG_OPA||prop==CSS_PROP_OPA||prop==CSS_PROP_TEXT_OPA||
		prop==CSS_PROP_BORDER_OPA||prop==CSS_PROP_OUTLINE_OPA||
		prop==CSS_PROP_SHADOW_OPA;
}

static bool css_is_size(css_prop prop){
	return prop==CSS_PROP_WIDTH||prop==CSS_PROP_HEIGHT||
		prop==CSS_PROP_MIN_WIDTH||prop==CSS_PROP_MAX_WIDTH||
		prop==CSS_PROP_MIN_HEIGHT||prop==CSS_PROP_MAX_HEIGHT||
		prop==CSS_PROP_PAD_TOP||prop==CSS_PROP_PAD_BOTTOM||
		prop==CSS_PROP_PAD_LEFT||prop==CSS_PROP_PAD_RIGHT||
		prop==CSS_PROP_PAD_ROW||prop==CSS_PROP_PAD_COLUMN||
		prop==CSS_PROP_MARGIN_TOP||prop==CSS_PROP_MARGIN_BOTTOM||
		prop==CSS_PROP_MARGIN_LEFT||prop==CSS_PROP_MARGIN_RIGHT||
		prop==CSS_PROP_RADIUS||prop==CSS_PROP_BORDER_WIDTH||
		prop==CSS_PROP_OUTLINE_WIDTH||prop==CSS_PROP_OUTLINE_PAD||
		prop==CSS_PROP_SHADOW_WIDTH||prop==CSS_PROP_SHADOW_OFFSET_X||
		prop==CSS_PROP_SHADOW_OFFSET_Y||prop==CSS_PROP_SHADOW_SPREAD||
		prop==CSS_PROP_FONT_SIZE||prop==CSS_PROP_TRANSFORM_WIDTH||
		prop==CSS_PROP_TRANSFORM_HEIGHT;
}

static int css_duration(const char*text,uint32_t*result){
	const char*p=text;
	char*end;
	double milliseconds;
	if(!p||!*p){errno=EINVAL;return -1;}
	errno=0;
	milliseconds=strtod(p,&end);
	if(errno||end==p||!isfinite(milliseconds)||milliseconds<0){errno=EINVAL;return -1;}
	if(!strcmp(end,"s"))milliseconds*=1000.0;
	else if(strcmp(end,"ms")){errno=ENOTSUP;return -1;}
	if(milliseconds>(double)UINT32_MAX){errno=ERANGE;return -1;}
	*result=(uint32_t)(milliseconds+0.5);
	return 0;
}

static int css_transition(css_parser*p,const char*text,css_value*value){
	char buffer[512];
	char*tokens[4];
	unsigned token_count=0;
	if(strlen(text)>=sizeof(buffer)){errno=EOVERFLOW;return -1;}
	snprintf(buffer,sizeof(buffer),"%s",text);
	char*at=buffer;
	bool first=true;
	*value=(css_value){.alpha=255};
	while(*at){
		char*comma=strchr(at,',');
		if(comma)*comma=0;
		char*clean=css_trim(at);
		if(!strcmp(clean,"none"))return 0;
		token_count=0;
		while(*clean){
			while(*clean==' '||*clean=='\t')clean++;
			if(!*clean)break;
			if(token_count>=4){errno=E2BIG;return -1;}
			tokens[token_count++]=clean;
			while(*clean&&*clean!=' '&&*clean!='\t')clean++;
			if(*clean)*clean++=0;
		}
		if(token_count<2){errno=EINVAL;return -1;}
		uint32_t duration;
		if(css_duration(tokens[1],&duration)<0)return -1;
		if(first)value->duration=duration,first=false;
		else if(value->duration!=duration)
			css_warn(p,p->position,"transition durations differ, using the first");
		value->easing=CSS_EASE_OUT;
		if(token_count>2){
			uint32_t delay;
			const char*timing=tokens[2];
			if(!strcmp(timing,"linear"))value->easing=CSS_EASE_LINEAR;
			else if(!strcmp(timing,"ease"))value->easing=CSS_EASE_OUT;
			else if(!strcmp(timing,"ease-in"))value->easing=CSS_EASE_IN;
			else if(!strcmp(timing,"ease-out"))value->easing=CSS_EASE_OUT;
			else if(!strcmp(timing,"ease-in-out"))value->easing=CSS_EASE_IN_OUT;
			else if(!strcmp(timing,"step-start"))value->easing=CSS_EASE_STEP_START;
			else if(!strcmp(timing,"step-end"))value->easing=CSS_EASE_STEP_END;
			else if(css_duration(timing,&delay)==0)value->delay=delay;
			else{errno=EINVAL;return -1;}
		}
		if(token_count>3){
			uint32_t delay;
			if(css_duration(tokens[3],&delay)<0)return -1;
			value->delay=delay;
		}
		if(!strcmp(tokens[0],"all")){
			static const css_prop all[]={
				CSS_PROP_BG_COLOR,CSS_PROP_BG_OPA,CSS_PROP_TEXT_COLOR,
				CSS_PROP_RADIUS,CSS_PROP_BORDER_COLOR,CSS_PROP_BORDER_WIDTH,
				CSS_PROP_OUTLINE_COLOR,CSS_PROP_OUTLINE_WIDTH,
				CSS_PROP_SHADOW_COLOR,CSS_PROP_SHADOW_WIDTH,
			};
			for(size_t index=0;index<sizeof(all)/sizeof(all[0]);index++){
				if(value->transition_count>=AUX_CSS_MAX_TRANSITIONS){
					css_warn(p,p->position,"transition property array is full");
					break;
				}
				value->transitions[value->transition_count++]=all[index];
			}
		}else{
			css_prop prop=css_prop_from_name(tokens[0],strlen(tokens[0]));
			if(prop==CSS_PROP_NONE||prop==CSS_PROP_TRANSITION){errno=EINVAL;return -1;}
			if(value->transition_count>=AUX_CSS_MAX_TRANSITIONS){
				css_warn(p,p->position,"transition property array is full");
				break;
			}
			value->transitions[value->transition_count++]=prop;
		}
		if(!comma)break;
		at=comma+1;
	}
	return value->transition_count?0:-1;
}

static int css_parse_align(const char*text,css_value*value){
	if(!strcmp(text,"left"))value->align=LV_TEXT_ALIGN_LEFT;
	else if(!strcmp(text,"center"))value->align=LV_TEXT_ALIGN_CENTER;
	else if(!strcmp(text,"right"))value->align=LV_TEXT_ALIGN_RIGHT;
	else if(!strcmp(text,"auto"))value->align=LV_TEXT_ALIGN_AUTO;
	else{errno=EINVAL;return -1;}
	return 0;
}

static int css_parse_decor(const char*text,css_value*value){
	value->decor=0;
	char buffer[96];
	if(strlen(text)>=sizeof(buffer)){errno=EINVAL;return -1;}
	snprintf(buffer,sizeof(buffer),"%s",text);
	char*at=buffer;
	while(*at){
		while(isspace((unsigned char)*at))at++;
		if(!*at)break;
		char*end=at;
		while(*end&&!isspace((unsigned char)*end))end++;
		if(*end)*end++=0;
		if(!strcmp(at,"none"))value->decor=0;
		else if(!strcmp(at,"underline"))value->decor|=LV_TEXT_DECOR_UNDERLINE;
		else if(!strcmp(at,"strikethrough"))value->decor|=LV_TEXT_DECOR_STRIKETHROUGH;
		else{errno=EINVAL;return -1;}
		if(!end)break;
		at=end+1;
	}
	return 0;
}

static int css_parse_border_side(const char*text,css_value*value){
	value->border_side=0;
	char buffer[96];
	if(strlen(text)>=sizeof(buffer)){errno=EINVAL;return -1;}
	snprintf(buffer,sizeof(buffer),"%s",text);
	char*at=buffer;
	while(*at){
		while(isspace((unsigned char)*at))at++;
		if(!*at)break;
		char*end=at;
		while(*end&&!isspace((unsigned char)*end))end++;
		if(*end)*end++=0;
		if(!strcmp(at,"none"))value->border_side=LV_BORDER_SIDE_NONE;
		else if(!strcmp(at,"full"))value->border_side=LV_BORDER_SIDE_FULL;
		else if(!strcmp(at,"top"))value->border_side|=LV_BORDER_SIDE_TOP;
		else if(!strcmp(at,"bottom"))value->border_side|=LV_BORDER_SIDE_BOTTOM;
		else if(!strcmp(at,"left"))value->border_side|=LV_BORDER_SIDE_LEFT;
		else if(!strcmp(at,"right"))value->border_side|=LV_BORDER_SIDE_RIGHT;
		else{errno=EINVAL;return -1;}
		if(!end)break;
		at=end+1;
	}
	return 0;
}

static int32_t css_round_fixed(double number){
	return (int32_t)(number+(number<0?-0.5:0.5));
}

static int css_parse_scale(const char*text,css_value*value){
	char*end;
	double number;
	errno=0;
	number=strtod(text,&end);
	if(errno||end==text||!isfinite(number)){errno=EINVAL;return -1;}
	if(*end=='%'){
		if(end[1]){errno=EINVAL;return -1;}
		number/=100.0;
	}else if(*end){errno=EINVAL;return -1;}
	if(!(number>0)||number>128.0){errno=ERANGE;return -1;}
	value->num=css_round_fixed(number*256.0);
	return 0;
}

static int css_parse_rotation(const char*text,css_value*value){
	char*end;
	double number,deci_degrees;
	errno=0;
	number=strtod(text,&end);
	if(errno||end==text||!isfinite(number)){errno=EINVAL;return -1;}
	if(!strcmp(end,"deg"))deci_degrees=number*10.0;
	else if(!strcmp(end,"rad"))deci_degrees=number*572.9577951308232;
	else if(!strcmp(end,"turn"))deci_degrees=number*3600.0;
	else if(!strcmp(end,"grad"))deci_degrees=number*9.0;
	else{errno=EINVAL;return -1;}
	if(deci_degrees< -32768.0||deci_degrees>32767.0){errno=ERANGE;return -1;}
	value->num=css_round_fixed(deci_degrees);
	return 0;
}

static int css_parse_value(css_parser*p,css_prop prop,const char*text,css_value*value){
	*value=(css_value){.alpha=255};
	if(css_is_color(prop)){
		if(css_value_color(text,strlen(text),value)<0)return -1;
	}else if(css_is_opa(prop)){
		if(css_value_opa(text,strlen(text),value)<0)return -1;
	}else if(css_is_size(prop)){
		if(css_value_size(text,strlen(text),value)<0)return -1;
		if(prop==CSS_PROP_FONT_SIZE&&(value->unit!=CSS_UNIT_PX||!value->num)){
			errno=ENOTSUP;
			return -1;
		}
	}else if(prop==CSS_PROP_TEXT_ALIGN){
		if(css_parse_align(text,value)<0)return -1;
	}else if(prop==CSS_PROP_TEXT_DECOR){
		if(css_parse_decor(text,value)<0)return -1;
	}else if(prop==CSS_PROP_BORDER_SIDE){
		if(css_parse_border_side(text,value)<0)return -1;
	}else if(prop==CSS_PROP_FONT_MONO){
		if(!strcmp(text,"mono")||!strcmp(text,"monospace"))value->num=1;
		else if(!strcmp(text,"sans")||!strcmp(text,"sans-serif"))value->num=0;
		else{errno=EINVAL;return -1;}
	}else if(prop==CSS_PROP_TRANSFORM_SCALE){
		if(css_parse_scale(text,value)<0)return -1;
	}else if(prop==CSS_PROP_TRANSFORM_ROTATION){
		if(css_parse_rotation(text,value)<0)return -1;
	}else if(prop==CSS_PROP_TRANSITION){
		if(css_transition(p,text,value)<0)return -1;
	}else{
		errno=EINVAL;return -1;
	}
	return 0;
}

static int css_parse_one_value(css_parser*p,css_rule*rule,css_prop prop,const char*text){
	css_value value;
	if(css_parse_value(p,prop,text,&value)<0)return -1;
	if(prop==CSS_PROP_TRANSITION&&!value.transition_count)return 0;
	return css_rule_add_decl(p,rule,prop,&value);
}

static int css_split_sizes(char*text,char*values[4],unsigned*count){
	unsigned used=0;
	char*at=text;
	while(*at){
		while(isspace((unsigned char)*at))at++;
		if(!*at)break;
		if(used>=4){errno=E2BIG;return -1;}
		values[used++]=at;
		while(*at&&!isspace((unsigned char)*at))at++;
		if(*at)*at++=0;
	}
	if(!used){errno=EINVAL;return -1;}
	*count=used;
	return 0;
}

static int css_parse_shorthand(
	css_parser*p,css_rule*rule,const char*name,const char*text
){
	css_prop sides[4];
	char*values[4],*expanded[4];
	unsigned count;
	if(!strcasecmp(name,"padding")){
		sides[0]=CSS_PROP_PAD_TOP,sides[1]=CSS_PROP_PAD_RIGHT;
		sides[2]=CSS_PROP_PAD_BOTTOM,sides[3]=CSS_PROP_PAD_LEFT;
	}else if(!strcasecmp(name,"margin")){
		sides[0]=CSS_PROP_MARGIN_TOP,sides[1]=CSS_PROP_MARGIN_RIGHT;
		sides[2]=CSS_PROP_MARGIN_BOTTOM,sides[3]=CSS_PROP_MARGIN_LEFT;
	}else if(!strcasecmp(name,"padding-horizontal")){
		css_value left,right;
		if(css_parse_value(p,CSS_PROP_PAD_LEFT,text,&left)<0||
			css_parse_value(p,CSS_PROP_PAD_RIGHT,text,&right)<0)return -1;
		if(css_rule_add_decl(p,rule,CSS_PROP_PAD_LEFT,&left)<0)return -1;
		return css_rule_add_decl(p,rule,CSS_PROP_PAD_RIGHT,&right);
	}else if(!strcasecmp(name,"padding-vertical")){
		css_value top,bottom;
		if(css_parse_value(p,CSS_PROP_PAD_TOP,text,&top)<0||
			css_parse_value(p,CSS_PROP_PAD_BOTTOM,text,&bottom)<0)return -1;
		if(css_rule_add_decl(p,rule,CSS_PROP_PAD_TOP,&top)<0)return -1;
		return css_rule_add_decl(p,rule,CSS_PROP_PAD_BOTTOM,&bottom);
	}else if(!strcasecmp(name,"margin-horizontal")){
		css_value left,right;
		if(css_parse_value(p,CSS_PROP_MARGIN_LEFT,text,&left)<0||
			css_parse_value(p,CSS_PROP_MARGIN_RIGHT,text,&right)<0)return -1;
		if(css_rule_add_decl(p,rule,CSS_PROP_MARGIN_LEFT,&left)<0)return -1;
		return css_rule_add_decl(p,rule,CSS_PROP_MARGIN_RIGHT,&right);
	}else if(!strcasecmp(name,"margin-vertical")){
		css_value top,bottom;
		if(css_parse_value(p,CSS_PROP_MARGIN_TOP,text,&top)<0||
			css_parse_value(p,CSS_PROP_MARGIN_BOTTOM,text,&bottom)<0)return -1;
		if(css_rule_add_decl(p,rule,CSS_PROP_MARGIN_TOP,&top)<0)return -1;
		return css_rule_add_decl(p,rule,CSS_PROP_MARGIN_BOTTOM,&bottom);
	}else return 1;
	char buffer[256];
	if(strlen(text)>=sizeof(buffer)){errno=EOVERFLOW;return -1;}
	snprintf(buffer,sizeof(buffer),"%s",text);
	if(css_split_sizes(buffer,values,&count)<0)return -1;
	if(count==1)expanded[0]=expanded[1]=expanded[2]=expanded[3]=values[0];
	else if(count==2){
		expanded[0]=expanded[2]=values[0];
		expanded[1]=expanded[3]=values[1];
	}else if(count==3){
		expanded[0]=values[0];
		expanded[1]=expanded[3]=values[1];
		expanded[2]=values[2];
	}else memcpy(expanded,values,sizeof(expanded));
	css_value parsed[4];
	for(unsigned index=0;index<4;index++)
		if(css_parse_value(p,sides[index],expanded[index],&parsed[index])<0)return -1;
	for(unsigned index=0;index<4;index++)
		if(css_rule_add_decl(p,rule,sides[index],&parsed[index])<0)return -1;
	return 0;
}

static char*css_important_at(char*raw){
	char quote=0;
	for(char*at=raw;*at;at++){
		if(quote){
			if(*at=='\\'&&at[1])at++;
			else if(*at==quote)quote=0;
		}else if(*at=='\''||*at=='"')quote=*at;
		else if(*at=='!'&&!strncasecmp(at,"!important",10)){
			char*tail=at+10;
			while(isspace((unsigned char)*tail))tail++;
			if(!*tail)return at;
		}
	}
	return NULL;
}

static int css_parse_declaration(css_parser*p,css_rule*rule){
	char name[64],*work,*raw,*expanded;
	size_t declaration=p->position;
	if(css_read_ident(p,name,sizeof(name))<0)return -1;
	if(css_skip_space(p,NULL)<0||p->position>=p->length||p->text[p->position]!=':'){
		errno=EINVAL;return -1;
	}
	p->position++;
	if(!(work=malloc(AUX_CSS_VALUE_MAX*2U)))return -1;
	raw=work;expanded=work+AUX_CSS_VALUE_MAX;
	if(css_read_raw(p,raw,AUX_CSS_VALUE_MAX)<0){free(work);return -1;}
	if(css_important_at(raw)){
		css_warn(p,declaration,"!important is not supported");
		free(work);
		return 0;
	}
	if(css_expand_vars(p,raw,expanded,AUX_CSS_VALUE_MAX,0)<0){
		free(work);return -1;
	}
	char*clean=css_trim(expanded);
	int shorthand=css_parse_shorthand(p,rule,name,clean);
	if(shorthand<=0){free(work);return shorthand<0?-1:0;}
	css_prop prop=css_prop_from_name(name,strlen(name));
	if(prop==CSS_PROP_NONE){
		css_warn(p,declaration,"unknown property");
		free(work);
		return 0;
	}
	int result=css_parse_one_value(p,rule,prop,clean);
	free(work);
	return result;
}

static int css_parse_rule(css_parser*p,css_rule*rule){
	char*selector_text;
	size_t used=0;
	if(css_skip_space(p,NULL)<0)return -1;
	size_t selector_start=p->position;
	if(!(selector_text=malloc(AUX_CSS_MAX_SELECTORS*AUX_CSS_SELECTOR_MAX+1U)))
		return -1;
	while(p->position<p->length&&p->text[p->position]!='{'){
		if(p->text[p->position]=='/'&&css_peek(p,1)=='*'){
			p->position+=2;
			while(p->position+1<p->length&&
				(p->text[p->position]!='*'||p->text[p->position+1]!='/'))p->position++;
			if(p->position+1>=p->length){errno=EINVAL;free(selector_text);return -1;}
			p->position+=2;
			if(used+1>=AUX_CSS_MAX_SELECTORS*AUX_CSS_SELECTOR_MAX+1U){
				errno=E2BIG;free(selector_text);return -1;
			}
			selector_text[used++]=' ';
			continue;
		}
		if(used+1>=AUX_CSS_MAX_SELECTORS*AUX_CSS_SELECTOR_MAX+1U){
			errno=E2BIG;free(selector_text);return -1;
		}
		selector_text[used++]=p->text[p->position++];
	}
	if(p->position>=p->length){errno=EINVAL;free(selector_text);return -1;}
	selector_text[used]=0;
	char*selectors=css_trim(selector_text);
	if(!*selectors){errno=EINVAL;free(selector_text);return -1;}
	if(!strcmp(selectors,":root")){
		if(css_skip_block(p)<0){free(selector_text);return -1;}
		free(selector_text);
		return 1;
	}
	if(css_parse_selectors(selectors,rule)<0){
		if(errno!=ENOTSUP){free(selector_text);return -1;}
		css_warn(p,selector_start,"unsupported selector");
		if(css_skip_block(p)<0){free(selector_text);return -1;}
		free(selector_text);
		return 1;
	}
	free(selector_text);
	p->position++;
	for(;;){
		if(css_skip_space(p,NULL)<0)return -1;
		if(p->position>=p->length){errno=EINVAL;return -1;}
		if(p->text[p->position]=='}'){
			p->position++;break;
		}
		if(p->text[p->position]==';'){p->position++;continue;}
		size_t declaration_start=p->position;
		int result=css_parse_declaration(p,rule);
		if(result<0){
			int saved=errno;
			if(saved!=EINVAL&&saved!=ENOTSUP&&saved!=ERANGE){errno=saved;return -1;}
			p->position=declaration_start;
			css_warn(p,declaration_start,strerror(saved));
			if(css_skip_declaration(p)<0)return -1;
			continue;
		}
		if(p->position<p->length&&p->text[p->position]==';')p->position++;
		else if(p->position<p->length&&p->text[p->position]!='}'){
			errno=EINVAL;return -1;
		}
	}
	return 0;
}

static int css_rule_append(aux_css_sheet*sheet,css_rule*rule){
	if(sheet->rule_count>=AUX_CSS_MAX_RULES){errno=E2BIG;return -1;}
	if(sheet->rule_count==sheet->rule_capacity){
		size_t capacity=sheet->rule_capacity?sheet->rule_capacity*2U:16U;
		css_rule*next=realloc(sheet->rules,capacity*sizeof(*next));
		if(!next){errno=ENOMEM;return -1;}
		sheet->rules=next;sheet->rule_capacity=capacity;
	}
	sheet->rules[sheet->rule_count++]=*rule;
	*rule=(css_rule){0};
	return 0;
}

aux_css_sheet*aux_css_parse(
	const char*text,size_t length,const char*path,aux_css_diag*diag
){
	css_parser parser={0};
	aux_css_sheet*sheet;
	size_t failed=0;
	if(diag)memset(diag,0,sizeof(*diag));
	if(!text){
		css_diag_text("",0,0,path,EINVAL,"CSS source is missing",diag);
		errno=EINVAL;return NULL;
	}
	if(length>AUX_CSS_SOURCE_MAX){
		css_diag_text(text,length,AUX_CSS_SOURCE_MAX,path,E2BIG,
			"CSS source is too large",diag);
		errno=E2BIG;return NULL;
	}
	if(!(sheet=calloc(1,sizeof(*sheet)))){
		if(diag)css_diag_path(&parser,path);
		return NULL;
	}
	snprintf(sheet->path,sizeof(sheet->path),"%s",path?path:"");
	parser=(css_parser){.text=text,.length=length,.sheet=sheet,.diag=diag};
	css_diag_path(&parser,path);
	if(css_collect_tokens(&parser)<0){failed=parser.position;errno=errno?:EINVAL;goto fail;}
	while(parser.position<parser.length){
		css_rule*rule;
		int result;
		if(css_skip_space(&parser,NULL)<0){failed=parser.position;goto fail;}
		if(parser.position>=parser.length)break;
		if(parser.text[parser.position]=='@'){
			css_warn(&parser,parser.position,"at-rule is not supported");
			if(css_skip_at_rule(&parser)<0){failed=parser.position;goto fail;}
			continue;
		}
		if(!(rule=calloc(1,sizeof(*rule)))){failed=parser.position;goto fail;}
		result=css_parse_rule(&parser,rule);
		if(result<0){
			failed=parser.position;free(rule->decls);free(rule);goto fail;
		}
		if(result==1||css_rule_append(sheet,rule)<0){
			if(result==0)failed=parser.position;
			free(rule->decls);free(rule);
			if(result!=1)goto fail;
			continue;
		}
		free(rule);
	}
	if(diag){
		if(sheet->warnings)*diag=sheet->warning[0];
		else diag->error=0;
	}
	return sheet;
fail:
	if(diag)css_diag_set(&parser,failed,errno?:EINVAL,NULL);
	aux_css_free(sheet);
	return NULL;
}

void aux_css_free(aux_css_sheet*sheet){
	if(!sheet)return;
	for(size_t index=0;index<sheet->rule_count;index++)free(sheet->rules[index].decls);
	free(sheet->rules);
	free(sheet);
}

size_t aux_css_rule_count(const aux_css_sheet*sheet){
	return sheet?sheet->rule_count:0;
}

unsigned aux_css_warning_count(const aux_css_sheet*sheet){
	return sheet?sheet->warnings:0;
}

bool aux_css_warning_get(const aux_css_sheet*sheet,unsigned index,aux_css_diag*diag){
	if(!sheet||!diag||index>=sheet->warnings||index>=AUX_CSS_WARNING_MAX)return false;
	*diag=sheet->warning[index];
	return true;
}

const char*aux_css_token(const aux_css_sheet*sheet,const char*name){
	if(!sheet||!name)return NULL;
	for(size_t index=0;index<sheet->token_count;index++)
		if(!strcmp(sheet->tokens[index].name,name))return sheet->tokens[index].value;
	return NULL;
}
