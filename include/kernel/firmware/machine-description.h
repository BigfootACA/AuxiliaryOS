/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Machine descriptions: AuxiliaryOS's own record of facts about one machine
 * that its device tree does not state (docs/design/machine-description.md).
 * A description is a separate tree; the live FDT is never modified.
 */

#ifndef KERNEL_FIRMWARE_MACHINE_DESCRIPTION_H
#define KERNEL_FIRMWARE_MACHINE_DESCRIPTION_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define MACHINE_DESCRIPTION_COMPATIBLE "auxiliaryos,machine-description"
#define MACHINE_DESCRIPTION_LEGACY_COMPATIBLE "auxiliaryos,smbios-machine"

/* Structural limits of section 5.1. */
#define MACHINE_DESCRIPTION_MAX_SIZE (64U*1024U)
#define MACHINE_DESCRIPTION_MAX_DEPTH 4
#define MACHINE_DESCRIPTION_MAX_DEVICES 64
#define MACHINE_DESCRIPTION_MAX_VALUE 256
#define MACHINE_DESCRIPTION_MAX_STRING 255
#define MACHINE_DESCRIPTION_MAX_MATCHES 8

/* Selection result (section 6.1). */
struct machine_description_selection{
	const void*blob;
	int rank;
	bool fallback;
	bool by_board;
	const char*fitted[MACHINE_DESCRIPTION_MAX_MATCHES];
	size_t fitted_count;
};

/*
 * Structural and schema checks of section 5.1, shared by the kernel and the
 * build-time checker. Returns 0 or EINVAL with a reason in error.
 */
extern int machine_description_validate(const void*blob,size_t size,char*error,size_t error_size);

/*
 * Fits one description against a live root and an optional validated board
 * name. Board properties match the name instead of a root property. Returns 0
 * when it fits, ENOENT when it does not, EINVAL when it is malformed. fitted
 * may be NULL.
 */

extern int machine_description_fit(const void*blob,size_t size,const void*root,const char*board,
	struct machine_description_selection*fitted);

/*
 * Selects the best valid fitting description from a packed set (8-byte
 * aligned FDTs). Board matches take priority over root matches, and a
 * non-fallback description takes priority over any fallback. A fitting
 * description that fails validation is skipped and reported through rejected
 * (may be NULL). Returns 0 and fills out, ENOENT when none fits, EINVAL when
 * the set itself is malformed.
 */
typedef void(*machine_description_rejected)(const void*blob,const char*reason);
extern int machine_description_select(const void*data,size_t size,const void*root,const char*board,
	struct machine_description_selection*out,machine_description_rejected rejected);

/* Validated board= value shared by the machine, SMBIOS and driver paths. */
extern const char*firmware_board_name(char*buffer,size_t size);

#ifndef MACHINE_DESCRIPTION_HOST
#include<kernel/core/of.h>

struct machine_description;

enum machine_description_bus{
	MACHINE_DESCRIPTION_BUS_SERDEV,
	MACHINE_DESCRIPTION_BUS_COUNT,
};

/*
 * Activates the embedded description before driver probe. Boot-only facts,
 * such as described children, are read from it once and never change.
 */
extern int machine_description_boot(void);

/* Reference to the active description; NULL when none. */
extern struct machine_description*machine_description_get(void);
extern void machine_description_put(struct machine_description*desc);
extern uint64_t machine_description_generation(const struct machine_description*desc);
extern const void*machine_description_blob(const struct machine_description*desc,size_t*size);

/*
 * Registered properties of a description the caller holds a reference to.
 * Returned pointers point into that description and are valid only until the
 * caller's machine_description_put() of it.
 */
extern int machine_description_read(const struct machine_description*desc,
	const char*section,const char*property,const void**value,int*len);
extern int machine_description_node_read(const struct machine_description*desc,
	const of_node*node,const char*property,const void**value,int*len);

/* Copying helpers; each takes and drops its own reference. */
extern int machine_description_node_read_u32(const of_node*node,
	const char*property,uint32_t*value,uint64_t*generation);
extern int machine_description_node_read_string(const of_node*node,
	const char*property,char*buffer,size_t size,uint64_t*generation);

/*
 * Described children of a live node on one bus (section 4.4), from the
 * boot-only set. Fills up to max handles (max may be 0 to count) and returns
 * the count; handles stay valid until shutdown. Shadowed and rejected children
 * are not returned.
 */
extern int machine_description_children(const of_node*parent,
	enum machine_description_bus bus,of_node*children,int max);
/* True when node is a handle into a description tree, not the live DT. */
extern bool machine_description_is_described(const of_node*node);
/*
 * The live node a described node names in its *-node property: 0 and *live
 * set; ENOENT when the property is absent; EINVAL when node is not described.
 */
extern int machine_description_ref(const of_node*node,const char*property,of_node*live);
/*
 * A consumer reports what became of a described child (section 4.4). While
 * the UART is a tty ("tty"), only the bridge's own teardown changes that,
 * with MACHINE_DESCRIPTION_STATUS_DETACHED; every other report is kept out.
 */
#define MACHINE_DESCRIPTION_STATUS_DETACHED "detached"
extern void machine_description_child_status(const of_node*child,const char*status);
/* The last reported status of a described child, or NULL. */
extern const char*machine_description_child_get_status(const of_node*child);

/*
 * Described supplies (docs/design/described-supplies.md section 3): the live
 * regulator node a devices entry names for a target's "<supply>-supply" when
 * the live DT leaves it out. 0 and *regulator set when the property resolved;
 * ENOENT otherwise (absent, unregistered, shadowed or rejected). Boot-only.
 */
extern int machine_description_supply(const of_node*target,const char*supply,of_node*regulator);
/* The consumer reports a resolved supply "pending" or "bound" (section 3.3). */
extern void machine_description_supply_status(const of_node*target,const char*supply,const char*status);
/* "resolved", "pending", "bound", "shadowed" or "rejected"; NULL when not described. */
extern const char*machine_description_supply_state(const of_node*target,const char*supply);

/*
 * Selftest only: activates a packed description set against a live tree
 * instead of the embedded set and the boot FDT. live is NULL to restore the
 * boot state. The live tree must stay valid until the next call. The plain
 * form treats the set as embedded; the _source form says whether it is.
 */
extern int machine_description_test_activate(const void*data,size_t size,const void*live);
extern int machine_description_test_activate_source(const void*data,size_t size,const void*live,bool embedded);
#endif

#endif
