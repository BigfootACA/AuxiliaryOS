/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef X86_ACPI_READ_H
#define X86_ACPI_READ_H
#include<stdint.h>
#include<string.h>
#include<endian.h>
static inline uint16_t acpi_le16(const void*p){uint16_t v;memcpy(&v,p,sizeof(v));return le16toh(v);}
static inline uint32_t acpi_le32(const void*p){uint32_t v;memcpy(&v,p,sizeof(v));return le32toh(v);}
static inline uint64_t acpi_le64(const void*p){uint64_t v;memcpy(&v,p,sizeof(v));return le64toh(v);}
#endif
