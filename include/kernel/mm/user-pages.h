/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_USER_PAGES_H
#define KERNEL_MM_USER_PAGES_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

struct mm_struct;
typedef struct mm_user_pages mm_user_pages;

typedef enum mm_pin_access{
	MM_PIN_READ=1U<<0,
	MM_PIN_WRITE=1U<<1,
}mm_pin_access;

/* Owns each physical frame, resolves writable CoW first and observes source
 * PTE changes. It keeps only the mm object alive, never delays mapping exit.
 * Frame access remains safe after invalidation, but new secondary mappings
 * require valid()==true and a paired source-MM invalidation observer. */
extern mm_user_pages*mm_user_pages_pin(struct mm_struct*mm,uintn_t address,size_t size,unsigned access);
/* Retain a region with explicit holes for absent/protected source pages.
 * A requested writable region may contain individual read-only frames. */
extern mm_user_pages*mm_user_pages_pin_sparse(struct mm_struct*mm,uintn_t address,size_t size,unsigned access);
extern mm_user_pages*mm_user_pages_ref(mm_user_pages*pages);
extern void mm_user_pages_unref(mm_user_pages*pages);
extern bool mm_user_pages_valid(const mm_user_pages*pages);
extern bool mm_user_pages_allows_write(const mm_user_pages*pages);
extern bool mm_user_pages_page_writable(const mm_user_pages*pages,size_t index);
extern size_t mm_user_pages_size(const mm_user_pages*pages);
extern uintn_t mm_user_pages_phys(const mm_user_pages*pages,size_t index);

#endif
