#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>

weak_func size_t hex2str(char*buff,uint64_t val){
	bool zero=true;
	size_t o=0,num;
	static const char tbl[]="0123456789ABCDEF";
	buff[o++]='0',buff[o++]='x';
	for(int i=sizeof(val)*2-1;i>=0;i--){
		num=(val>>(i*4))&0xF;
		if(num!=0||i==0)zero=false;
		if(!zero)buff[o++]=tbl[num];
	}
	buff[o]=0;
	return o;
}
