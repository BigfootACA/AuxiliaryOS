/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_DESCRIPTION_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_DESCRIPTION_PRIVATE_H

#include<kernel/firmware/acpi-description.h>
#include<kernel/task/sync.h>
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define ACPI_OBJECT_LIMIT 4096U

typedef struct acpi_object_entry{
	acpi_object_description object;
	bool assigned;
}acpi_object_entry;

typedef struct acpi_description_journal{
	acpi_object_token token;
	acpi_object_description object;
	bool assigned;
	/* The journal owns the payload of a replaced object. */
	bool replaced;
}acpi_description_journal;

struct acpi_description_builder{
	mutex lock;
	acpi_description_context context;
	acpi_object_entry**entries;
	unsigned count;
	/* The transaction state keeps a failed description out of the table set. */
	unsigned mark;
	acpi_description_journal*journal;
	unsigned journal_count;
	unsigned journal_capacity;
	bool in_transaction;
	/* A builder that cannot be undone is not usable any more. */
	bool broken;
	bool sealed;
};

extern int acpi_description_check_object(const acpi_description_builder*builder,acpi_object_token token,const acpi_object_description*object);
/* A platform provider adopts the PCI host that it does not describe. */
extern int acpi_description_adopt_pci_root(
	acpi_description_builder*builder,const acpi_object_description*root,bool*adopted
);
/* A builder that cannot be undone is not usable any more. */
extern int acpi_description_check_usable(acpi_description_builder*builder);
extern int acpi_description_transaction_begin(acpi_description_builder*builder);
extern int acpi_description_transaction_commit(acpi_description_builder*builder);
extern int acpi_description_transaction_rollback(acpi_description_builder*builder);
/* Counts the payload copies the description builders own. */
extern size_t acpi_description_payload_count(void);
extern int acpi_description_check_links(const acpi_description_builder*builder);
/* Orders the platform providers by their declared order. */
extern void acpi_description_sort_providers(acpi_driver_description*providers,size_t count);
#endif
