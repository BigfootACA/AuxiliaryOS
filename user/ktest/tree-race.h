/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KTEST_TREE_RACE_H
#define _KTEST_TREE_RACE_H
#include<stdbool.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check
#define BASE "/tmp/tree-race"
#define MOUNT BASE "/fuse"
#define TOP MOUNT "/top"
#define VICTIM BASE "/victim"
#define INSIDE BASE "/inside"
#define SOURCE BASE "/source"
#define FRESH SOURCE "/fresh/mid"	/* a directory with the one file "added" */
#define OUT BASE "/out"
#define DEEP_LEVELS 400
#define MANY_FILES 3000

typedef enum scene{
	SWAP_LOOKED,	/* "mid" is a directory when first looked up, then a link out */
	SWAP_OPENED,	/* the same, from when "mid" is opened */
	FILE_LOOKED,	/* "mid" is a file when first looked up, then a link out */
	MADE_SWAPPED,	/* "mid" is a link out as soon as it is made */
	MADE_OTHER,	/* "mid" is another directory as soon as it is made */
	EMPTIED_OTHER,	/* and as soon as "keep" is removed from it */
	TOP_OTHER,	/* "top" is another directory once "keep" was read */
	LINK_MOVED,	/* "mid" is a link to INSIDE, and to VICTIM once it was read looks times */
	ABSENT_SWAPPED,	/* "keep" is not there when first looked up, then a link out */
	RECREATED,	/* what is removed from "mid" is there again */
	RENEWED,	/* and under a new name each time */
	GROWN,	/* "mid" has "added" as well later on */
	CHANGED,	/* "keep" is written to later on */
}scene;

typedef struct counts{
	unsigned unlinks;	/* files removed from "mid", but for "added" */
	unsigned rmdirs,added;	/* directories removed, and "added" */
	unsigned others,written;	/* files removed from the other "top", and written in "mid" */
}counts;

/* The scene changes once "top" was opened arm times, and "mid" looked up looks times since. */
extern int race_play(scene scene,unsigned arm,unsigned looks,int(*act)(void*arg),void*arg,counts*count);
extern int race_run(char*const argv[],int*input,int*errors);
#define RUN(...) race_run((char*[]){__VA_ARGS__,NULL},NULL,NULL)
extern void race_setup(void);
extern void fill(const char*path,const char*text);
extern bool holds(const char*path,const char*text);
extern bool absent(const char*path);
extern bool race_deep_make(const char*top);
extern bool race_deep_full(const char*top);
extern void race_many_make(void);
#endif
