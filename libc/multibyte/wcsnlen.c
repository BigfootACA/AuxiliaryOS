#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func size_t wcsnlen(const wchar_t*s,size_t n){
	const wchar_t*z=wmemchr(s, 0, n);
	if(z)n=z-s;
	return n;
}
