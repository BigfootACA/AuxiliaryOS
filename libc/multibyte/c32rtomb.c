#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<uchar.h>
#include<errno.h>

weak_func size_t c32rtomb(char*s,char32_t c32,mbstate_t*ps){
	return wcrtomb(s,c32,ps);
}
