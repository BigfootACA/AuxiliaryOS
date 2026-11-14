/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_TASK_ACPI_GENERATION_PRIVATE_H
#define KERNEL_TESTS_TASK_ACPI_GENERATION_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<crc.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-set.h>
#include<kernel/firmware/acpi-description.h>
#include<kernel/firmware/acpi-resource.h>
#include<kernel/firmware/aml.h>
#include"../../../firmware/acpi/acpi-private.h"

extern void acpi_generation_check(bool success,const char*description);
extern void acpi_set_tests(void);
extern void acpi_aml_tests(void);
extern void acpi_resource_tests(void);
extern void acpi_description_tests(void);
extern void acpi_transaction_tests(void);
extern void acpi_observation_tests(void);
extern int acpi_test_read_regions(void*context,uint64_t address,void*buffer,size_t size);
extern void acpi_test_export_aml(const void*data,size_t size);
/* Reports one table walk result and counts the failures. */
typedef void (*acpi_test_check)(bool success,const char*description);
/* Walks a table set the way a guest reads it; returns the failure count. */
extern unsigned acpi_test_walk_tables(acpi_snapshot*snapshot,uint64_t physical,acpi_test_check check);
/* Walks a materialized table set; returns the failure count. */
extern unsigned acpi_test_walk_regions(const acpi_region*region,acpi_test_check check);
/* Materializes a table set in fresh regions; the caller frees the data. */
extern int acpi_test_materialize(acpi_snapshot*snapshot,uint64_t physical,acpi_region*regions);

#endif
