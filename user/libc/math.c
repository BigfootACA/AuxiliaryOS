/* Basic math without an external libm dependency. */
#include<math.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#if defined(__riscv) || defined(TOOLCHAIN_HALF_FLOAT_STUBS)
static void libc_unsupported_ld(void){__builtin_trap();}
#endif
#if defined(__riscv)
void __addtf3(void){libc_unsupported_ld();}
void __divtf3(void){libc_unsupported_ld();}
void __eqtf2(void){libc_unsupported_ld();}
void __extenddftf2(void){libc_unsupported_ld();}
void __extendsftf2(void){libc_unsupported_ld();}
void __fixtfdi(void){libc_unsupported_ld();}
void __floatditf(void){libc_unsupported_ld();}
void __floatsitf(void){libc_unsupported_ld();}
void __getf2(void){libc_unsupported_ld();}
void __gttf2(void){libc_unsupported_ld();}
void __letf2(void){libc_unsupported_ld();}
void __lttf2(void){libc_unsupported_ld();}
void __multf3(void){libc_unsupported_ld();}
void __netf2(void){libc_unsupported_ld();}
void __subtf3(void){libc_unsupported_ld();}
void __trunctfdf2(void){libc_unsupported_ld();}
void __trunctfsf2(void){libc_unsupported_ld();}
void __unordtf2(void){libc_unsupported_ld();}
void __fixunstfdi(void){libc_unsupported_ld();}
void __floatunditf(void){libc_unsupported_ld(); }
#endif

#if defined(TOOLCHAIN_HALF_FLOAT_STUBS)
void __extendhfsf2(void){libc_unsupported_ld();}
void __truncsfhf2(void){libc_unsupported_ld();}
#endif

long double floorl(long double value){
	long long integer;
	if(isnan(value)||isinf(value)||value>=9223372036854775808.0L||
	   value<=-9223372036854775808.0L)return value;
	integer=(long long)value;
	if((long double)integer>value)integer--;
	return (long double)integer;
}

#if defined(__aarch64__)
/*
 * Rounding to an integral value and the square root are single instructions,
 * exact in every precision; long double on aarch64 is quad precision done in
 * software, so going through it was the slowest way to round a float.
 */
#define MATH_INSN(_name,_type,_insn,_reg)\
	_type _name(_type value){\
		_type result;\
		__asm__(_insn" %"_reg"0,%"_reg"1":"=w"(result):"w"(value));\
		return result;\
	}
MATH_INSN(floor,double,"frintm","d")
MATH_INSN(floorf,float,"frintm","s")
MATH_INSN(ceil,double,"frintp","d")
MATH_INSN(ceilf,float,"frintp","s")
MATH_INSN(round,double,"frinta","d")
MATH_INSN(roundf,float,"frinta","s")
MATH_INSN(sqrt,double,"fsqrt","d")
MATH_INSN(sqrtf,float,"fsqrt","s")
#undef MATH_INSN
#else
double floor(double value){ return (double)floorl((long double)value); }
float floorf(float value){ return (float)floorl((long double)value); }
#endif

double trunc(double value)
{
	if (isnan(value) || isinf(value))
		return value;
	if (value >= 4503599627370496.0 || value <= -4503599627370496.0)
		return value;
	return value < 0.0 ? ceil(value) : floor(value);
}

float truncf(float value)
{
	return (float)trunc((double)value);
}

double rint(double value)
{
	return round(value);
}

float rintf(float value)
{
	return (float)rint((double)value);
}

long double roundl(long double value){
	long long integer;
	long double fraction;
	if(isnan(value)||isinf(value)||value>=9223372036854775808.0L||
	   value<=-9223372036854775808.0L)return value;
	integer=(long long)value;
	fraction=value-(long double)integer;
	if(fraction>=0.5L)integer++;
	else if(fraction<=-0.5L)integer--;
	return (long double)integer;
}

#if !defined(__aarch64__)
double round(double value){ return (double)roundl((long double)value); }
float roundf(float value){ return (float)roundl((long double)value); }

float ceilf(float x){
	int32_t i=(int32_t)x;
	if((float)i<x)i++;
	return (float)i;
}

double ceil(double x){ return (double)ceilf((float)x); }

float sqrtf(float x){
	if(!(x>0.0f))return x==0.0f?0.0f:0.0f;
	{
		float guess=x;
		for(int i=0;i<6;i++)guess=0.5f*(guess+x/guess);
		return guess;
	}
}

double sqrt(double x){ return (double)sqrtf((float)x); }
#endif

float fmodf(float x,float y){
	int32_t q;
	if(y==0.0f)return 0.0f;
	q=(int32_t)(x/y);
	return x-(float)q*y;
}

double fmod(double x,double y){ return (double)fmodf((float)x,(float)y); }

/* log2 of a positive normal float: the exponent bits plus a series for the mantissa. */
static double math_log2_positive(float x){
	uint32_t bits;
	int32_t exponent;
	double mantissa,s,s2,term,sum;
	__builtin_memcpy(&bits,&x,sizeof(bits));
	if(!(bits>>23)){
		/* Subnormal: scale into the normal range first. */
		x*=8388608.0f;
		__builtin_memcpy(&bits,&x,sizeof(bits));
		exponent=(int32_t)(bits>>23)-127-23;
	}else exponent=(int32_t)(bits>>23)-127;
	bits=(bits&0x007fffffU)|0x3f800000U;
	__builtin_memcpy(&x,&bits,sizeof(x));
	mantissa=(double)x;
	/* ln m = 2 atanh((m-1)/(m+1)), with |s| <= 1/3 for m in [1,2). */
	s=(mantissa-1.0)/(mantissa+1.0);
	s2=s*s;
	term=s,sum=0.0;
	for(int k=1;k<=19;k+=2){
		sum+=term/(double)k;
		term*=s2;
	}
	return (double)exponent+2.0*sum*1.4426950408889634;
}

/* 2 to the t: a series for the fraction, the integer part in the exponent bits. */
static float math_exp2(double t){
	double whole,fraction,term,sum;
	int32_t exponent;
	uint64_t bits;
	double scale;
	if(t>=128.0)return __builtin_inff();
	if(t<-150.0)return 0.0f;
	whole=(double)(int64_t)t;
	if(whole>t)whole-=1.0;
	fraction=(t-whole)*0.6931471805599453;
	term=1.0,sum=1.0;
	for(int k=1;k<=14;k++){
		term*=fraction/(double)k;
		sum+=term;
	}
	exponent=(int32_t)whole;
	bits=(uint64_t)(exponent+1023)<<52;
	__builtin_memcpy(&scale,&bits,sizeof(scale));
	return (float)(sum*scale);
}

float powf(float x,float y){
	int n;
	float result;
	if(y==0.0f)return 1.0f;
	if(x==0.0f)return 0.0f;
	n=(int)y;
	if((float)n!=y){
		if(y==0.5f)return sqrtf(x);
		/* A fractional power of a negative number is not real. */
		if(x<0.0f||isnan(x))return __builtin_nanf("");
		if(isinf(x))return y>0.0f?x:0.0f;
		return math_exp2((double)y*math_log2_positive(x));
	}
	result=1.0f;
	if(n<0){
		x=1.0f/x;
		n=-n;
	}
	while(n){
		if(n&1)result*=x;
		x*=x;
		n>>=1;
	}
	return result;
}

double pow(double x,double y){ return (double)powf((float)x,(float)y); }

/*
 * Trigonometry is reduced to a quadrant before the series is evaluated: the
 * plain Taylor series is only accurate near zero, and an SVG rasteriser asks
 * for angles across the whole circle.
 */
#define MATH_PI 3.14159265358979323846f
#define MATH_HALF_PI (MATH_PI/2.0f)

static float math_sin_kernel(float x){
	float t2=x*x;
	return x*(1.0f+t2*(-1.0f/6.0f+t2*(1.0f/120.0f+t2*(-1.0f/5040.0f))));
}

static float math_cos_kernel(float x){
	float t2=x*x;
	return 1.0f+t2*(-0.5f+t2*(1.0f/24.0f+t2*(-1.0f/720.0f)));
}

/* Quadrant of x reduced into [0,pi/2), with the octant index in *quadrant. */
static float math_reduce(float x,int*quadrant){
	float turns=x/(2.0f*MATH_PI);
	int whole=(int)(turns<0.0f?turns-0.5f:turns+0.5f);
	int index;
	x-=(float)whole*2.0f*MATH_PI;
	if(x<0.0f)x+=2.0f*MATH_PI;
	index=(int)(x/MATH_HALF_PI);
	if(index>3)index=3;
	*quadrant=index;
	return x-(float)index*MATH_HALF_PI;
}

float sinf(float x){
	int quadrant;
	float r=math_reduce(x,&quadrant);
	switch(quadrant){
	case 0:return math_sin_kernel(r);
	case 1:return math_cos_kernel(r);
	case 2:return -math_sin_kernel(r);
	default:return -math_cos_kernel(r);
	}
}

float cosf(float x){
	int quadrant;
	float r=math_reduce(x,&quadrant);
	switch(quadrant){
	case 0:return math_cos_kernel(r);
	case 1:return -math_sin_kernel(r);
	case 2:return -math_cos_kernel(r);
	default:return math_sin_kernel(r);
	}
}

double cos(double x){ return (double)cosf((float)x); }
double sin(double x){ return (double)sinf((float)x); }

float tanf(float x){
	float c=cosf(x);
	if(c==0.0f)return sinf(x)<0.0f?-HUGE_VALF:HUGE_VALF;
	return sinf(x)/c;
}

double tan(double x){ return (double)tanf((float)x); }

float asinf(float x){
	if(x<-1.0f)x=-1.0f;
	if(x>1.0f)x=1.0f;
	return MATH_HALF_PI-acosf(x);
}

double asin(double x){ return (double)asinf((float)x); }

/* Rational approximation on [0,1], folded for the rest of the line. */
float atanf(float x){
	float negate=x<0.0f?1.0f:0.0f,invert=0.0f,result;
	if(x<0.0f)x=-x;
	if(x>1.0f)x=1.0f/x,invert=1.0f;
	result=x*(0.9998660f+x*x*(-0.3302995f+x*x*(0.1801410f+
		x*x*(-0.0851330f+x*x*0.0208351f))));
	if(invert!=0.0f)result=MATH_HALF_PI-result;
	return negate!=0.0f?-result:result;
}

double atan(double x){ return (double)atanf((float)x); }

float atan2f(float y,float x){
	if(x>0.0f)return atanf(y/x);
	if(x<0.0f)return y>=0.0f?atanf(y/x)+MATH_PI:atanf(y/x)-MATH_PI;
	if(y>0.0f)return MATH_HALF_PI;
	if(y<0.0f)return -MATH_HALF_PI;
	return 0.0f;
}

double atan2(double y,double x){ return (double)atan2f((float)y,(float)x); }

float acosf(float x){
	const float pi=3.14159265f;
	float negate,ret;
	if(x<-1.0f)x=-1.0f;
	if(x>1.0f)x=1.0f;
	negate=x<0.0f?1.0f:0.0f;
	x=x<0.0f?-x:x;
	ret=(-0.0187293f*x+0.0742610f)*x-0.2121144f;
	ret=(ret*x+1.5707288f)*sqrtf(1.0f-x);
	ret=ret-2.0f*negate*ret;
	return negate*pi+ret;
}

double acos(double x){ return (double)acosf((float)x); }

static void qsort_swap(unsigned char*first,unsigned char*second,size_t size){
	while(size--){
		unsigned char value=*first;
		*first++=*second;
		*second++=value;
	}
}

/*
 * A stable insertion sort that swaps neighbours, so elements of any size
 * sort; one larger than a fixed scratch buffer used to be left unsorted.
 */
static void qsort_insertion(unsigned char*bytes,size_t nmemb,size_t size,int(*compar)(const void*,const void*)){
	for(size_t i=1;i<nmemb;i++)
		for(size_t j=i;j>0&&compar(bytes+(j-1)*size,bytes+j*size)>0;j--)
			qsort_swap(bytes+(j-1)*size,bytes+j*size,size);
}

#define QSORT_RUN 16U

/*
 * Runs of QSORT_RUN are insertion sorted, then merged bottom up through a
 * scratch copy: O(n log n) and still stable, which a directory listing of a
 * few thousand entries needs. Without the scratch memory it falls back to the
 * insertion sort alone.
 */
void qsort(void*base,size_t nmemb,size_t size,int(*compar)(const void*,const void*)){
	unsigned char*bytes=(unsigned char*)base,*scratch,*from,*to,*swap;
	if(!base||!compar||size==0||nmemb<2)return;
	if(nmemb<=QSORT_RUN||nmemb>SIZE_MAX/size||!(scratch=malloc(nmemb*size))){
		qsort_insertion(bytes,nmemb,size,compar);
		return;
	}
	for(size_t i=0;i<nmemb;i+=QSORT_RUN)
		qsort_insertion(bytes+i*size,nmemb-i<QSORT_RUN?nmemb-i:QSORT_RUN,size,compar);
	from=bytes,to=scratch;
	for(size_t width=QSORT_RUN;width<nmemb;width*=2){
		for(size_t low=0;low<nmemb;low+=2*width){
			size_t mid=nmemb-low<width?nmemb:low+width;
			size_t high=nmemb-low<2*width?nmemb:low+2*width;
			size_t i=low,j=mid,k=low;
			// the left run wins a tie, which keeps equal elements in order
			while(i<mid&&j<high){
				if(compar(from+j*size,from+i*size)<0)memcpy(to+k++*size,from+j++*size,size);
				else memcpy(to+k++*size,from+i++*size,size);
			}
			memcpy(to+k*size,from+i*size,(mid-i)*size),k+=mid-i;
			memcpy(to+k*size,from+j*size,(high-j)*size);
		}
		swap=from,from=to,to=swap;
	}
	if(from!=bytes)memcpy(bytes,from,nmemb*size);
	free(scratch);
}
