/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<float.h>
#include<limits.h>
#include<math.h>
#include<stdio.h>
#include<fenv.h>

extern long double tcc_ldexpl(long double,int);

int main(void){
	const long double values[]={0.0L,-0.0L,1.0L,-1.0L,1.5L,
		0x1.0000000000000001p0L,LDBL_MIN,LDBL_MAX,-LDBL_MAX,
		INFINITY,-INFINITY,NAN};
	const int exponents[]={INT_MIN,-33000,-16495,-16494,-16445,-16383,-16382,
		-16269,-512,-1,0,1,512,16269,16383,16494,33000,INT_MAX};
	unsigned count=0;
	const int modes[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO};
	for(unsigned mode=0;mode<sizeof(modes)/sizeof(*modes);mode++){
		if(fesetround(modes[mode]))return 2;
	for(unsigned i=0;i<sizeof(values)/sizeof(*values);i++)
		for(unsigned j=0;j<sizeof(exponents)/sizeof(*exponents);j++){
			feclearexcept(FE_ALL_EXCEPT);
			volatile long double a=tcc_ldexpl(values[i],exponents[j]);
			int flags=fetestexcept(FE_ALL_EXCEPT);
			feclearexcept(FE_ALL_EXCEPT);
			volatile long double b=ldexpl(values[i],exponents[j]);
			if(flags!=fetestexcept(FE_ALL_EXCEPT)||(isnan(a)!=isnan(b))||
				(!isnan(a)&&(a!=b||!!signbit(a)!=!!signbit(b)))){
				fprintf(stderr,"ldexp: FAIL input %u exponent %d\n",i,exponents[j]);return 1;
			}
			count++;
		}
	}
	fesetround(FE_TONEAREST);
	printf("ldexp: %u reference comparisons passed\n",count);
	return 0;
}
