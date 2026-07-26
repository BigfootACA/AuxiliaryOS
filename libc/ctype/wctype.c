#include<defines.h>
#include<wchar.h>
#include<wctype.h>
#include<string.h>

weak_func wctype_t wctype(const char *s){
	int i;
	const char*p;
	static const char names[]=
		"alnum\0alpha\0blank\0"
		"cntrl\0digit\0graph\0"
		"lower\0print\0punct\0"
		"space\0upper\0xdigit\0";
	for(i=1,p=names;*p;i++,p+=6)
		if(*s==*p&&strcmp(s,p)==0)return i;
	return 0;
}
