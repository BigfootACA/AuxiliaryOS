/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Preprocess contents.h into a tab-separated userspace image manifest. */

#define KIFS_STR_I(value) #value
#define KIFS_STR(value) KIFS_STR_I(value)
#define KIFS_PATH(dir,file) KIFS_STR(dir) KIFS_STR(file)

#define KIFS_FILE(id,path,dir,file,mode) \
	path "\tF\t" KIFS_PATH(dir,file) "\t" KIFS_STR(mode) "\n"
#define KIFS_DIR(path) path "\tD\t\t0555\n"
#define KIFS_MASKED_FILE(id,path,dir,file,mode) KIFS_FILE(id,path,dir,file,mode)
#define KIFS_CAP_FILE(id,path,dir,file,mode,permitted,inheritable,effective) KIFS_FILE(id,path,dir,file,mode)
#define KIFS_LINK(path,target) path "\tL\t" target "\t0777\n"
#define KIFS_TEXT(id, path, text) path "\tT\t\t0444\n"
#include"contents.h"
#ifdef KIFS_TEST_CONTENTS
#include"contents-test.h"
#endif
