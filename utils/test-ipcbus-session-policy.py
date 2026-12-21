#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise session lifecycle handlers with their own and a foreign UID."""
from pathlib import Path
import os
import subprocess

source=(Path(__file__).resolve().parent.parent/'user/desktop-session/main.c').read_text()
def function(name):
    at=source.index(name+'(')
    start=source.rfind('\n',0,at)+1
    brace=source.index('{',at)
    end=brace+1
    depth=1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}')
        end+=1
    return source[start:end]+'\n'

code=r'''
#include <stdint.h>
#include <stdbool.h>
#include <signal.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
typedef int ipcbus_call;
typedef struct {unsigned uid;} ipcbus_message;
typedef int ipcbus_value;
#define DESKTOP_SESSION_ERROR "session."
static volatile sig_atomic_t desktop_session_received_signal;
static volatile sig_atomic_t desktop_session_menu_continued;
static int desktop_session_shown_property;
static unsigned geteuid(void){return 1000;}
static int ipcbus_reply_error(ipcbus_call*c,int r,const char*n,const char*m){(void)c;(void)n;(void)m;return r;}
static ipcbus_value*ipcbus_value_int(int n){static int v;v=n;return &v;}
static int ipcbus_property_set(int p,ipcbus_value*v){(void)p;(void)v;return 0;}
static void ipcbus_value_free(ipcbus_value*v){(void)v;}
static int ipcbus_peer_component(int bus,const ipcbus_message*m,const char*s,const char*c){
 (void)bus;(void)m;(void)s;(void)c;return 0;
}
'''
if 'desktop_session_authorized(' in source:
    code+=function('desktop_session_authorized')
for name in ['desktop_session_on_logout','desktop_session_on_continue','desktop_session_on_shown']:
    code+=function(name)
code+=r'''
int main(void){
 unsigned failed=0;ipcbus_message own={1000},other={1001};
 int32_t(*handlers[])(int,ipcbus_call*,const ipcbus_message*,void*)={
 desktop_session_on_logout,desktop_session_on_continue,desktop_session_on_shown};
 for(unsigned i=0;i<3;i++){
  if(handlers[i](0,NULL,&own,NULL))failed++;
  if(handlers[i](0,NULL,&other,NULL)!=-EACCES){fprintf(stderr,"FAIL other UID can control session method %u\n",i);failed++;}
 }
 printf("session actual handlers: %u failures in 6 scenarios\n",failed);return !!failed;
}
'''
out=Path(os.environ['O'])
out.mkdir(exist_ok=True)
probe=out/'session-security.c'
probe.write_text(code)
binary=out/'session-security'
subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror',str(probe),'-o',str(binary)],check=True)
raise SystemExit(subprocess.run([str(binary)]).returncode)
