/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARM64_HYP_SCOPE_STATE_H
#define ARM64_HYP_SCOPE_STATE_H

#include<hyp.h>

#define HYP_SCOPE_SCTLR 0x00
#define HYP_SCOPE_TCR 0x08
#define HYP_SCOPE_TTBR 0x10
#define HYP_SCOPE_MAIR 0x18
#define HYP_SCOPE_PAR 0x20
#define HYP_SCOPE_MAILBOX 0x28
#define HYP_SCOPE_CONTEXT 0x30
#define HYP_SCOPE_CONTEXT_SIZE 0x38
#define HYP_SCOPE_SAVE_SIZE 0x40
#define HYP_VECTOR_FRAME_SIZE (HYP_CONTEXT_SIZE+HYP_SCOPE_SAVE_SIZE+0x10)
#define HYP_SCOPE_FLAG_ENTERED 1
#define HYP_SCOPE_FLAG_MAILBOX 2

#ifndef _ASM_FILE
#include<assert.h>
#include<stdint.h>
#include<stddef.h>

typedef enum hyp_scope_flags{
	HYP_SCOPE_ENTERED=HYP_SCOPE_FLAG_ENTERED,
	HYP_SCOPE_MAILBOX_VALID=HYP_SCOPE_FLAG_MAILBOX,
}hyp_scope_flags;

typedef struct hyp_scope_state{
	uint64_t sctlr;
	uint64_t tcr;
	uint64_t ttbr;
	uint64_t mair;
	uint64_t par;
	uint64_t mailbox;
	uint64_t context;
	uint64_t context_size;
}hyp_scope_state;

static_assert(offsetof(hyp_scope_state,sctlr)==HYP_SCOPE_SCTLR,"scope SCTLR offset");
static_assert(offsetof(hyp_scope_state,tcr)==HYP_SCOPE_TCR,"scope TCR offset");
static_assert(offsetof(hyp_scope_state,ttbr)==HYP_SCOPE_TTBR,"scope TTBR offset");
static_assert(offsetof(hyp_scope_state,mair)==HYP_SCOPE_MAIR,"scope MAIR offset");
static_assert(offsetof(hyp_scope_state,par)==HYP_SCOPE_PAR,"scope PAR offset");
static_assert(offsetof(hyp_scope_state,mailbox)==HYP_SCOPE_MAILBOX,"scope mailbox offset");
static_assert(offsetof(hyp_scope_state,context)==HYP_SCOPE_CONTEXT,"scope context offset");
static_assert(offsetof(hyp_scope_state,context_size)==HYP_SCOPE_CONTEXT_SIZE,"scope context size offset");
static_assert(sizeof(hyp_scope_state)==HYP_SCOPE_SAVE_SIZE,"scope state size");
#endif
#endif
