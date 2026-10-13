#ifndef _SYS_PARAM_H
#define _SYS_PARAM_H

#include<limits.h>

#ifndef MIN
#define MIN(left,right) ((left)<(right)?(left):(right))
#endif
#ifndef MAX
#define MAX(left,right) ((left)>(right)?(left):(right))
#endif
#define NBBY 8
#define howmany(value,unit) (((value)+((unit)-1))/(unit))
#define roundup(value,unit) (howmany((value),(unit))*(unit))

#endif
