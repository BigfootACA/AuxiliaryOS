#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<ctype.h>
#include<limits.h>
#include<errno.h>
#include<stdlib.h>

static int digit_value(unsigned char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='z')return c-'a'+10;
	if(c>='A'&&c<='Z')return c-'A'+10;
	return -1;
}

weak_func unsigned long long strtoull(const char*str,char**end,int base){
	const char*s=str,*digits;
	uint64_t acc=0;
	bool overflow=false;
	int digit,neg=0;
	if(unlikely(!str))return 0;
	while(isspace((unsigned char)*s))s++;
	if(*s=='+'||*s=='-')neg=*s++=='-';
	if(base!=0&&(base<2||base>36)){
		errno=EINVAL;
		if(end)*end=(char*)str;
		return 0;
	}
	if((base==0||base==16)&&s[0]=='0'&&(s[1]=='x'||s[1]=='X')&&
	   (digit=digit_value((unsigned char)s[2]))>=0&&digit<16){
		base=16;
		s+=2;
	}
	if(base==0)base=*s=='0'?8:10;
	digits=s;
	for(digit=digit_value((unsigned char)*s);
	    digit>=0&&digit<base;
	    digit=digit_value((unsigned char)*++s)){
		if(acc>(UINT64_MAX-(unsigned)digit)/(unsigned)base)overflow=true;
		else if(!overflow)acc=acc*(unsigned)base+(unsigned)digit;
	}
	if(s==digits){
		if(end)*end=(char*)str;
		return 0;
	}
	if(end)*end=(char*)s;
	if(overflow){
		errno=ERANGE;
		return UINT64_MAX;
	}
	return neg?0-acc:acc;
}
