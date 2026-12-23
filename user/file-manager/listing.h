/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_LISTING_H
#define AUXILIARYOS_USER_FILE_MANAGER_LISTING_H

#include <gui/file-manager.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/*
 * A directory or search result without the model's page limit, read and sorted
 * in steps. Entries are stored once, in blocks that never move, and shown
 * through an index.
 *
 * One thread owns the listing. Only file_manager_listing_step() may run on
 * another one, and meanwhile the owner keeps to what is already published:
 * it reads and selects shown entries, but does not publish or release.
 */
#define FILE_MANAGER_LISTING_BLOCK  4096U
#define FILE_MANAGER_LISTING_BLOCKS 256U
#define FILE_MANAGER_LISTING_NONE   UINT32_MAX

#define FILE_MANAGER_LISTING_HIDDEN      (1U << 0)
#define FILE_MANAGER_LISTING_DIRECTORIES (1U << 1)

typedef struct file_manager_item file_manager_item;
typedef struct file_manager_kept file_manager_kept;
typedef struct file_manager_listing file_manager_listing;
typedef bool (*file_manager_listing_cancel_fn)(void *opaque);

struct file_manager_item {
	gui_file_manager_entry entry;
	/* One of the listing's directories. */
	const char *directory;
};

struct file_manager_listing {
	file_manager_item *blocks[FILE_MANAGER_LISTING_BLOCKS];
	/* Entries read; the step appends. */
	size_t stored;
	/* What is shown, and what the last step would show. */
	uint32_t *order, *next;
	size_t count, next_count;
	gui_file_manager_sort_field field, step_field;
	gui_file_manager_sort_direction direction, step_direction;

	const gui_file_manager_backend_ops *backend;
	char **directories;
	size_t directory_count, directory_capacity, directory_next;
	void *handle;
	/* A search, or NULL for one directory. */
	char *query;
	unsigned flags;
	size_t limit;

	/* The selection to restore as entries arrive, sorted by path. */
	file_manager_kept *kept;
	size_t kept_count, kept_capacity;
	uint32_t found_cursor, found_anchor;

	size_t selected_count;
	/* Entries, not positions. */
	uint32_t anchor, cursor;
	/* The user has selected something since; nothing more is restored. */
	bool touched;
	bool finished, truncated;
	/* Subdirectories a search could not read. */
	size_t unreadable;
};

extern void file_manager_listing_init(file_manager_listing *listing);
extern void file_manager_listing_release(file_manager_listing *listing);
/* Opens root; with a query, names containing it, without case, are found below. */
extern int file_manager_listing_open(file_manager_listing *listing,
	const gui_file_manager_backend_ops *backend, const char *root,
	const char *query, unsigned flags, size_t limit);
/*
 * The same in two parts: preparing reaches no filesystem, starting opens root and
 * may wait for it.
 */
extern int file_manager_listing_prepare(file_manager_listing *listing,
	const gui_file_manager_backend_ops *backend, const char *root,
	const char *query, unsigned flags, size_t limit);
extern int file_manager_listing_start(file_manager_listing *listing);
/* Keep what old has selected. */
extern int file_manager_listing_keep(file_manager_listing *listing,
	const file_manager_listing *old);
/* The order the next step produces. */
extern void file_manager_listing_order(file_manager_listing *listing,
	gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction);
/* Read one batch and arrange it. ECANCELED when stopped. */
extern int file_manager_listing_step(file_manager_listing *listing,
	file_manager_listing_cancel_fn cancelled, void *opaque);
extern void file_manager_listing_publish(file_manager_listing *listing);
/* Whether another step is wanted. */
extern bool file_manager_listing_pending(const file_manager_listing *listing,
	gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction);

extern const file_manager_item *file_manager_listing_at(
	const file_manager_listing *listing, size_t position);
extern int file_manager_listing_path(const file_manager_listing *listing,
	size_t position, char *path, size_t size);
extern ssize_t file_manager_listing_find(const file_manager_listing *listing,
	const char *path);
extern ssize_t file_manager_listing_cursor(const file_manager_listing *listing);
extern int file_manager_listing_select(file_manager_listing *listing,
	size_t position, gui_file_manager_selection_mode mode);
extern int file_manager_listing_select_all(file_manager_listing *listing);
extern void file_manager_listing_select_none(file_manager_listing *listing);

#endif
