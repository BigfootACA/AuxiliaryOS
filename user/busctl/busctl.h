/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef BUSCTL_H
#define BUSCTL_H
#include<stdio.h>
#include<ipcbus.h>

// value.c: an argument as a value written to w, JSON or else a string; 0, or an errno with error said
extern int value_parse(ipcbus_writer*w,const char*text,char*error,size_t len);
// a value as JSON, indented by indent spaces a level, or on one line with indent less than 0
extern void value_print(FILE*f,ipcbus_view v,int indent);
// text from elsewhere, its control characters, C1 ones too, as \xNN: nothing in it acts on the terminal
extern void text_print(FILE*f,const char*s);
#endif
