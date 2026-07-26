#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<wctype.h>

weak_func int wcswidth(const wchar_t*wcs,size_t n){
	int l=0,k=0;
	for(;n--&&*wcs&&(k=wcwidth(*wcs))>=0;l+=k,wcs++);
	return (k<0)?k:l;
}
