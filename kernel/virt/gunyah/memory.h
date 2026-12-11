/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef GUNYAH_MEMORY_H
#define GUNYAH_MEMORY_H

#include"gunyah-private.h"
#include<kernel/mm/pinned.h>

#define GH_MEM_MAX_PAYLOAD_PARCELS 8U
#define GH_MEM_MAX_EXTENTS 1024U
#define GH_MEM_MAX_PAYLOAD_BYTES (64U*1024*1024)
#define GH_MEM_MAX_BOOT_BYTES (4U*1024*1024)

typedef struct gh_mem_span{
	mm_pinned_region*pin;
	size_t offset,size;
}gh_mem_span;

typedef struct gh_mem_window{
	uint64_t ipa;
	const gh_mem_span*spans;
	unsigned count;
}gh_mem_window;

/* Limits are supplied by the qualified platform profile. */
typedef struct gh_mem_limits{
	size_t payload_bytes,parcel_bytes;
	unsigned payload_parcels,parcel_extents,total_extents;
	bool append;
}gh_mem_limits;

typedef struct gh_mem_desc{
	uint64_t ipa,size;
	uint32_t handle;
}gh_mem_desc;

typedef struct gh_mem_status{
	size_t pinned_bytes,accepted_pages;
	unsigned parcels,extents,refs;
	unsigned assigned_extents,unknown_extents,uncertain_parcels,confirmed_regions;
	unsigned reclaimed_parcels,accepted_notes,released_notes;
	int first_error,cleanup_error;
	bool published,quarantined;
}gh_mem_status;

/* Caller serializes control and keeps the input spans live through prepare.
 * The lifecycle owner denies host access to lent backing until reclaim. */
extern int gh_mem_prepare(gh_host*host,uint64_t generation,unsigned ipa_bits,const gh_mem_window*boot,
	const gh_mem_window*payload,const gh_mem_limits*limits,gh_mem_ledger**out);
extern int gh_mem_lend_boot(gh_mem_ledger*ledger,gh_rm_vm*vm,uint32_t*handle);
extern int gh_mem_publish(gh_mem_ledger*ledger,uint64_t generation,unsigned*count);
extern int gh_mem_accept_begin(gh_mem_ledger*ledger,uint64_t generation,unsigned index,gh_mem_desc*out);
extern int gh_mem_mark_accepted(gh_mem_ledger*ledger,uint64_t generation,unsigned index,uint32_t handle);
extern int gh_mem_snapshot(gh_mem_ledger*ledger,gh_mem_status*out);
/* Caller drains the guest and workers before supplying quiescence. */
extern int gh_mem_reclaim(gh_mem_ledger**ledger,bool quiesced);
/* Called with the RM lock held. Notifications are independent of guest ACKs. */
extern void gh_mem_notify(gh_mem_ledger*ledger,const gh_rm_memory_note*note);

#endif
