// SPDX-License-Identifier: LGPL-3.0-or-later
#include<stdint.h>

#if defined(HAVE_uint128_t)
static uint128_t udivmodti(
	uint128_t dividend,uint128_t divisor,uint128_t*remainder
){
	uint128_t quotient=0;

	if(!divisor){*remainder=dividend;return 0;}
	for(int bit=127;bit>=0;bit--){
		if(divisor<=dividend>>bit){
			dividend-=divisor<<bit;
			quotient|=(uint128_t)1<<bit;
		}
	}
	*remainder=dividend;
	return quotient;
}

uint128_t __udivti3(uint128_t dividend,uint128_t divisor){
	uint128_t remainder;
	return udivmodti(dividend,divisor,&remainder);
}
#endif
