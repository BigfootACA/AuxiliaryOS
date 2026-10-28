#include<stdint.h>
static uint64_t udivmod(uint64_t dividend,uint64_t divisor,uint64_t*remainder){
	uint64_t quotient=0;
	if(!divisor){*remainder=dividend;return 0;}
	for(int bit=63;bit>=0;bit--){
		if(divisor<=dividend>>bit){
			dividend-=divisor<<bit;
			quotient|=1ULL<<bit;
		}
	}
	*remainder=dividend;
	return quotient;
}
uint64_t __udivdi3(uint64_t dividend,uint64_t divisor){
	uint64_t remainder;
	return udivmod(dividend,divisor,&remainder);
}
uint64_t __umoddi3(uint64_t dividend,uint64_t divisor){
	uint64_t remainder;
	udivmod(dividend,divisor,&remainder);
	return remainder;
}
int64_t __divdi3(int64_t dividend,int64_t divisor){
	uint64_t magnitude=dividend<0?(uint64_t)(-(uint64_t)dividend):(uint64_t)dividend;
	uint64_t divisor_magnitude=divisor<0?(uint64_t)(-(uint64_t)divisor):(uint64_t)divisor;
	uint64_t quotient=__udivdi3(magnitude,divisor_magnitude);
	return (dividend<0)^(divisor<0)?-(int64_t)quotient:(int64_t)quotient;
}
int64_t __moddi3(int64_t dividend,int64_t divisor){
	uint64_t magnitude=dividend<0?(uint64_t)(-(uint64_t)dividend):(uint64_t)dividend;
	uint64_t divisor_magnitude=divisor<0?(uint64_t)(-(uint64_t)divisor):(uint64_t)divisor;
	uint64_t remainder=__umoddi3(magnitude,divisor_magnitude);
	return dividend<0?-(int64_t)remainder:(int64_t)remainder;
}
