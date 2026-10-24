#ifndef WCWIDTH_H_INCLUDED
#define WCWIDTH_H_INCLUDED

#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

int tsm_wcwidth(uint32_t ucs);

#ifdef __cplusplus
}
#endif


#endif
