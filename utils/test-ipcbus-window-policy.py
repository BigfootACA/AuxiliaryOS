#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Compile actual window handlers against a fake output and exercise caller UIDs."""
from pathlib import Path
import os
import subprocess

source=(Path(__file__).resolve().parent.parent/'user/window-manager/manager.c').read_text()
def function(name):
    start=source.index(name+'(')
    start=source.rfind('\n',0,start)+1
    brace=source.index('{',start)
    depth=1
    end=brace+1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}')
        end+=1
    return source[start:end]+'\n'

code=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <errno.h>
#include <stdio.h>
typedef struct {uint32_t uid,tgid;uint64_t bus;int value;} ipcbus_message;
typedef int ipcbus_call;
typedef int ipcbus_writer;
typedef struct {uint32_t id;uint64_t birth;} wm_window_ref;
typedef struct {uint32_t id;uint64_t birth;uint32_t owner_uid,owner_pid,flags,desktop_id,activity;int x,y;} gui_window_manager_window;
typedef struct {int x,y;} wm_frame_geometry;
typedef struct {bool active,closing,waiting_first_frame;wm_window_ref target;} wm_transition;
typedef struct {uint32_t id;uint64_t birth,bus;uint32_t uid,tgid;ipcbus_call*call;} wm_show_request;
typedef struct {bool active;uint32_t window_id;} wm_kiosk;
typedef struct {int manager;uint32_t ime_target,ime_last_target,raised_focus_id,shell_window_id;
 uint64_t ime_target_birth,ime_last_birth,shell_window_birth;
 bool ime_visible,ime_target_active,ime_requested,ime_terminal,ime_shown_visible,shell_window_shown,scene_dirty;
 wm_transition transition;
 wm_kiosk kiosk;
 size_t show_count;wm_show_request shows[4];} wm_state;
typedef struct {uint32_t client_id;uint64_t client_birth;bool visible,minimized;} wm_frame;
#define WINDOW_QUERY_BY_ID 1
#define WINDOW_STATE_VISIBLE 1
#define WM_SHOW_QUEUE_MAX 4U
#define WM_FRAME_REQUEST_MINIMIZE 1
#define WM_FRAME_REQUEST_TOGGLE_MAXIMIZE 2
#define WM_FRAME_REQUEST_SNAP_LEFT 3
#define WM_FRAME_REQUEST_SNAP_RIGHT 4
#define WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE 5
#define WM_RESTORE_RESULT_MINIMIZED 0
static uint32_t target;
static unsigned edits;
static unsigned geteuid(void){return 0;}
static int wm_bus_window(const ipcbus_message*m,uint32_t*id){(void)m;*id=target;return 0;}
static int32_t wm_bus_error(ipcbus_call*c,int error){(void)c;return -error;}
static int gui_window_client_manager_window(int*m,int f,int i,uint32_t id,int g,gui_window_manager_window*w){
 (void)m;(void)f;(void)i;(void)g;
 if(!id){errno=ENOENT;return -1;}
 *w=(gui_window_manager_window){.id=id,.birth=(uint64_t)id*10,
  .owner_uid=id==1?1000:1001,.owner_pid=id+20,.flags=1};return 0;
}
static bool wm_trust_shell(wm_state*s,const ipcbus_message*m){(void)s;return m->uid==0;}
static int wm_user_target(wm_state*s,const ipcbus_message*m,uint32_t id,bool shell,gui_window_manager_window*w){
 (void)s;(void)shell;
 if(gui_window_client_manager_window(NULL,0,0,id,0,w)<0)return -1;
 if(m->uid&&m->uid!=w->owner_uid){errno=EACCES;return -1;}
 return 0;
}
static int wm_owned_window(wm_state*s,const ipcbus_message*m,uint32_t id,gui_window_manager_window*w){
 return wm_user_target(s,m,id,false,w);
}
static bool wm_owned_foreground(wm_state*s,const ipcbus_message*m,const gui_window_manager_window*w){
 (void)s;return !m->uid||m->uid==w->owner_uid;
}
static bool wm_kiosk_allows_window(const wm_state*s,uint32_t id){(void)s;(void)id;return true;}
static bool wm_scene_task_window(wm_state*s,const gui_window_manager_window*w){(void)s;(void)w;return true;}
static int wm_require_shell_authority(wm_state*s,const ipcbus_message*m){
 (void)s;if(!m->uid)return 0;errno=EACCES;return -1;
}
static bool wm_minimized_remove(wm_state*s,wm_window_ref ref){(void)s;(void)ref;return false;}
static int wm_minimized_add(wm_state*s,wm_window_ref ref){(void)s;(void)ref;return 0;}
static void wm_bus_ime_update(wm_state*s){(void)s;}
static bool wm_ime_visible_now(const wm_state*s){return s->ime_visible;}
static bool wm_window_is_terminal(const gui_window_manager_window*w){(void)w;return false;}
static int wm_manager_focus(wm_state*s,uint32_t id,bool a,bool b){(void)s;(void)id;(void)a;(void)b;edits++;return 0;}
static void wm_set_ime(wm_state*s,bool visible,uint32_t id,uint64_t birth){
 edits++;s->ime_visible=visible;s->ime_target=id;s->ime_target_birth=birth;
}
static wm_frame*wm_find_frame(wm_state*s,uint32_t id){(void)s;(void)id;return NULL;}
static int wm_frame_restore(wm_state*s,wm_frame*f){(void)s;(void)f;edits++;return 0;}
static int wm_frame_set_visible(wm_state*s,wm_frame*f,bool v){(void)s;(void)f;(void)v;edits++;return 0;}
static int wm_manager_set_visible(wm_state*s,uint32_t id,bool v){(void)s;(void)id;(void)v;edits++;return 0;}
static int wm_manager_activate(wm_state*s,uint32_t id,bool v){(void)s;(void)id;(void)v;edits++;return 0;}
static void wm_transition_finish(wm_state*s,bool force){(void)s;(void)force;edits++;}
static void wm_transition_start_open(wm_state*s,const gui_window_manager_window*w){(void)s;(void)w;edits++;}
static bool wm_transition_eligible_window(const wm_state*s,const gui_window_manager_window*w){(void)s;(void)w;return true;}
static bool wm_is_fullscreen(const wm_state*s,wm_window_ref ref){(void)s;(void)ref;return false;}
static int wm_safe_area_window_geometry(wm_state*s,const gui_window_manager_window*w,bool fullscreen,wm_frame_geometry*g){
 (void)s;(void)w;(void)fullscreen;*g=(wm_frame_geometry){.x=1};return 0;
}
static int wm_manager_transform_ref(wm_state*s,wm_window_ref ref,int x,int y,int w,int h,uint8_t alpha,int e,bool c,uint32_t ms){
 (void)s;(void)ref;(void)x;(void)y;(void)w;(void)h;(void)alpha;(void)e;(void)c;(void)ms;edits++;return 0;
}
static bool window_activity_draws(uint32_t activity){(void)activity;return true;}
static int wm_sync_activity(wm_state*s){(void)s;edits++;return 0;}
static int wm_restack_cursor(wm_state*s){(void)s;edits++;return 0;}
static int wm_scene_publish(wm_state*s){(void)s;edits++;return 0;}
static int gui_window_client_manager_close_window(int*m,uint32_t id){(void)m;(void)id;edits++;return 0;}
static int wm_dispatch_frame_request(wm_state*s,uint32_t type,uint32_t id){(void)s;(void)type;(void)id;edits++;return 0;}
static int wm_dispatch_frame_request_as(wm_state*s,uint32_t type,uint32_t id,const ipcbus_message*m){(void)m;return wm_dispatch_frame_request(s,type,id);}
static bool wm_system_request_locked(wm_state*s,uint32_t id){(void)s;(void)id;return false;}
static void ipcbus_writer_init(ipcbus_writer*w,void*p,int n){(void)w;(void)p;(void)n;}
static void ipcbus_write_map_begin(ipcbus_writer*w){(void)w;}
static void ipcbus_write_map_end(ipcbus_writer*w){(void)w;}
static void wm_bus_bool(ipcbus_writer*w,const char*k,bool b){(void)w;(void)k;(void)b;}
static int32_t wm_bus_reply(ipcbus_call*c,ipcbus_writer*w){(void)c;(void)w;return 0;}
static ipcbus_call*ipcbus_defer(ipcbus_call*c){(void)c;edits++;return (void*)1;}
static int wm_show_fullscreen_window(wm_state*s,uint32_t id,bool system_surface){(void)s;(void)id;(void)system_surface;edits++;return 0;}
'''
if 'wm_bus_owned(' in source:
    code+=function('wm_bus_owned')
if 'static int wm_authorize_window_control(' in source:
    code+=function('wm_authorize_window_control')
for name in ['wm_frame_call','wm_on_ime_show','wm_on_ime_hide','wm_on_activate','wm_on_close',
             'wm_on_show','wm_on_show_fullscreen','wm_on_minimize','wm_on_toggle_maximize',
             'wm_on_snap_left','wm_on_snap_right','wm_on_restore_or_minimize']:
    code+=function(name)
code+=r'''
static unsigned failed;
static void check(bool good,const char*name){if(!good){failed++;fprintf(stderr,"FAIL %s\n",name);}}
int main(void){
 ipcbus_message owner={.uid=1000,.tgid=21},other={.uid=1001,.tgid=22},system={0};
 int32_t(*handlers[])(int,ipcbus_call*,const ipcbus_message*,void*)={wm_on_ime_show,wm_on_ime_hide,
 wm_on_activate,wm_on_close,wm_on_show,wm_on_show_fullscreen,wm_on_minimize,wm_on_toggle_maximize,
 wm_on_snap_left,wm_on_snap_right,wm_on_restore_or_minimize};
 unsigned count=sizeof(handlers)/sizeof(handlers[0]);
 for(unsigned i=0;i<count;i++){
  wm_state state={.ime_target=1,.ime_target_birth=10};target=1;edits=0;
  check(handlers[i](0,NULL,&owner,&state)==0&&edits,"own UID changes its window");
  state=(wm_state){.ime_target=1,.ime_target_birth=10};edits=0;
  check(handlers[i](0,NULL,&other,&state)==-EACCES&&!edits&&!state.show_count,"another UID cannot change the window");
  state=(wm_state){.ime_target=2};target=2;edits=0;
  check(handlers[i](0,NULL,&system,&state)==0,"service UID manages windows");
 }
 printf("WM actual handler ownership: %u failures in %u scenarios\n",failed,3*count);return !!failed;
}
'''
out=Path(os.environ['O'])
out.mkdir(exist_ok=True)
probe=out/'wm-security.c'
probe.write_text(code)
binary=out/'wm-security'
subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Wno-unused-function','-Werror',str(probe),'-o',str(binary)],check=True)
raise SystemExit(subprocess.run([str(binary)]).returncode)
