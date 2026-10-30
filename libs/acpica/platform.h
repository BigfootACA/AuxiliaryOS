/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef LIBS_ACPICA_PLATFORM_H
#define LIBS_ACPICA_PLATFORM_H

/*
 * ACPICA's acenv.h selects its host defaults from compiler predefines.  The
 * kernel uses the freestanding C library headers below that selector, then
 * overrides the services whose semantics cannot be those of a user process.
 */
#define ACPI_MUTEX_TYPE              ACPI_OSL_MUTEX
#define ACPI_USE_DO_WHILE_0
#define ACPI_IGNORE_PACKAGE_RESOLUTION_ERRORS
#define USE_NATIVE_ALLOCATE_ZEROED
#define ACPI_SPINLOCK                void *
#define ACPI_SEMAPHORE               void *
#define ACPI_MUTEX                   void *
struct acpi_os_cache;
#define ACPI_CACHE_T                 struct acpi_os_cache

#endif
