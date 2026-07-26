#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func size_t wcsspn(const wchar_t*s,const wchar_t*c){
	const wchar_t*a;
	for(a=s;*s&&wcschr(c,*s);s++);
	return s-a;
}
