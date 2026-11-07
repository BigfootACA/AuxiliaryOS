/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A run page is user-writable: a client can publish request_seq far ahead of
 * the worker's last_seq.  Both the stopped-worker gap path and the teardown
 * answer path must stay bounded instead of answering every sequence in the
 * gap, which a UINT64_MAX sequence would turn into a 2^64-iteration spin.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<limits.h>
#include<kernel/tests/selftest.h>
#include<kernel/virt/bus.h>

static int run_seq_bound_selftest(void){
	int r=0;
	/* A stopped gap produces one answer at the published sequence. */
	if(virt_bus_cpu_gap_seq(9,UINT64_MAX)!=UINT64_MAX)r=EINVAL;
	/* A stale sequence names nothing to answer. */
	if(virt_bus_cpu_gap_seq(9,5)!=0)r=EINVAL;
	/* Teardown answers at most the immediate next request, not the gap. */
	if(virt_bus_cpu_answer_seq(9,UINT64_MAX)!=10)r=EINVAL;
	/* A worker already at UINT64_MAX must not wrap last_seq+1. */
	if(virt_bus_cpu_answer_seq(UINT64_MAX,UINT64_MAX)!=UINT64_MAX)r=EINVAL;
	return r;
}

REGISTER_DRIVER_SELFTEST(run_seq_bound,"run-seq-bound",
	"run page gaps and teardown answers stay bounded",
	run_seq_bound_selftest,SELFTEST_DEFAULT);
