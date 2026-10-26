#ifndef _STDBOOL_H
#define _STDBOOL_H
#if !defined(__cplusplus)&&(!defined(__STDC_VERSION__)||__STDC_VERSION__<=201710L)
#define true 1
#define false 0
typedef _Bool bool;
#endif
#define HAVE_bool
#endif
