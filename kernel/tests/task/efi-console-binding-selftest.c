/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-conin-test"
#include"../../uefi/providers/console/console-private.h"
#include"../../uefi/providers/console/keyboard-route.h"
#include<kernel/tests/selftest.h>
#include<kernel/tty/tty.h>

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static void release_domain(void*context){
	efi_domain_unref(context);
}

static task*prepare(efi_domain*domain,file*input,const char*expected){
	file*pin=file_ref(input);
	if(fd_install_at(0,pin,0)<0){file_unref(pin);return NULL;}
	char*argv[]={"/efi/conin-probe.efi",(char*)expected,NULL};
	return user_task_create_format_args("efi-conin-probe",argv[0],argv,NULL,
		"efi-arm64",efi_domain_ref(domain),release_domain);
}

static void finish(task*child,const char*message){
	if(!child){check(false,message);return;}
	task*pin=task_get(child);
	int code=-1;
	check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,message);
	task_put(pin);
}

static void physical_key(efi_domain*domain,char16 value){
	efi_key_data key={.key.unicode_char=value};
	efi_console_route_key(domain,&key);
}

static unsigned input_count(efi_console_state*state){
	unsigned count=0;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->inputs);l;l=list_next(l))count++;
	mutex_unlock(&state->devices_lock);
	return count;
}

static void run_physical(efi_domain*domain,file*input,const char*message){
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	uint64_t args[]={state->standard_input->input_address,0};
	check(!efi_console_input(state->standard_input,EFI_CONSOLE_INPUT_RESET,args),"reset physical input before reused-runtime load");
	physical_key(domain,L'x');
	task*child=prepare(domain,input,"x");
	if(!child){check(false,message);return;}
	if(task_start(child)){user_task_discard(child);check(false,message);return;}
	finish(child,message);
}

static int binding_selftest(void){
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/conin-probe.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	passed=failed=0;
	efi_domain*domain=efi_domain_default_get();
	if(!domain)return ENOMEM;
	task*current=task_current();
	fd_table*original=current->files,*descriptors=fdtable_new();
	file*serial=NULL,*null_input=NULL;
	file*master[2]={NULL,NULL},*slave[2]={NULL,NULL};
	if(!descriptors){efi_domain_unref(domain);return ENOMEM;}
	current->files=descriptors;
	bool prepared=!fd_open_std()&&!efi_execution_tables_create(domain)&&!efi_providers_refresh(domain);
	serial=fd_get(0);
	tty_endpoint*endpoint=tty_endpoint_get_for_file(serial);
	prepared=prepared&&endpoint&&
		!file_open(NULL,&null_input,"/dev/null",FILE_READ)&&
		!pty_open_pair(&master[0],&slave[0],true)&&!pty_open_pair(&master[1],&slave[1],true);
	tty_endpoint_put(endpoint);
	check(prepared,"prepare default runtime, physical serial, null and two PTYs");
	if(!prepared)goto done;
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	void*subscription=state->standard_input->keys_rx;
	size_t written=0;
	check(!file_write(master[0],"x",1,&written)&&written==1,"queue PTY byte before actual image load");
	task*child=prepare(domain,slave[0],"x");
	if(child&&!task_start(child))finish(child,"default runtime reads PTY in real EFI image");
	else{if(child)user_task_discard(child);check(false,"start default PTY image");}
	check(!state->inputs&&!state->standard_input->stream&&state->standard_input->keys_rx==subscription,
		"image release drops private binding and retains physical subscription");
	run_physical(domain,serial,"same default runtime reads serial after PTY image release");
	file_unref(master[0]);master[0]=NULL;
	run_physical(domain,serial,"PTY HUP after release does not poison the reused runtime");
	run_physical(domain,null_input,"stdin dev/null does not replace physical ConIn");
	child=prepare(domain,slave[0],"h");
	if(child&&!task_start(child))finish(child,"active PTY EOF is confined to its image");
	else{if(child)user_task_discard(child);check(false,"start PTY EOF image");}
	run_physical(domain,serial,"serial image works after a prior image observed PTY EOF");
	file_unref(slave[0]);slave[0]=NULL;
	if(pty_open_pair(&master[0],&slave[0],true)){check(false,"replace disconnected PTY");goto done;}
	task*a=prepare(domain,slave[0],"x"),*b=prepare(domain,slave[1],"y");
	bool started_a=a&&!task_start(a),started_b=b&&!task_start(b);
	if(started_a&&started_b){
		selftest_wait_while(input_count(state)!=2)task_msleep(1);
		check(input_count(state)==2,"two actual images overlap with independent input bindings");
		run_physical(domain,serial,"serial input remains isolated while two PTY images wait");
	}
	if(started_a){
		check(!file_write(master[0],"x",1,&written)&&written==1,"feed only parallel PTY A");
		finish(a,"parallel image A reads only PTY A");
	}
	else{if(a)user_task_discard(a);check(false,"start parallel image A");}
	if(started_b){
		check(!file_write(master[1],"y",1,&written)&&written==1,"feed only parallel PTY B");
		finish(b,"parallel image B reads only PTY B");
	}
	else{if(b)user_task_discard(b);check(false,"start parallel image B");}
	check(!state->inputs&&!state->standard_input->stream&&state->standard_input->keys_rx==subscription,
		"both parallel releases leave no shared stream or lost serial subscription");
	run_physical(domain,serial,"default runtime remains usable after parallel images");
	efi_domain*again=efi_domain_default_get();
	check(again==domain&&efi_event_live(domain),"all loads reuse one live default runtime");
	efi_domain_unref(again);
	efi_domain*other=efi_domain_create(9,EFI_EXECUTION_EL0);
	bool created=other&&!efi_execution_tables_create(other);
	check(created,"create a second unredirected Runtime");
	if(created){
		uint64_t args[]={state->standard_input->input_address,0};
		check(!efi_console_input(state->standard_input,EFI_CONSOLE_INPUT_RESET,args),"reset ConIn before a foreign key");
		physical_key(other,L'n');
		check(!__atomic_load_n(&state->standard_input->key_count,__ATOMIC_ACQUIRE),
			"another Runtime's keys stay out of unredirected ConIn");
	}
	if(other){
		(void)efi_domain_destroy(other);
		efi_domain_unref(other);
	}
done:
	current->files=original;
	fdtable_unref(descriptors);
	file_unref(serial);
	file_unref(null_input);
	for(unsigned i=0;i<2;i++){file_unref(master[i]);file_unref(slave[i]);}
	efi_domain_unref(domain);
	log_info("EFI ConIn lifecycle self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_console_binding,"efi-console-binding",
	"EFI default runtime console binding self test",binding_selftest,SELFTEST_ALLOW_ENODEV);
