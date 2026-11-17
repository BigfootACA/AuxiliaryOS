/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"form-browser-private.h"

static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;
static const efi_guid popup_guid=EFI_HII_POPUP_PROTOCOL_GUID;

static_assert(offsetof(efi_form_browser2_protocol,send_form)==0,
	"FormBrowser2 SendForm slot mismatch");
static_assert(offsetof(efi_form_browser2_protocol,browser_callback)==sizeof(uintn_t),
	"FormBrowser2 BrowserCallback slot mismatch");
static_assert(offsetof(efi_hii_popup_protocol,create_popup)==sizeof(uint64_t),
	"HII Popup CreatePopup slot mismatch");
static_assert(EFI_FORM_BROWSER_METHOD_COUNT==3,
	"FormBrowser provider must expose two browser and one popup methods");

static void destroy_form_browser(efi_domain*domain,void*data){
	efi_form_browser_state*state=data;
	if(!state)return;
	efi_hii_browser_clear(state);
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->interface)(void)efi_domain_free_owned(domain,state->interface,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static void quiesce_form_browser(efi_domain*domain,void*data){
	(void)domain;
	efi_hii_browser_clear(data);
}

static int create_form_browser(efi_domain*domain,void**out){
	efi_hii_database*hii=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!hii)return ENODEV;
	efi_form_browser_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->hii=hii;
	state->domain=domain;
	mutex_init(&state->lock,"efi-form-browser");
#ifdef CONFIG_SELFTEST
	completion_init(&state->browser_ready,"efi-browser-ready");
	completion_init(&state->popup_string_read,"efi-popup-string-read");
	completion_init(&state->popup_flush,"efi-popup-flush");
#endif
	efi_status status=efi_provider_stubs_create(
		domain,EFI_PROVIDER_FORM_BROWSER,EFI_FORM_BROWSER_METHOD_COUNT,&state->stubs
	);
	if(status!=EFI_SUCCESS)goto fail;
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->interface);
	if(status!=EFI_SUCCESS)goto fail;
	state->popup_interface=state->interface+sizeof(efi_form_browser2_protocol);
	const efi_form_browser2_protocol protocol={
		.send_form=(efi_send_form2)state->stubs,
		.browser_callback=(efi_browser_callback2)(state->stubs+EFI_PROVIDER_STUB_SIZE),
	};
	const efi_hii_popup_protocol popup={
		.revision=EFI_HII_POPUP_PROTOCOL_REVISION,
		.create_popup=(efi_hii_create_popup)(state->stubs+EFI_FORM_BROWSER_POPUP*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->interface,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	if(mm_copy_to_user(domain->mm,state->popup_interface,&popup,sizeof(popup))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	state->handle=state->interface;
	const efi_protocol_binding bindings[]={
		{browser_guid,state->interface},
		{popup_guid,state->popup_interface},
	};
	status=efi_protocol_install_many(
		domain,&state->handle,bindings,ARRAY_SIZE(bindings),false,false,NULL,NULL
	);
	if(status!=EFI_SUCCESS)goto fail;
	*out=state;
	return 0;
fail:
	destroy_form_browser(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:status==EFI_INVALID_PARAMETER?EFAULT:EIO;
}

static unsigned form_browser_argument_count(unsigned method){
	if(method==EFI_FORM_BROWSER_SEND_FORM)return 7;
	if(method==EFI_FORM_BROWSER_BROWSER_CALLBACK)return 6;
	if(method==EFI_FORM_BROWSER_POPUP)return 6;
	return 0;
}

static efi_status begin_form_browser(
	efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args
){
	(void)call;
	(void)domain;
	efi_form_browser_state*state=data;
	if(method==EFI_FORM_BROWSER_POPUP)return args[0]==state->popup_interface?
		efi_hii_popup_method(call,state,args):EFI_INVALID_PARAMETER;
	if(method>=EFI_FORM_BROWSER_METHOD_COUNT||args[0]!=state->interface)
		return EFI_INVALID_PARAMETER;
	return efi_hii_browser_method(call,state,method,args);
}

static const efi_provider_ops form_browser_provider={
	.type=EFI_PROVIDER_FORM_BROWSER,
	.dependencies=EFI_PROVIDER_DEPEND_HII_DATABASE,
	.create=create_form_browser,
	.destroy=destroy_form_browser,
	.quiesce=quiesce_form_browser,
	.argument_count=form_browser_argument_count,
	.begin=begin_form_browser,
	.concurrent_calls=true,
};

REGISTER_EFI_PROVIDER(form_browser_provider);
