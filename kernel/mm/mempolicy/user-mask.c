/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>

/* Linux treats maxnode as an exclusive bit bound, copied a word at a time. */
#define MEMPOLICY_USER_MASK_BYTES 128U
#define MEMPOLICY_USER_MASK_WORDS (MEMPOLICY_USER_MASK_BYTES/sizeof(uint64_t))

static int get_word(mm_struct*mm,uint64_t*value,uintn_t user,unsigned index){
	return mm_copy_from_user(
		mm,value,user+(uintn_t)index*sizeof(uint64_t),sizeof(*value)
	);
}

int mempolicy_get_nodes(mm_struct*mm,uintn_t user,uintn_t maxnode,nodemask_t*mask){
	uint64_t bits[MEMPOLICY_USER_MASK_WORDS]={0};
	unsigned words;
	if(!mask)RET(EINVAL);
	nodemask_zero(mask);
	maxnode--;
	if(!maxnode||!user)return 0;
	if(maxnode>(uintn_t)PAGE_SIZE*8U)RET(EINVAL);
	if(!mm)RET(EINVAL);
	while(maxnode>NUMA_MAX_NODES){
		uint64_t word;
		unsigned bits=MIN(maxnode,64U);
		if(get_word(mm,&word,user,(unsigned)((maxnode-1U)/64U)))RET(EFAULT);
		if(bits<64)word&=(UL(1)<<bits)-1;
		if(maxnode-bits>=NUMA_MAX_NODES)maxnode-=bits;
		else{
			maxnode=NUMA_MAX_NODES;
			word&=~((UL(1)<<(NUMA_MAX_NODES%64U))-1);
		}
		if(word)RET(EINVAL);
	}
	words=(unsigned)((maxnode+63U)/64U);
	if(mm_copy_from_user(mm,bits,user,(size_t)words*sizeof(uint64_t)))RET(EFAULT);
	if(maxnode%64U)bits[words-1]&=(UL(1)<<(maxnode%64U))-1;
	for(unsigned i=0;i<words;i++)mask->bits[i]=bits[i];
	return 0;
}

int mempolicy_put_nodes(mm_struct*mm,uintn_t user,uintn_t maxnode,const nodemask_t*mask){
	uint64_t bits[MEMPOLICY_USER_MASK_WORDS]={0};
	uintn_t copy,nbytes;
	unsigned nodes;
	if(!user)return 0;
	if(!mm||!mask)RET(EINVAL);
	copy=(maxnode-1U+63U)&~(uintn_t)63U;
	copy/=8U;
	nodes=(unsigned)numa_max_node()+1U;
	nbytes=((nodes+63U)/64U)*sizeof(uint64_t);
	if(copy>nbytes){
		if(copy>PAGE_SIZE)RET(EINVAL);
		if(mm_zero_user(mm,user+nbytes,(size_t)(copy-nbytes)))RET(EFAULT);
		copy=nbytes;
	}
	for(unsigned i=0;i<NODEMASK_WORDS;i++)bits[i]=mask->bits[i];
	return mm_copy_to_user(mm,user,bits,(size_t)copy)?EFAULT:0;
}
