/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_LOG_VIEWER_PRIVATE_H
#define AUXILIARYOS_USER_LOG_VIEWER_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<lvgl.h>
#include<gui/lvgl-material.h>
#include<sys/window.h>

#define LOG_VIEWER_DEFAULT_PATH "/system/log"
/* The newest lines kept; older ones are dropped as a log grows past it. */
#define LOG_VIEWER_LINES_MAX 4000U
#define LOG_VIEWER_PER_PAGE_MIN 64U
#define LOG_VIEWER_PER_PAGE_DEFAULT 128U
#define LOG_VIEWER_PER_PAGE_MAX 1000000U
#define LOG_VIEWER_PER_PAGE_SETTING "/gui/logviewer/per_page"

typedef enum log_viewer_level log_viewer_level;
typedef enum log_viewer_filter log_viewer_filter;
typedef struct log_viewer_line log_viewer_line;
typedef struct log_viewer_model log_viewer_model;
typedef struct log_viewer_ui log_viewer_ui;

/* The kernel's levels, least to most severe. */
enum log_viewer_level{
	LOG_VIEWER_LEVEL_NONE,
	LOG_VIEWER_LEVEL_VERBOSE,
	LOG_VIEWER_LEVEL_DEBUG,
	LOG_VIEWER_LEVEL_INFO,
	LOG_VIEWER_LEVEL_NOTICE,
	LOG_VIEWER_LEVEL_WARNING,
	LOG_VIEWER_LEVEL_ERROR,
	LOG_VIEWER_LEVEL_CRITICAL,
	LOG_VIEWER_LEVEL_ALERT,
	LOG_VIEWER_LEVEL_EMERGENCY,
};

enum log_viewer_filter{
	LOG_VIEWER_FILTER_ALL,
	LOG_VIEWER_FILTER_WARNINGS,
	LOG_VIEWER_FILTER_ERRORS,
	LOG_VIEWER_FILTER_COUNT,
};

/* A line of the log: its time and message point into the model's text. */
struct log_viewer_line{
	const char*time;
	const char*message;
	log_viewer_level level;
	uint64_t sequence;
	/* The record of the kernel's log it is of; 0 for a line of a file. */
	uint64_t record;
};

struct log_viewer_model{
	char*text;
	size_t length;
	size_t capacity;
	uint64_t source_epoch;
	log_viewer_line*lines;
	size_t count;
	size_t line_capacity;
	/* Where the kernel's log was read up to. */
	uint64_t cursor;
	uint64_t cursor_epoch;
	uint64_t cleared;
	/* The oldest record it still kept then. */
	uint64_t oldest;
};

struct log_viewer_ui{
	log_viewer_model model;
	const char*path;
	log_viewer_filter filter;
	/* Only lines holding these words, when a host sets them. */
	const char*query;
	lv_obj_t*screen;
	lv_obj_t*table;
	aux_m3_recycler*recycler;
	lv_obj_t*status;
	lv_obj_t*chips[LOG_VIEWER_FILTER_COUNT];
	lv_obj_t*pager;
	lv_obj_t*page_label;
	lv_obj_t*slider;
	lv_obj_t*control_dialog;
	lv_obj_t*control_field;
	/* The model line each table row shows. */
	size_t*rows;
	size_t row_count;
	size_t row_capacity;
	size_t per_page;
	size_t page;
	size_t page_count;
	size_t matching;
	bool pager_updating;
	uint64_t epoch;
	uint32_t font_px;
	int32_t pinch_ids[2];
	int32_t pinch_x[2];
	int32_t pinch_y[2];
	uint8_t pinch_count;
	uint32_t pinch_start_dist;
	uint32_t pinch_start_font;
	char summary[64];
};

extern log_viewer_level log_viewer_parse_level(const char*word,size_t length);
/* Splits text into lines, keeping the newest LOG_VIEWER_LINES_MAX; the model owns text after. */
extern int log_viewer_model_set(log_viewer_model*model,char*text,size_t length);
/* Everything path has to read now, as one log: 0, or -1 and errno. */
extern int log_viewer_model_load(log_viewer_model*model,const char*path);
extern void log_viewer_model_clear(log_viewer_model*model);
/*
 * What the kernel's log has gained past the cursor of at, or all of it where whole
 * is set, into an empty model: 0, or -1 and errno. Reads nothing else of at.
 */
extern int log_viewer_model_gain(
	const log_viewer_model*at,log_viewer_model*added,bool*whole
);
/*
 * Adds the lines gained and drops those the log no longer keeps, or takes added in
 * place of the model where whole is set: 1 with a change, 0 without, or -1. added is
 * empty after.
 */
extern int log_viewer_model_merge(
	log_viewer_model*model,log_viewer_model*added,bool whole
);
/* Both of these at once. */
extern int log_viewer_model_follow(log_viewer_model*model);
extern bool log_viewer_line_shown(const log_viewer_line*line,log_viewer_filter filter);

extern void log_viewer_ui_init(log_viewer_ui*ui,const char*path);
extern void log_viewer_ui_destroy(log_viewer_ui*ui);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void log_viewer_ui_build(lv_obj_t*screen,void*opaque);
extern int log_viewer_ui_event(const struct window_event*event,void*opaque);
/* Pages a set of matching lines; page is one-based and empty input has no pages. */
extern size_t log_viewer_page_count(size_t lines,size_t per_page);
extern size_t log_viewer_page_clamp(size_t page,size_t pages);
/* The matching line where page starts and how many it holds. */
extern size_t log_viewer_page_first(
	size_t page,size_t per_page,size_t lines,size_t*count
);
/* Reads the log again and shows what the filter keeps: 0, or -1 and errno. */
extern int log_viewer_ui_reload(log_viewer_ui*ui);
extern void log_viewer_ui_set_filter(log_viewer_ui*ui,log_viewer_filter filter);
extern size_t log_viewer_ui_set_per_page(log_viewer_ui*ui,size_t per_page);
extern int log_viewer_ui_set_page(log_viewer_ui*ui,size_t page);
/* Merges what a host read on another thread and shows it, the newest page if asked: 0, or -1 and errno. */
extern int log_viewer_ui_merge(
	log_viewer_ui*ui,log_viewer_model*added,bool whole,bool newest
);
/* Says on the count line that errno kept the log from being read: -1. */
extern int log_viewer_ui_read_failed(log_viewer_ui*ui);
/* The pager's "first", "previous", "next" and "last", and the jump to the newest row. */
extern void log_viewer_ui_page_action(log_viewer_ui*ui,const char*action);
extern void log_viewer_ui_end(log_viewer_ui*ui);
/* The rows alone, as a child of parent in a host's window, after log_viewer_ui_init. */
extern lv_obj_t*log_viewer_ui_embed(log_viewer_ui*ui,lv_obj_t*parent);
/* The host's level chips, count line, page slider and page label. */
extern void log_viewer_ui_embed_chrome(
	log_viewer_ui*ui,lv_obj_t*const chips[LOG_VIEWER_FILTER_COUNT],
	lv_obj_t*status,lv_obj_t*slider,lv_obj_t*page_label
);
extern void log_viewer_ui_zoom(log_viewer_ui*ui,int delta);
/*
 * The command line of the log viewer: 0, 1 for --help and -1 for a bad one.
 * path stays argv's, and is NULL with no FILE.
 */
extern int log_viewer_parse_options(
	int argc,char**argv,unsigned*output,bool*once,const char**path
);
extern void log_viewer_settings_load(size_t*per_page);
extern int log_viewer_settings_save(size_t per_page);

#endif
