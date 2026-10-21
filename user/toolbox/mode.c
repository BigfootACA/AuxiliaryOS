/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static mode_t class_bits(unsigned who,unsigned bits){
	mode_t mode=0;
	if(who&1)mode|=(mode_t)bits<<6;
	if(who&2)mode|=(mode_t)bits<<3;
	if(who&4)mode|=(mode_t)bits;
	return mode;
}

static mode_t copied_bits(mode_t mode,unsigned source,unsigned who){
	unsigned bits=source==1?(unsigned)(mode>>6)&7:
		source==2?(unsigned)(mode>>3)&7:(unsigned)mode&7;
	return class_bits(who,bits);
}

bool parse_file_mode(const char*text,mode_t initial,bool directory,mode_t*out){
	unsigned long long numeric;
	const char*p=text;
	mode_t mode=initial&07777;
	if(parse_ull(text,&numeric,8)){
		if(numeric>07777)return false;
		*out=(mode_t)numeric;
		return true;
	}
	if(!text||!*text)return false;
	while(*p){
		unsigned who=0;
		// with nobody named, all are, but what the umask holds back stays as it was
		mode_t held=0;
		while(*p=='u'||*p=='g'||*p=='o'||*p=='a'){
			if(*p=='u'||*p=='a')who|=1;
			if(*p=='g'||*p=='a')who|=2;
			if(*p=='o'||*p=='a')who|=4;
			p++;
		}
		if(!who){
			who=7;
			held=umask(0);
			umask(held);
			held&=0777;
		}
		if(*p!='+'&&*p!='-'&&*p!='=')return false;
		do{
			char operation=*p++;
			mode_t bits=0,clear=class_bits(who,7);
			if(who&1)clear|=04000;
			if(who&2)clear|=02000;
			if(who&4)clear|=01000;
			while(*p&&*p!=','&&*p!='+'&&*p!='-'&&*p!='='){
				switch(*p++){
					case 'r':bits|=class_bits(who,4);break;
					case 'w':bits|=class_bits(who,2);break;
					case 'x':bits|=class_bits(who,1);break;
					case 'X':
						if(directory||(mode&0111))bits|=class_bits(who,1);
						break;
					case 's':
						if(who&1)bits|=04000;
						if(who&2)bits|=02000;
						break;
					case 't':bits|=01000;break;
					case 'u':bits|=copied_bits(mode,1,who);break;
					case 'g':bits|=copied_bits(mode,2,who);break;
					case 'o':bits|=copied_bits(mode,4,who);break;
						default:return false;
					}
				}
				bits&=~held;
			if(operation=='=')mode=(mode&~(clear&~held))|bits;
			else if(operation=='+')mode|=bits;
			else mode&=~bits;
		}while(*p=='+'||*p=='-'||*p=='=');
		if(!*p)break;
		if(*p++!=','||!*p)return false;
	}
	*out=mode;
	return true;
}
