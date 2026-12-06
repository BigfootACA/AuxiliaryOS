/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_SUBJECT_H
#define _KERNEL_SECURITY_SUBJECT_H
#include <stdint.h>

#define SECURITY_SUBJECT_SLOTS 8
struct task;
struct security_operations;
struct security_identity { uint64_t value[SECURITY_SUBJECT_SLOTS]; };
/* Module identities remain valid after their originating object is gone. */
extern void security_subject_capture(const struct task *task,struct security_identity *subject);
extern uint64_t security_identity_value(const struct security_identity *subject,
	const struct security_operations *operations);
extern void security_identity_set(struct security_identity *identity,
	const struct security_operations *operations,uint64_t value);
#endif
