#ifndef _GETOPT_H
#define _GETOPT_H

#ifdef __cplusplus
extern "C"{
#endif

#include<unistd.h>

struct option{
	const char*name;
	int has_arg;
	int*flag;
	int val;
};

#define no_argument 0
#define required_argument 1
#define optional_argument 2

extern void getopt_reset(void);
extern int getopt_long(
	int argc,char*const argv[],const char*optstring,
	const struct option*longopts,int*longindex
);
extern int getopt_long_only(
	int argc,char*const argv[],const char*optstring,
	const struct option*longopts,int*longindex
);

#ifdef __cplusplus
}
#endif
#endif
