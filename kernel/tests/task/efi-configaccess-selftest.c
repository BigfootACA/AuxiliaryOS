/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-configaccess-test"
#include"../../uefi/providers/hii/form-browser-private.h"
#include"../../uefi/providers/hii/config-private.h"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/domain/domain-private.h"
#include"../../../utils/efi-fixtures/config-access-contract.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release(void*data){
	efi_domain_unref(data);
}

static bool browser_ready(efi_form_browser_state*browser,task*child){
	task*pin=task_get(child);
	bool ready=false;
	for(unsigned i=0;i<5000;i++){
		if(efi_hii_browser_ready(browser)){
			ready=true;
			break;
		}
		if(pin->state==TASK_ZOMBIE)break;
		task_msleep(1);
	}
	task_put(pin);
	return ready;
}

static efi_hii_browser_session*browser_session(efi_form_browser_state*browser){
	mutex_lock_uninterruptible(&browser->lock);
	efi_hii_browser_session*session=browser->session;
	mutex_unlock(&browser->lock);
	return session;
}

static bool browser_session_changed(
	efi_form_browser_state*browser,efi_hii_browser_session*previous,task*child
){
	task*pin=task_get(child);
	bool changed=false;
	for(unsigned i=0;i<5000;i++){
		efi_hii_browser_session*session=browser_session(browser);
		if(session&&session!=previous){
			changed=true;
			break;
		}
		if(pin->state==TASK_ZOMBIE)break;
		task_msleep(1);
	}
	task_put(pin);
	return changed;
}

static void concurrent_send_form(efi_form_browser_state*browser){
	efi_hii_database*hii=browser->hii;
	efi_provider_instance*instance=efi_provider_call_get(
		hii->domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
	);
	if(!check(instance!=NULL,"acquire HII database for concurrent SendForm"))return;
	efi_hii_list*source=NULL;
	for(list*entry=list_first(hii->lists);entry;entry=list_next(entry)){
		efi_hii_list*record=container_of(entry,efi_hii_list,node);
		if(record->live&&record->driver){source=record;break;}
	}
	efi_hii_list*record=source?zalloc(sizeof(*record)):NULL;
	bool linked=false;
	if(record){
		record->bytes=malloc(source->size);
		if(record->bytes){
			memcpy(record->bytes,source->bytes,source->size);
			record->size=source->size;
			record->handle=efi_hii_handle_new();
			record->live=true;
			list_obj_add(&hii->lists,&record->node);
			linked=true;
		}
	}
	efi_provider_call_put(hii->domain,instance);
	if(!check(record&&record->bytes,"prepare independent concurrent package list"))goto done;
	uintn_t local=0;
	if(!check(efi_domain_allocate_owned(hii->domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)==EFI_SUCCESS,
		"allocate concurrent SendForm arguments"))goto done;
	static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
	memcpy((void*)mm_phys_to_virt(local),&record->handle,sizeof(record->handle));
	memcpy((void*)mm_phys_to_virt(local+32),&guid,sizeof(guid));
	uint64_t args[]={browser->interface,local,1,local+32,1,0,0};
	check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_SEND_FORM,args)==EFI_ACCESS_DENIED,
		"unrelated concurrent SendForm cannot replace the active session");
	uintn_t capacity=256;
	memcpy((void*)mm_phys_to_virt(local+64),&capacity,sizeof(capacity));
	uint64_t callback[]={browser->interface,local+64,local+128,true,0,0};
	check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,callback)==EFI_SUCCESS,
		"concurrent BrowserCallback reads the active session");
	(void)efi_domain_free_owned(hii->domain,local,1);
done:
	if(record){
		instance=efi_provider_call_get(hii->domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT);
		if(instance){
			if(linked)list_obj_strip(&hii->lists,&record->node);
			linked=false;
			efi_provider_call_put(hii->domain,instance);
		}
		if(!linked){
			free(record->bytes);
			free(record);
		}
	}
}

static void native(const char*mode){
	if(mode)log_info("testing ConfigAccess request %s",mode);
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create ConfigAccess Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish ConfigAccess browser protocols"))goto done;
	uintn_t events[2]={0};
	if(mode&&(mode[0]=='m'||mode[0]=='k'||mode[0]=='c'||mode[0]=='o'||mode[0]=='i'||mode[0]=='y'||mode[0]=='z'||mode[0]=='H'||mode[0]=='L'||mode[0]=='K')){
		static const efi_guid guid=CONFIG_BROWSER_FORMSET_GUID;
		if(!check(efi_event_create(domain,0,0,0,0,&events[0])==EFI_SUCCESS&&
			efi_event_create(domain,0,0,0,0,&events[1])==EFI_SUCCESS&&
			efi_variable_set(domain,L"ConfigSync",&guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,
				sizeof(events),events)==EFI_SUCCESS,"prepare concurrent callback events"))goto done;
	}
	efi_form_browser_state*browser=efi_provider_state(domain,EFI_PROVIDER_FORM_BROWSER);
	if(!check(browser!=NULL,"locate ConfigAccess FormBrowser state"))goto done;
	char*argv[]={"/efi/config-browser-probe.efi",(char*)mode,NULL};
	task*child=user_task_create_format_args(
		"efi-configaccess",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release
	);
	if(!check(child!=NULL,"load ConfigAccess browser fixture"))goto done;
	if(check(!task_start(child),"start ConfigAccess browser fixture")){
		if(mode&&mode[0]=='L'){
			size_t index=0;
			check(efi_event_wait(domain,events,1,&index)==EFI_SUCCESS,"wait for pending extraction");
			uintn_t local=0;
			if(check(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)==EFI_SUCCESS,
				"allocate pending extraction update")){
				static const char16 body[]=L"OFFSET=0&WIDTH=1&VALUE=05";
				uintn_t capacity=sizeof(body);
				memcpy((void*)mm_phys_to_virt(local),&capacity,sizeof(capacity));
				memcpy((void*)mm_phys_to_virt(local+64),body,sizeof(body));
				uint64_t args[]={browser->interface,local,local+64,false,0,0};
				check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,args)==EFI_SUCCESS,
					"edit while extraction is pending");
				(void)efi_domain_free_owned(domain,local,1);
			}
			check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"resume extraction");
		}
		if(mode&&(mode[0]=='w'||mode[0]=='g'||mode[0]=='E')){
			check(!browser_ready(browser,child),"failed extraction never publishes an editable form");
			int code=-1;
			check(!task_join(child,&code)&&!code,"failed extraction is returned to SendForm");
			efi_hii_browser_session*session=browser_session(browser);
			efi_hii_ifr_store*store=session?efi_hii_ifr_store_find(session->set,1):NULL;
			check(store&&!store->loaded,"failed extraction does not publish a committed snapshot");
			if(mode[0]=='E')check(session&&!session->storage&&!session->active,
				"EFI_NOT_READY extraction closes and releases its operation");
			efi_hii_browser_clear(browser);
			goto done;
		}
		if(check(browser_ready(browser,child),"ConfigAccess SendForm reaches callback-ready state")){
			if(mode&&mode[0]=='L'){
				efi_hii_browser_session*session=browser_session(browser);
				efi_hii_ifr_question*question=efi_hii_ifr_question_find(session->set,1);
				check(question->value.u8==5&&question->changed&&question->revision,
					"reload retains concurrent BrowserCallback edit and revision");
				efi_key_data submit={.key={.scan_code=SCAN_F10}};
				check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"submit pending extraction edit");
			}else if(mode&&(mode[0]=='J'||mode[0]=='K')){
				efi_hii_browser_session*session=browser_session(browser);
				efi_hii_ifr_question*first=efi_hii_ifr_question_find(session->set,1);
				efi_hii_ifr_question*second=efi_hii_ifr_question_find(session->set,2);
				if(mode[0]=='K'){
					uintn_t timer=0,waits[2]={events[0],0};
					size_t index=0;
					bool reached=efi_event_create(domain,EVT_TIMER,0,0,0,&timer)==EFI_SUCCESS&&
						efi_event_set_timer(domain,timer,timer_relative,50000000)==EFI_SUCCESS;
					waits[1]=timer;
					reached=reached&&efi_event_wait(domain,waits,2,&index)==EFI_SUCCESS&&index==0;
					check(reached,"pause the second question RETRIEVE before editing");
					if(timer)(void)efi_event_close(domain,timer);
					if(!reached){
						(void)efi_event_signal(domain,events[1]);
						efi_hii_browser_clear(browser);
						goto wait_child;
					}
					uintn_t local=0;
					bool updated=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)==EFI_SUCCESS;
					if(updated){
						static const char16 body[]=L"OFFSET=1&WIDTH=1&VALUE=05";
						uintn_t capacity=sizeof(body);
						memcpy((void*)mm_phys_to_virt(local),&capacity,sizeof(capacity));
						memcpy((void*)mm_phys_to_virt(local+64),body,sizeof(body));
						uint64_t args[]={browser->interface,local,local+64,false,0,0};
						updated=efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,args)==EFI_SUCCESS;
						(void)efi_domain_free_owned(domain,local,1);
					}
					check(updated,"edit the second question while RETRIEVE is pending");
					if(!updated){
						(void)efi_event_signal(domain,events[1]);
						efi_hii_browser_clear(browser);
						goto wait_child;
					}
				}
				mutex_lock_uninterruptible(&session->lock);
				if(mode[0]=='J')second->maximum=0,second->value.u8=1;
				else{
					efi_hii_ifr_default*value=zalloc(sizeof(*value));
					efi_hii_ifr_expr*expr=zalloc(sizeof(*expr));
					if(value&&expr){
						expr->opcode=0xff;
						value->expr=expr;
						list_obj_add(&second->defaults,&value->node);
						second->store=0;
					}else{free(value);free(expr);}
					check(value&&expr,"prepare failing discard expression");
				}
				mutex_unlock(&session->lock);
				if(mode[0]=='K')check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"resume the pending RETRIEVE");
				efi_key_data change={.key={.unicode_char='+'}};
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"request operation through callback");
				for(unsigned i=0;i<5000&&__atomic_load_n(&session->active,__ATOMIC_ACQUIRE);i++)task_msleep(1);
				bool ended=!__atomic_load_n(&session->active,__ATOMIC_ACQUIRE);
				check(ended,"failed action request returns to SendForm");
				if(mode[0]=='K')check(first->value.u8==7&&first->changed&&second->value.u8==5&&second->changed,
					"failed discard preserves every edit");
				if(!ended)efi_hii_browser_clear(browser);
			}else if(mode&&(mode[0]=='F'||mode[0]=='G')){
				efi_key_data defaults={.key={.scan_code=SCAN_F9}};
				efi_key_data submit={.key={.scan_code=SCAN_F10}};
				check(efi_hii_browser_key(browser,&defaults)==EFI_SUCCESS,"load defaults for routed storage");
				check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"submit routed defaults");
			}else if(mode&&mode[0]=='t'){
				efi_key_data edit_string={.key={.unicode_char='X'}};
				efi_key_data next={.key={.scan_code=SCAN_DOWN}};
				efi_key_data edit_password={.key={.unicode_char='Y'}};
				efi_key_data submit={.key={.scan_code=SCAN_F10}};
				check(efi_hii_browser_key(browser,&edit_string)==EFI_SUCCESS,"edit callback string");
				check(efi_hii_browser_key(browser,&next)==EFI_SUCCESS,"select callback password");
				check(efi_hii_browser_key(browser,&edit_password)==EFI_SUCCESS,"edit callback password");
				check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"submit callback strings");
			}else if(mode&&(mode[0]=='o'||mode[0]=='i'||mode[0]=='y'||mode[0]=='z')){
				efi_key_data change={.key={.unicode_char='+'}};
				efi_key_data submit={.key={.scan_code=SCAN_F10}};
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"start the first routed submit");
				uintn_t timer=0,waits[2]={events[0],0};
				size_t index=0;
				bool reached=efi_event_create(domain,EVT_TIMER,0,0,0,&timer)==EFI_SUCCESS&&
					efi_event_set_timer(domain,timer,timer_relative,50000000)==EFI_SUCCESS;
				waits[1]=timer;
				reached=reached&&efi_event_wait(domain,waits,2,&index)==EFI_SUCCESS&&index==0;
				check(reached,"first RouteConfig reaches the synchronization point");
				if(reached){
					if(mode[0]=='y'||mode[0]=='z'){
						check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"queue a submit during the first route");
						if(mode[0]=='z')check(!efi_domain_terminate(domain),"terminate during a suspended route");
						else{
							efi_hii_browser_clear(browser);
							check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"resume the cleared route");
						}
						if(timer)(void)efi_event_close(domain,timer);
						goto wait_child;
					}
					efi_hii_browser_session*session=browser_session(browser);
					efi_hii_ifr_question*question=efi_hii_ifr_question_find(session->set,1);
					efi_hii_ifr_store*store=efi_hii_ifr_store_find(session->set,1);
					check(store->data[question->offset]==3&&question->value.u8==7&&question->changed,
						"in-flight route keeps committed and edit snapshots distinct");
					if(mode[0]=='i')check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"queue second submit");
					uintn_t local=0;
					if(check(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)==EFI_SUCCESS,
						"allocate in-flight update")){
						const char16*body=mode[0]=='i'?L"One=05":L"OFFSET=0&WIDTH=1&VALUE=05";
						uintn_t capacity=(wcslen(body)+1)*sizeof(char16);
						memcpy((void*)mm_phys_to_virt(local),&capacity,sizeof(capacity));
						memcpy((void*)mm_phys_to_virt(local+64),body,capacity);
						uint64_t args[]={browser->interface,local,local+64,false,0,0};
						check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,args)==EFI_SUCCESS,
							"edit the same question while RouteConfig is in flight");
						(void)efi_domain_free_owned(domain,local,1);
					}
					if(mode[0]=='o')check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"queue second submit");
					check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"resume the first route");
				}else{
					efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
					(void)efi_hii_browser_key(browser,&cancel);
				}
				if(timer)(void)efi_event_close(domain,timer);
			}else if(mode&&(mode[0]=='b'||mode[0]=='j'||mode[0]=='h'||mode[0]=='n'||
					mode[0]=='l'||mode[0]=='f'||mode[0]=='N'||mode[0]=='A'||mode[0]=='B'||
					mode[0]=='H'||mode[0]=='I')){
				if(mode[0]=='A'){
					uintn_t local=0;
					if(check(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)==EFI_SUCCESS,
						"allocate aliased BrowserCallback arguments")){
						uintn_t capacity=256;
						memcpy((void*)mm_phys_to_virt(local),&capacity,sizeof(capacity));
						uint64_t args[]={browser->interface,local,local+64,true,0,0};
						check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,args)==EFI_SUCCESS&&
							!wcscmp((void*)mm_phys_to_virt(local+64),L"One=03&Three=02"),
							"BrowserCallback returns each shared name once");
						static const char16 change[]=L"One=05";
						capacity=sizeof(change);
						memcpy((void*)mm_phys_to_virt(local),&capacity,sizeof(capacity));
						memcpy((void*)mm_phys_to_virt(local+64),change,sizeof(change));
						args[3]=false;
						efi_hii_browser_session*session=browser_session(browser);
						efi_hii_ifr_question*first=efi_hii_ifr_question_find(session->set,1);
						efi_hii_ifr_question*second=efi_hii_ifr_question_find(session->set,2);
						check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,args)==EFI_SUCCESS&&
							first->value.u8==5&&second->value.u8==5,"BrowserCallback synchronizes shared names");
						(void)efi_domain_free_owned(domain,local,1);
					}
				}
				efi_key_data change={.key={.unicode_char='+'}};
				efi_key_data submit={.key={.scan_code=SCAN_F10}};
				efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"edit buffer varstore");
				if(mode[0]!='j'&&mode[0]!='l')check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"submit routed varstore");
				if(mode[0]=='j'||mode[0]=='l')check(efi_hii_browser_key(browser,&cancel)==EFI_SUCCESS,"discard routed varstore");
				if(mode[0]=='H'){
					size_t index=0;
					uintn_t timer=0,waits[2]={events[0],0};
					bool reached=efi_event_create(domain,EVT_TIMER,0,0,0,&timer)==EFI_SUCCESS&&
						efi_event_set_timer(domain,timer,timer_relative,50000000)==EFI_SUCCESS;
					waits[1]=timer;
					reached=reached&&efi_event_wait(domain,waits,2,&index)==EFI_SUCCESS&&index==0;
					check(reached,"provider reports failed write to caller");
					if(timer)(void)efi_event_close(domain,timer);
					if(!reached)goto wait_child;
					efi_hii_browser_session*session=browser_session(browser);
					efi_hii_ifr_question*question=efi_hii_ifr_question_find(session->set,1);
					efi_hii_ifr_store*store=efi_hii_ifr_store_find(session->set,1);
					check(store->data[question->offset]==3&&question->value.u8==7&&question->changed,
						"failed provider write preserves committed and dirty edit");
					check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"allow retry after failed SendForm");
					if(check(browser_session_changed(browser,session,child)&&browser_ready(browser,child),"retry opens a ready session")){
						session=browser_session(browser);
						question=efi_hii_ifr_question_find(session->set,1);
						check(question->value.u8==7&&question->changed,"retry retains failed dirty edit");
						check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"resubmit failed edit");
					}
				}
			}else if(mode){
				efi_key_data change={.key={.unicode_char='+'}};
				efi_key_data next={.key={.scan_code=SCAN_DOWN}};
				efi_key_data enter={.key={.unicode_char=CHAR_CARRIAGE_RETURN}};
				efi_key_data finish={.key={.scan_code=mode[0]=='d'?SCAN_F10:SCAN_ESC}};
				check(efi_hii_browser_key(browser,&next)==EFI_SUCCESS,"select the second question");
				check(efi_hii_browser_key(browser,&next)==EFI_SUCCESS,"select the form reference");
				check(efi_hii_browser_key(browser,&enter)==EFI_SUCCESS,"navigate to the other form");
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"edit the other form");
				check(efi_hii_browser_key(browser,&next)==EFI_SUCCESS,"select the return reference");
				check(efi_hii_browser_key(browser,&enter)==EFI_SUCCESS,"return to the first form");
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"queue action request change");
				if(mode[0]=='m'||mode[0]=='k'||mode[0]=='c'){
					size_t index=0;
					check(efi_event_wait(domain,events,1,&index)==EFI_SUCCESS,"wait for the suspended callback");
					if(mode[0]=='k'){
						check(!efi_domain_terminate(domain),"terminate during a suspended callback");
						goto wait_child;
					}
					if(mode[0]=='c'){
						efi_hii_browser_clear(browser);
						check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"resume the cleared callback");
						goto wait_child;
					}
					uintn_t local=0;
					if(check(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&local)==EFI_SUCCESS,
						"allocate concurrent update arguments")){
						static const char16 body[]=L"OFFSET=0&WIDTH=1&VALUE=05";
						uintn_t capacity=sizeof(body);
						memcpy((void*)mm_phys_to_virt(local),&capacity,sizeof(capacity));
						memcpy((void*)mm_phys_to_virt(local+64),body,sizeof(body));
						uint64_t args[]={browser->interface,local,local+64,false,0,0};
						check(efi_hii_browser_method(NULL,browser,EFI_FORM_BROWSER_BROWSER_CALLBACK,args)==EFI_SUCCESS,
							"modify a question while its callback is suspended");
						(void)efi_domain_free_owned(domain,local,1);
					}
					check(efi_event_signal(domain,events[1])==EFI_SUCCESS,"resume the suspended callback");
					efi_key_data submit={.key={.scan_code=SCAN_F10}};
					check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"submit the concurrent edit");
				}
				if(mode[0]=='a'||mode[0]=='d'||mode[0]=='q'||mode[0]=='e')
					check(efi_hii_browser_key(browser,&finish)==EFI_SUCCESS,"finish non-exiting action request");
			}else{
				efi_hii_browser_session*outer=browser_session(browser);
				concurrent_send_form(browser);
				efi_key_data next={.key={.scan_code=SCAN_DOWN}};
				efi_key_data change={.key={.unicode_char='+'}};
				efi_key_data cancel={.key={.scan_code=SCAN_ESC}};
				efi_key_data enter={.key={.unicode_char=CHAR_CARRIAGE_RETURN}};
				efi_key_data submit={.key={.scan_code=SCAN_F10}};
				check(efi_hii_browser_key(browser,&next)==EFI_SUCCESS,"select second callback question");
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"queue callback question change");
				if(check(browser_session_changed(browser,outer,child),"nested SendForm publishes its own session")){
					efi_hii_browser_session*nested=browser_session(browser);
					check(efi_hii_browser_key(browser,&cancel)==EFI_SUCCESS,"close nested SendForm");
					check(browser_session_changed(browser,nested,child)&&browser_session(browser)==outer,
						"nested SendForm restores the outer session");
				}
				check(efi_hii_browser_key(browser,&change)==EFI_SUCCESS,"queue change after callback rejection");
				check(efi_hii_browser_key(browser,&next)==EFI_SUCCESS,"select form navigation");
				check(efi_hii_browser_key(browser,&enter)==EFI_SUCCESS,"navigate to the second form");
				check(efi_hii_browser_key(browser,&submit)==EFI_SUCCESS,"queue ConfigAccess submission");
			}
		}
wait_child:
		int code=-1;
		if(mode&&(mode[0]=='k'||mode[0]=='z')){
			check(!task_join(child,&code)&&code==128+SIGKILL,"terminated callback owner exits");
			efi_domain_info info={0};
			check(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
				"terminated callback releases its domain and session");
			goto done;
		}
		check(!task_join(child,&code)&&!code,"ConfigAccess browser fixture completes the flow");
		if(mode&&mode[0]=='H'){
			efi_hii_browser_session*session=browser_session(browser);
			efi_hii_ifr_question*question=session?efi_hii_ifr_question_find(session->set,1):NULL;
			efi_hii_ifr_store*store=session?efi_hii_ifr_store_find(session->set,1):NULL;
			check(question&&store&&store->data[question->offset]==7&&!question->changed,
				"successful retry commits the edit and clears dirty");
		}
		if(mode&&(mode[0]=='A'||mode[0]=='B')){
			efi_hii_browser_session*session=browser_session(browser);
			efi_hii_ifr_question*alias=session?efi_hii_ifr_question_find(session->set,2):NULL;
			check(alias&&alias->value.u8==7,"questions sharing storage observe the same edit");
		}
		if(mode&&mode[0]=='y')check(!browser_session(browser),"cleared route leaves no browser session");
		if(mode&&(mode[0]=='h'||mode[0]=='f'||mode[0]=='N')){
			efi_hii_browser_session*session=browser_session(browser);
			efi_hii_ifr_question*question=session?efi_hii_ifr_question_find(session->set,1):NULL;
			efi_hii_ifr_store*store=session?efi_hii_ifr_store_find(session->set,1):NULL;
			check(question&&store&&store->data&&store->data[question->offset]==3,
				"failed route preserves committed snapshot");
			check(question&&question->value.u8==7&&question->changed,
				"failed route preserves dirty edit");
			if(mode[0]=='N'||mode[0]=='f')check(session&&!session->storage&&!session->active,
				mode[0]=='f'?"failed first NameValue route releases its operation":
				"EFI_NOT_READY route closes and releases its operation");
		}
	}else user_task_discard(child);
	efi_hii_browser_clear(browser);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int configaccess_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/config-browser-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	static const char16 empty[]=L"&One=&Two=01";
	efi_hii_config_header header={.end=ARRAY_SIZE(empty)-1};
	size_t error=0;
	check(efi_hii_config_body(empty,&header,true,&error)==EFI_SUCCESS,
		"configuration responses accept empty name/value strings");
	native(NULL);
	static const char*const modes[]={
		"s","x","u","v","a","d","q","r","t","e","p","m","c","k",
		"b","j","h","n","l","f","o","i","w","g","y","z","E","N",
		"A","B","F","G","H","I","J","K","L",
	};
	for(size_t i=0;i<ARRAY_SIZE(modes);i++)native(modes[i]);
	log_info("EFI ConfigAccess self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_configaccess, "efi-configaccess",
	"HII ConfigAccess browser callback flow", configaccess_selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT);
