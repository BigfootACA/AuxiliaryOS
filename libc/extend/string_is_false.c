#include<defines.h>
#include<stdbool.h>
#include<string.h>

weak_func bool string_is_false(const char*string){
	return
		strcasecmp(string,"0")==0||
		strcasecmp(string,"no")==0||
		strcasecmp(string,"off")==0||
		strcasecmp(string,"false")==0||
		strcasecmp(string,"never")==0||
		strcasecmp(string,"disable")==0||
		strcasecmp(string,"disabled")==0;
}
