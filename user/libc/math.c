/* Basic math without an external libm dependency (also used by LVGL TinyTTF). */
#include<math.h>
#include<stddef.h>
#include<stdint.h>

long double floorl(long double value){
	long long integer;
	if(isnan(value)||isinf(value)||value>=9223372036854775808.0L||
	   value<=-9223372036854775808.0L)return value;
	integer=(long long)value;
	if((long double)integer>value)integer--;
	return (long double)integer;
}

double floor(double value){ return (double)floorl((long double)value); }
float floorf(float value){ return (float)floorl((long double)value); }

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

double round(double value){ return (double)roundl((long double)value); }
float roundf(float value){ return (float)roundl((long double)value); }

float ceilf(float x){
	int32_t i=(int32_t)x;
	if((float)i<x)i++;
	return (float)i;
}

double ceil(double x){ return (double)ceilf((float)x); }

float sqrtf(float x){
#if defined(__aarch64__)
	float result;
	__asm__("fsqrt %s0,%s1":"=w"(result):"w"(x));
	return result;
#else
	if(!(x>0.0f))return x==0.0f?0.0f:0.0f;
	{
		float guess=x;
		for(int i=0;i<6;i++)guess=0.5f*(guess+x/guess);
		return guess;
	}
#endif
}

double sqrt(double x){ return (double)sqrtf((float)x); }

float fmodf(float x,float y){
	int32_t q;
	if(y==0.0f)return 0.0f;
	q=(int32_t)(x/y);
	return x-(float)q*y;
}

double fmod(double x,double y){ return (double)fmodf((float)x,(float)y); }

float powf(float x,float y){
	int n;
	float result;
	if(y==0.0f)return 1.0f;
	if(x==0.0f)return 0.0f;
	n=(int)y;
	if((float)n!=y){
		if(y==0.5f)return sqrtf(x);
		if(y==(1.0f/3.0f)||y==(-1.0f/3.0f)){
			float g=x;
			for(int i=0;i<8;i++)g=(2.0f*g+x/(g*g))/3.0f;
			return y<0.0f?1.0f/g:g;
		}
		n=(int)(y+(y>0.0f?0.5f:-0.5f));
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

float cosf(float x){
	const float pi=3.14159265f;
	float t2;
	while(x>pi)x-=2.0f*pi;
	while(x<-pi)x+=2.0f*pi;
	t2=x*x;
	return 1.0f+t2*(-0.5f+t2*(1.0f/24.0f+t2*(-1.0f/720.0f)));
}

double cos(double x){ return (double)cosf((float)x); }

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

void qsort(void*base,size_t nmemb,size_t size,int(*compar)(const void*,const void*)){
	unsigned char*bytes=(unsigned char*)base;
	unsigned char tmp[64];
	size_t i,j,k;
	if(!base||!compar||size==0||size>sizeof(tmp))return;
	for(i=1;i<nmemb;i++){
		for(k=0;k<size;k++)tmp[k]=bytes[i*size+k];
		j=i;
		while(j>0&&compar(bytes+(j-1)*size,tmp)>0){
			for(k=0;k<size;k++)bytes[j*size+k]=bytes[(j-1)*size+k];
			j--;
		}
		for(k=0;k<size;k++)bytes[j*size+k]=tmp[k];
	}
}
