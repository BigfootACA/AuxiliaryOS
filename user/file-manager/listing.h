/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_LISTING_H
#define AUXILIARYOS_USER_FILE_MANAGER_LISTING_H

#include <gui/file-manager.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* A whole directory or search result, without the model's page limit. */
typedef struct file_manager_item file_manager_item;
typedef struct file_manager_listing file_manager_listing;
typedef bool (*file_manager_listing_cancel_fn)(void *opaque);

struct file_manager_item {
	gui_file_manager_entry entry;
	/* One of the listing's directories. */
	const char *directory;
};

struct file_manager_listing {
	file_manager_item *items;
	size_t count, capacity;
	char **directories;
	size_t directory_count, directory_capacity;
	size_t selected_count, anchor, cursor;
	/* Subdirectories a search could not read. */
	size_t unreadable;
	/* The limit was reached. */
	bool truncated;
};

extern void file_manager_listing_init(file_manager_listing *listing);
extern void file_manager_listing_release(file_manager_listing *listing);
extern int file_manager_listing_load(file_manager_listing *listing,
	const gui_file_manager_backend_ops *backend, const char *path,
	bool hidden, size_t limit);
/* Names containing query, without case, in root and below. ECANCELED when stopped. */
extern int file_manager_listing_search(file_manager_listing *listing,
	const gui_file_manager_backend_ops *backend, const char *root,
	const char *query, bool hidden, size_t limit,
	file_manager_listing_cancel_fn cancelled, void *opaque);
extern int file_manager_listing_sort(file_manager_listing *listing,
	gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction);
extern int file_manager_listing_path(const file_manager_listing *listing,
	size_t index, char *path, size_t size);
extern ssize_t file_manager_listing_find(const file_manager_listing *listing,
	const char *path);
/* Select in listing what was selected in old, by directory and name. */
extern int file_manager_listing_carry(file_manager_listing *listing,
	const file_manager_listing *old);
extern int file_manager_listing_select(file_manager_listing *listing,
	size_t index, gui_file_manager_selection_mode mode);
extern int file_manager_listing_select_all(file_manager_listing *listing);
extern void file_manager_listing_select_none(file_manager_listing *listing);

#endif
