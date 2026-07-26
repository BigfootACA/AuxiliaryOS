#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func size_t wcstombs(char*s,const wchar_t*ws,size_t n){
	return wcsrtombs(s,&(const wchar_t*){ws},n,0);
}
