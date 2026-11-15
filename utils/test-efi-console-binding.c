/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<stddef.h>
#include<errno.h>
typedef struct file{int type,refs;bool slave;}file;
typedef struct list{struct list*next;}list;
typedef struct efi_console_device efi_console_device;
typedef struct efi_console_state efi_console_state;
typedef struct efi_domain{efi_console_state*state;int event_lock;}efi_domain;
typedef struct efi_execution{efi_domain*domain;efi_console_device*console_input;}efi_execution;
struct efi_console_device{
    list node;efi_console_state*state;file*stream;void*keys_rx;
    efi_execution*input_owner;int input_lock,key_lock,notifications,decoder,source;
    void*wait_events[2];bool stream_ready,input_error,present;unsigned key_count;
};
struct efi_console_state{efi_domain*domain;efi_console_device*standard_input;list*inputs;int devices_lock;};
#define EFI_CONSOLE_FD_INPUT 0
#define EFI_CONSOLE_SOURCE_STANDARD_INPUT 1
#define EFI_CONSOLE_WAIT_COUNT 2
#define EFI_PROVIDER_CONSOLE 0
#define FILE_CHAR 1
typedef void tty_endpoint;
static file*input;
static int start_error;
static efi_console_device standard;
static efi_console_state state;
static efi_domain domain;
static efi_execution first,second;
static file pty={.type=FILE_CHAR,.refs=1,.slave=true},other={.type=FILE_CHAR,.refs=1,.slave=true};
static file null_device={.type=FILE_CHAR,.refs=1};
static file*fd_get(int fd){(void)fd;if(input)input->refs++;return input;}
static void file_unref(file*f){if(f)f->refs--;}
static inline tty_endpoint*tty_endpoint_get_for_file(file*f){(void)f;return NULL;}
static inline void tty_endpoint_put(tty_endpoint*e){(void)e;}
static inline void tty_rx_unsubscribe(void*p){(void)p;}
static inline bool pty_is_slave(file*f){return f&&f->slave;}
static void*efi_provider_state(efi_domain*d,int type){(void)type;return d->state;}
static void mutex_lock_uninterruptible(int*m){(void)m;}
static void mutex_unlock(int*m){(void)m;}
static inline void mutex_init(int*m,const char*n){(void)n;*m=0;}
static inline void spinlock_init(int*m){*m=0;}
static inline void spinlock_lock(int*m){(void)m;}
static inline void spinlock_unlock(int*m){(void)m;}
static inline void*zalloc(size_t n){return calloc(1,n);}
static inline void efi_key_notifications_init(int*n,efi_domain*d){(void)d;*n=0;}
static inline void efi_console_notifications_clear(efi_console_device*d){(void)d;}
static inline void efi_terminal_key_reset(int*d){*d=0;}
static inline bool efi_event_live(efi_domain*d){return d!=NULL;}
static inline list*list_first(list*l){return l;}
static inline list*list_next(list*l){return l->next;}
#define container_val(name,l,type,member) type*name=(type*)((char*)(l)-offsetof(type,member))
static inline void list_obj_add(list**head,list*item){item->next=*head;*head=item;}
static inline void list_obj_strip(list**head,list*item){while(*head&&*head!=item)head=&(*head)->next;if(*head)*head=item->next;}
static int efi_console_worker_start(efi_console_state*s){(void)s;return start_error;}
static void efi_console_rx_wake(void*s){(void)s;}
#if !LEGACY_BINDING
static void efi_console_unbind_input(efi_execution*image);
#endif
#include EFI_CONSOLE_BINDING_SOURCE
static int bind(efi_execution*image,file*f){
    input=f;
#if LEGACY_BINDING
    (void)image;return efi_console_bind_input(&domain);
#else
    return efi_console_bind_input(image);
#endif
}
static void unbind(efi_execution*image){
#if LEGACY_BINDING
    (void)image;
#else
    efi_console_unbind_input(image);
#endif
}
int main(int argc,char**argv){
    assert(argc==2);
    domain.state=&state;state.domain=&domain;state.standard_input=&standard;
    standard.state=&state;standard.keys_rx=&standard;standard.present=true;
    first.domain=second.domain=&domain;
    if(!strcmp(argv[1],"null")){
        assert(!bind(&first,&null_device));
        assert(!standard.stream&&!first.console_input&&standard.keys_rx);
        assert(null_device.refs==1);
    }else if(!strcmp(argv[1],"rollback")){
        start_error=ENOMEM;assert(bind(&first,&pty)==ENOMEM);
        assert(!standard.stream&&!first.console_input&&!state.inputs&&standard.keys_rx);
        assert(pty.refs==1);
    }else if(!strcmp(argv[1],"parallel")){
        assert(!bind(&first,&pty)&&!bind(&second,&other));
        assert(first.console_input&&second.console_input&&first.console_input!=second.console_input);
        assert(first.console_input->stream==&pty&&second.console_input->stream==&other);
        assert(!standard.stream&&standard.keys_rx);
        unbind(&first);assert(second.console_input->stream==&other);unbind(&second);
        assert(!state.inputs&&pty.refs==1&&other.refs==1);
    }else if(!strcmp(argv[1],"quiesce")){
        assert(!bind(&first,&pty));
#if !LEGACY_BINDING
        efi_console_quiesce_inputs(&state);
#endif
        assert(!standard.stream&&pty.refs==1);unbind(&first);
    }else{
        assert(!bind(&first,&pty));unbind(&first);
        assert(!standard.stream&&standard.keys_rx&&!first.console_input&&pty.refs==1);
        assert(!bind(&first,NULL)&&!first.console_input);
        assert(!bind(&first,&other));unbind(&first);
        assert(!state.inputs&&other.refs==1);
    }
    printf("PASS: ConIn %s\n",argv[1]);
    return 0;
}
