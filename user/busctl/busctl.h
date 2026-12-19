/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef BUSCTL_H
#define BUSCTL_H
#include<stdio.h>
#include<ipcbus.h>

/*
 * value.c: an argument as a value written to w, JSON or else a string, which
 * strict refuses; 0, or an errno with error said
 */
extern int value_parse(ipcbus_writer*w,const char*text,bool strict,char*error,size_t len);
// close the descriptors value_parse opened, once w is sent or it will not be
extern void value_fds_close(ipcbus_writer*w);
// a value as JSON, indented by indent spaces a level, or on one line with indent less than 0
extern void value_print(FILE*f,ipcbus_view v,int indent);
// the same as a string on the heap, NULL and ENOMEM when it cannot be; free it
extern char*value_string(ipcbus_view v,int indent);
// where a printed SHM value's bytes are written, as busctl --shm-out sets it; NULL for nowhere
extern const char*value_shm_out;
// 0 when value_shm_out got exactly one SHM value, else -1 and errno; clears the count
extern int value_shm_finish(void);
// text from elsewhere, its control characters, C1 ones too, as \xNN: nothing in it acts on the terminal
extern void text_print(FILE*f,const char*s);
// the formatter regressions of the command itself
extern int busctl_selftest(void);
extern void busctl_test_record_writes_reset(void);
extern unsigned busctl_test_record_writes(void);
extern int busctl_test_json_answer(void);
#endif
