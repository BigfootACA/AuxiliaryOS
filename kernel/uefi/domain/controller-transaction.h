/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_CONTROLLER_TRANSACTION_H
#define KERNEL_UEFI_CONTROLLER_TRANSACTION_H

#include"domain-private.h"

typedef struct efi_controller_transaction{
	list node;
	list wait_node;
	uintn_t controller;
	uintn_t actor;
	uintn_t waiting_for;
	unsigned users;
	bool acquired;
}efi_controller_transaction;

extern efi_status efi_controller_transaction_acquire(efi_domain*domain,efi_controller_transaction*transaction,uintn_t actor,uintn_t controller);
extern void efi_controller_transaction_release(efi_domain*domain,efi_controller_transaction*transaction);

#endif
