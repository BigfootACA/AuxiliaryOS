/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/errseq.h>

#define ERROR_MASK 4095U
#define ERROR_SEEN 4096U
#define ERROR_STEP 8192U

errseq_t errseq_set(errseq_t*stream,int error){
	errseq_t old=__atomic_load_n(stream,__ATOMIC_RELAXED);
	if(error>=0||error<-(int)ERROR_MASK)return old;
	for(;;){
		errseq_t next=(old&~(ERROR_MASK|ERROR_SEEN))|(unsigned)-error;
		if(old&ERROR_SEEN)next+=ERROR_STEP;
		errseq_t previous=old;
		if(__atomic_compare_exchange_n(stream,&old,next,false,
			__ATOMIC_RELEASE,__ATOMIC_RELAXED))return previous;
	}
}

errseq_t errseq_sample(errseq_t*stream){
	errseq_t value=__atomic_load_n(stream,__ATOMIC_ACQUIRE);
	return value&ERROR_SEEN?value:0;
}

int errseq_check(errseq_t*stream,errseq_t since){
	errseq_t value=__atomic_load_n(stream,__ATOMIC_ACQUIRE);
	return value==since?0:-(int)(value&ERROR_MASK);
}

int errseq_check_and_advance(errseq_t*stream,errseq_t*since){
	errseq_t old=__atomic_load_n(stream,__ATOMIC_ACQUIRE);
	if(old==*since)return 0;
	errseq_t next=old|ERROR_SEEN;
	__atomic_compare_exchange_n(stream,&old,next,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
	*since=next;
	return -(int)(next&ERROR_MASK);
}
