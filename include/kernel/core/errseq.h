/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_ERRSEQ_H
#define _KERNEL_CORE_ERRSEQ_H

#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef uint32_t errseq_t;

/* Zero-initialized streams store negative errno; serialize each cursor. */
extern errseq_t errseq_set(errseq_t*stream,int error);
extern errseq_t errseq_sample(errseq_t*stream);
extern int errseq_check(errseq_t*stream,errseq_t since);
extern int errseq_check_and_advance(errseq_t*stream,errseq_t*since);

#ifdef __cplusplus
}
#endif
#endif
