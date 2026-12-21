/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The loader's client for the kexec-auxos generic netlink family. Each
 * call returns 0, or -1 with errno set from the module's answer.
 */
#ifndef KEXEC_INTO_AUXOS_GENL_H
#define KEXEC_INTO_AUXOS_GENL_H
#include <stdint.h>
#include "kexec-into-auxos.h"

/* Open the socket if needed and resolve the family again; ENOENT when absent. */
extern int kia_open(void);
/*
 * Declare the plan; on success its auto destinations and claimed RAM are
 * filled in.
 */
extern int kia_plan(struct kexec_into_auxos_plan *plan);
/* Hand over seg->len bytes at data for the destination at seg->dest. */
extern int kia_segment(const struct kexec_into_auxos_segment *seg, const void *data);
/* The same, read by the module from fd at offset 0: a regular file. */
extern int kia_segment_fd(const struct kexec_into_auxos_segment *seg, int fd);
/* Close the socket; a plan it declared and did not arm is dropped. */
extern void kia_close(void);
extern int kia_arm(uint64_t entry, uint64_t dtb);
extern int kia_disarm(void);
/* Where the running kernel placed a /reserved-memory node. */
extern int kia_reserved(const char *name, uint64_t *base, uint64_t *size);
/* KEXEC_INTO_AUXOS_STATE_* */
extern int kia_state(uint32_t *state);

#endif
