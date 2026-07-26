#include<defines.h>
#include<stdbool.h>
#include<string.h>

weak_func bool string_is_true(const char*string){
	return
		strcasecmp(string,"1")==0||
		strcasecmp(string,"ok")==0||
		strcasecmp(string,"on")==0||
		strcasecmp(string,"yes")==0||
		strcasecmp(string,"true")==0||
		strcasecmp(string,"always")==0||
		strcasecmp(string,"enable")==0||
		strcasecmp(string,"enabled")==0;
}
