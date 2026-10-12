/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_EMULATED_ATOMIC_H
#define ARCH_ARM64_EMULATED_ATOMIC_H

#include<arch/arm64/emulated-memory.h>

typedef struct arm64_emulated_atomic_ops{
	int(*read)(void*context,const arm64_emulated_memory_access*access,bool read_modify_write);
	int(*fetch)(void*context,uint64_t address,uint32_t*instruction);
	int(*compare_exchange)(
		void*context,const arm64_emulated_memory_access*access,void*expected,const void*desired,bool*exchanged
	);
}arm64_emulated_atomic_ops;

#if defined(HAVE_cpu_context_aarch64)
/* Family recognition only; the decoder still rejects reserved encodings. */
extern bool arm64_atomic_instruction_candidate(uint32_t instruction);
/* backing must be authorized, lifetime-pinned Normal memory, naturally
 * aligned to size. The caller retains its ownership/protection lock. */
extern int arm64_atomic_compare_exchange(void*backing,size_t size,void*expected,const void*desired,bool*exchanged);
/* LSE instructions use a real backing compare/exchange. Exclusive sequences
 * are fused only across bounded, side-effect-free register instructions. No
 * guest instruction runs between their load and store, so the transaction
 * linearizes at the backing CAS, including with native writers and ABA. A
 * failed CAS returns a genuine failed STXR. No reservation survives a trap,
 * context switch, service, branch or intervening memory operation. */
extern int arm64_emulate_atomic(
	cpu_context_aarch64*frame,uint32_t instruction,const arm64_emulated_atomic_ops*ops,void*context
);
#endif

#endif
