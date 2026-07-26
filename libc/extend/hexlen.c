#include<defines.h>
#include<stdlib.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>

weak_func size_t hexlen(uint64_t val){
	if(val==0)return 1;
	for(size_t i=0;i<sizeof(val)*2;i++)
		if(val>>i*4==0)return i;
	return 16;
}
