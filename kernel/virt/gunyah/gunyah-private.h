/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef VIRT_GUNYAH_PRIVATE_H
#define VIRT_GUNYAH_PRIVATE_H

#include<kernel/virt/gunyah-rpc.h>
#include<assert.h>
#include<kernel/task/sync.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/virt/engine.h>
#include<kernel/soc/mailbox.h>
#include<call.h>

typedef struct gh_hyp_status{
	uint64_t raw;
	bool valid;
	bool queue_ready;
}gh_hyp_status;

enum gh_entry{
	GH_ENTRY_NONE,
	GH_ENTRY_SMCCC,
	GH_ENTRY_RAW,
};

typedef struct gh_ident{
	uint64_t api;
	uint64_t features[3];
	enum gh_entry entry;
	arm_call_method conduit;
}gh_ident;

typedef struct gh_run_reply gh_run_reply;

typedef struct gh_hcall_ops{
	enum gh_entry entry;
	int(*identify)(gh_ident*ident);
	int(*send)(const gh_ident*ident,uint64_t cap,const void*packet,size_t length,
		bool push,gh_hyp_status*status);
	int(*recv)(const gh_ident*ident,uint64_t cap,void*packet,size_t*length,
		gh_hyp_status*status);
	int(*run)(const gh_ident*ident,uint64_t cap,const uint64_t resume[3],
		gh_run_reply*reply);
	int(*bell)(const gh_ident*ident,uint64_t cap,uint64_t flags);
	int(*find_info)(const gh_ident*ident,uint64_t*address,size_t*size);
}gh_hcall_ops;

#define GH_ABI_MSGQ	(1ULL<<0)
#define GH_ABI_PROXY	(1ULL<<1)
#define GH_ABI_BELL	(1ULL<<2)
#define GH_ABI_SHARE	(1ULL<<3)
#define GH_ABI_LEND	(1ULL<<4)
#define GH_ABI_MMIO	(1ULL<<5)

typedef struct gh_abi{
	virt_engine_kind kind;
	const gh_hcall_ops*hc;
	const void*wire;
	uint64_t ops_mask;
}gh_abi;

typedef struct gh_hyp{
	uint64_t api;
	uint64_t features[3];
	bool legacy;
	gh_ident ident;
	const gh_hcall_ops*ops;
}gh_hyp;

typedef enum gh_rm_io_source{
	GH_RM_IO_SOURCE_UNKNOWN,
	GH_RM_IO_SOURCE_INFO_AREA,
	GH_RM_IO_SOURCE_MAINLINE_DT,
	GH_RM_IO_SOURCE_DOWNSTREAM_DT,
	GH_RM_IO_SOURCE_BOOT_INFO,
}gh_rm_io_source;

typedef enum gh_rm_io_transport{
	GH_RM_IO_TRANSPORT_UNKNOWN,
	GH_RM_IO_TRANSPORT_DIRECT_MSGQ,
	GH_RM_IO_TRANSPORT_MAILBOX_MSGQ,
}gh_rm_io_transport;

typedef struct gh_rm_endpoint{
	gh_rm_io_source source_tag;
	gh_rm_io_transport transport;
	uint64_t tx_cap,rx_cap;
	uint32_t tx_virq,rx_virq;
	irq_type tx_irq_type,rx_irq_type;
	uint32_t tx_depth,rx_depth;
	uint32_t tx_max_size,rx_max_size;
}gh_rm_endpoint;

extern bool gh_rm_virq_valid(uint32_t virq);

typedef struct gh_rm_boot_info{
	uint32_t version,size;
	unsigned dtbo_count;
	struct{uint64_t base,size;}dtbo[4];
}gh_rm_boot_info;

typedef struct gh_rm_io_status{
	uint64_t raw;
	bool valid;
	bool queue_ready;
	/* Set on send failure only when the transport proved non-delivery. */
	bool not_sent;
}gh_rm_io_status;

typedef enum gh_rm_wire_kind{
	GH_RM_WIRE_COMMON_V1,
	GH_RM_WIRE_MODERN,
	GH_RM_WIRE_LEGACY,
}gh_rm_wire_kind;

typedef struct gh_rm_acl{
	uint16_t vmid;
	uint8_t perm;
}gh_rm_acl;

typedef struct gh_rm_region{
	uint64_t address,size;
}gh_rm_region;

#define GH_RM_REGIONS_PER_CALL 512U
#define GH_RM_MAX_SHARE_REGIONS 256U

typedef struct gh_rm_parcel_spec{
	const gh_rm_acl*acl;
	const gh_rm_region*regions;
	unsigned acl_count,region_count;
	uint32_t label;
	bool lend,allow_append;
}gh_rm_parcel_spec;

typedef enum gh_rm_parcel_state{
	GH_RM_PARCEL_LOCAL,
	GH_RM_PARCEL_BUILDING,
	GH_RM_PARCEL_LIVE,
	GH_RM_PARCEL_UNCERTAIN,
	GH_RM_PARCEL_RECLAIMED,
}gh_rm_parcel_state;

typedef struct gh_rm_parcel{
	gh_rm_parcel_state state;
	/* A handle is known only after at least one region is confirmed. */
	uint32_t handle;
	unsigned confirmed_regions;
}gh_rm_parcel;

typedef struct gh_rm_resource gh_rm_resource;

typedef struct gh_rm_note{
	uint32_t id,handle,tag,label;
	uint16_t vmid;
}gh_rm_note;

typedef struct gh_rm_codec{
	gh_rm_wire_kind kind;
	unsigned acl_width;
	const gh_rm_accept_wire*accept;
	int(*encode_parcel)(bool lend,uint32_t label,const gh_rm_acl*acl,unsigned acl_count,
		const gh_rm_region*regions,unsigned region_count,bool more,
		void*dst,size_t capacity,size_t*used);
	int(*encode_append)(uint32_t handle,const gh_rm_region*regions,
		unsigned region_count,bool last,void*dst,size_t capacity,size_t*used);
	int(*encode_config)(uint16_t vmid,uint16_t auth,uint32_t handle,
		uint64_t image_offset,uint64_t image_size,uint64_t dt_offset,
		uint64_t dt_size,void*dst,size_t capacity,size_t*used);
	int(*decode_resources)(const void*data,size_t size,gh_rm_resource*out,
		unsigned limit,unsigned*count);
	int(*decode_note)(uint32_t id,const void*data,size_t size,gh_rm_note*out);
}gh_rm_codec;

typedef struct gh_rm_io{
	int(*send)(void*data,const void*packet,size_t length,bool push,gh_rm_io_status*status);
	int(*recv)(void*data,void*packet,size_t*length,gh_rm_io_status*status);
	uint64_t(*now)(void*data);
	void(*yield)(void*data);
	bool(*vmid_reserved)(void*data,uint16_t vmid);
	gh_rm_io_source source_tag;
	gh_rm_io_transport transport;
	uint64_t capabilities;
}gh_rm_io;

#define GH_RM_MAILBOX_QUEUE (GH_RM_MAX_CONTINUATIONS+1U)

typedef struct gh_rm_mailbox_queue{
	spinlock lock;
	uint8_t packets[GH_RM_MAILBOX_QUEUE][GH_RM_PACKET_SIZE];
	size_t lengths[GH_RM_MAILBOX_QUEUE];
	unsigned head,tail;
	int error;
}gh_rm_mailbox_queue;

extern void gh_rm_mailbox_queue_init(gh_rm_mailbox_queue*queue);
extern int gh_rm_mailbox_queue_push(gh_rm_mailbox_queue*queue,const void*packet,size_t length);
extern int gh_rm_mailbox_queue_pop(gh_rm_mailbox_queue*queue,void*packet,size_t*length,bool*ready);
extern void gh_rm_mailbox_release(mbox_chan**tx,mbox_chan**rx);
extern int gh_rm_probe_test_late_failure(mbox_chan**tx,mbox_chan**rx);
extern int gh_rm_probe_test_teardown_race(mbox_chan*tx,mbox_chan*rx);

typedef struct gh_rm_vm gh_rm_vm;
typedef struct gh_mem_ledger gh_mem_ledger;
enum gh_vm_status{
	GH_VM_READY=2,GH_VM_RUNNING=3,GH_VM_LOAD=5,
	GH_VM_INIT_FAILED=8,GH_VM_EXITED=9,GH_VM_RESETTING=10,GH_VM_RESET=11,
	GH_VM_RESET_FAILED=12,
};

typedef struct gh_rm{
	mutex lock;
	const gh_rm_io*io;
	void*data;
	gh_rm_io_status tx_status,rx_status;
	gh_rm_io_source source_tag;
	gh_rm_io_transport transport;
	uint64_t capabilities;
	const gh_rm_codec*codec;
	gh_rm_message message;
	uint32_t sequence;
	uint32_t generation;
	uint32_t dropped;
	uint32_t reply_error;
	bool reply_error_valid;
	uint16_t self_vmid;
	bool pending;
	bool ignoring;
	uint16_t ignore_sequence;
	uint32_t ignore_id;
	unsigned ignore_fragments;
	unsigned ignore_received;
	bool note_ignoring;
	uint16_t note_sequence;
	uint32_t note_id;
	unsigned note_fragments,note_received;
	bool poisoned;
	gh_rm_vm*vms;
	gh_mem_ledger*eager_memory;
	uint16_t eager_vmids[64];
	unsigned eager_vmid_count;
	uint8_t payload[GH_RM_MAX_PAYLOAD];
}gh_rm;

/* Retain VM records until teardown is acknowledged, including on errors. */
struct gh_rm_vm{
	gh_rm*rm;
	gh_rm_vm*next;
	uint16_t vmid;
	unsigned status;
	bool allocated;
	bool uncertain;
	void*owner;
	gh_mem_ledger*eager_memory;
	void(*changed)(gh_rm_vm*vm);
	void(*memory_changed)(gh_rm_vm*vm,const gh_rm_memory_note*note);
};

struct gh_run_reply{
	uint64_t state;
	uint64_t data[3];
};

struct gh_rm_resource{
	unsigned type;
	uint16_t partner;
	uint32_t handle;
	uint32_t label;
	uint64_t cap;
	uint32_t irq_handle,irq;
	uint64_t base,size;
};

typedef struct gh_irq{
	unsigned irq;
	bool owned;
}gh_irq;

typedef struct gh_host_ops{
	int(*assign)(void*data,uint64_t address,size_t size,uint64_t*owners,uint16_t guest,bool lend,bool reclaim);
	int(*run)(void*data,uint64_t cap,const uint64_t resume[3],gh_run_reply*reply);
	int(*bell)(void*data,uint64_t cap,uint64_t flags);
	int(*irq_create)(void*data,uint32_t virq,irq_handler handler,void*arg,gh_irq*irq);
	int(*irq_release)(void*data,const gh_irq*irq,irq_handler handler,void*arg);
	int(*unmap)(void*data,uint64_t space,uint64_t extent,uint64_t address,uint32_t flags,uint64_t physical,size_t size);
	int(*donate)(void*data,uint32_t flags,uint64_t from,uint64_t to,uint64_t physical,size_t size);
}gh_host_ops;

typedef struct gh_host{
	gh_rm*rm;
	const gh_host_ops*ops;
	void*data;
	bool legacy;
	bool extents;
	bool doorbells;
	uint64_t ops_mask;
	const gh_abi*abi;
	uint64_t initial_owners;
	unsigned refs;
}gh_host;

extern const gh_hcall_ops gh_hcall_smccc_ops;
extern const gh_hcall_ops gh_hcall_raw_ops;
extern int gh_identify(gh_ident*ident);
extern int gh_abi_from_ident(const gh_ident*ident,gh_abi*abi);

extern int gh_hyp_identify(gh_hyp*hyp,bool legacy);
extern int gh_hyp_send(const gh_hyp*hyp,uint64_t cap,const void*packet,size_t length,bool push,gh_hyp_status*status);
extern int gh_hyp_recv(const gh_hyp*hyp,uint64_t cap,void*packet,size_t*length,gh_hyp_status*status);
extern int gh_hyp_run(const gh_hyp*hyp,uint64_t cap,const uint64_t resume[3],gh_run_reply*reply);
extern int gh_hyp_bell(const gh_hyp*hyp,uint64_t cap,uint64_t flags);
extern int gh_hyp_unmap(const gh_hyp*hyp,uint64_t space,uint64_t extent,uint64_t address,uint32_t flags,uint64_t physical,size_t size);
extern int gh_hyp_donate(const gh_hyp*hyp,uint32_t flags,uint64_t from,uint64_t to,uint64_t physical,size_t size);
extern int gh_hyp_error(uint64_t error);
extern int gh_hyp_decode(gh_hyp*hyp,uint64_t api,const uint64_t features[3],bool legacy);
extern gh_host*gh_host_get(virt_engine_kind kind);
extern void gh_host_put(gh_host*host);
extern int gh_host_test_install(gh_host*host);
extern int gh_host_test_remove(gh_host*host);
extern int gh_vm_create_host(gh_host*host,unsigned ipa_bits,void**backend);
extern size_t gh_vm_owned_memory(void*backend);
extern const virt_engine_ops gh_engine_ops;
extern int gh_guest_diagnostic(void);
extern int gh_rm_dt_caps(of_node*node,uint64_t*tx,uint64_t*rx);
extern bool gh_rm_dt_same_irqs(of_node*node,of_node*bound);
extern int gh_rm_dt_select(of_node*seed,of_node*selected,int(*validate)(of_node*node,void*data),void*data);
extern int gh_rm_dt_transport(of_node*node,const gh_hyp*hyp,gh_rm_io_transport*transport);
extern int gh_rm_parse_info_area(const void*data,size_t size,gh_rm_endpoint*out);
extern int gh_rm_parse_boot_info(const void*data,size_t size,gh_rm_boot_info*out);
extern int gh_rm_parse_boot_dtbo(const void*data,size_t size,gh_rm_endpoint*out);
extern bool gh_rm_endpoint_equal(const gh_rm_endpoint*a,const gh_rm_endpoint*b);
extern int gh_rm_discover_fdt(fdt tree,gh_rm_endpoint*out);
extern int gh_rm_discover_live_endpoint(of_node*seed,gh_rm_endpoint*out,of_node*node);
extern int gh_rm_probe_test_selected_device(device*fallback,device*selected,device**owner);
extern int gh_rm_probe_test_mailbox_defer(device*consumer,device*selected);
extern int gh_rm_probe_test_defer_retry(void);
extern int gh_rm_probe_test_container(void);
extern int gh_rm_probe_test_bad_boot_info(void);
extern int gh_rm_probe_test_conflict(of_node*node,const char*step,unsigned candidates);
extern int gh_rm_probe_test_refused_again(of_node*node,of_node*other);
extern int gh_rm_probe_test_lock_interrupt(of_node*node);
extern int gh_rm_probe_test_claim_lock_interrupt(of_node*node);
extern int gh_rm_probe_test_error_logs(void);
extern bool gh_rm_probe_test_vmid_source(device*bound,const of_node*endpoint,uint16_t vmid);
extern const gh_rm_codec gh_rm_codec_common,gh_rm_codec_modern,gh_rm_codec_legacy;
extern const gh_rm_codec*gh_rm_codec_for_entry(enum gh_entry entry);
extern int gh_rm_parcel_validate(const gh_rm_parcel_spec*spec);
extern int gh_rm_encode_reclaim(uint32_t handle,void*dst,size_t capacity);
extern bool gh_rm_dt_vmid_reserved(of_node*node,uint16_t vmid);
extern int gh_rm_diagnostic(void);
extern int gh_irq_request(const irq_fwspec*spec,irq_handler handler,void*arg,gh_irq*out);
extern int gh_irq_release(const gh_irq*irq,irq_handler handler,void*arg);
extern int gh_identify_diagnostic(bool inventory);
extern void gh_rm_init(gh_rm*rm,const gh_rm_io*io,void*data);
/* Caller holds rm->lock. Framing failures can permanently close the channel. */
extern int gh_rm_call(gh_rm*rm,uint32_t id,const void*request,size_t size,void*reply,size_t capacity,size_t*received);
extern int gh_rm_call_exact(gh_rm*rm,uint32_t id,const void*request,size_t size,void*reply,size_t expected,gh_rm_outcome*outcome);
extern int gh_rm_parcel_transfer(gh_rm*rm,gh_rm_parcel*parcel,const gh_rm_parcel_spec*spec,void*scratch,size_t capacity,gh_rm_outcome*outcome);
/* Quiescence must be established by authoritative lifecycle evidence. */
extern int gh_rm_parcel_reclaim(gh_rm*rm,gh_rm_parcel*parcel,bool quiesced,gh_rm_outcome*outcome);
/* The caller also drains every local backing reference before freeing it. */
extern bool gh_rm_parcel_can_release(const gh_rm_parcel*parcel,bool scm_restored);
extern int gh_rm_vm_command(gh_rm*rm,uint16_t vmid,uint32_t id,gh_rm_outcome*outcome);
extern int gh_rm_vm_configure(gh_rm*rm,uint16_t vmid,uint32_t handle,uint64_t parcel_size,uint64_t dt_offset,uint64_t dt_size,gh_rm_outcome*outcome);
extern int gh_rm_vm_boot_context(gh_rm*rm,uint16_t vmid,bool pc,uint64_t value,gh_rm_outcome*outcome);
extern int gh_rm_poll(gh_rm*rm);
extern int gh_rm_query_vmid(gh_rm*rm,uint16_t*vmid);
extern int gh_rm_query_resources(gh_rm*rm,gh_rm_resource**resources,unsigned*count);
extern int gh_rm_vm_alloc(gh_rm*rm,gh_rm_vm*vm);
extern int gh_rm_vm_dealloc(gh_rm_vm*vm);

#endif
