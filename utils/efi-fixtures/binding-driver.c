/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"binding-concurrent.h"
#include<efi/protocols/component_name2.h>
#include<efi/protocols/driver_supported_efi_version.h>

typedef struct binding_record{
	efi_handle controller;
	binding_endpoint output;
	binding_endpoint*children[EFI_BINDING_CHILDREN];
}binding_record;

static efi_boot_services*boot;
static binding_driver_config*config;
static efi_driver_binding_protocol binding;
static efi_component_name2_protocol component_name2;
static efi_driver_supported_efi_version_protocol supported_version;
static binding_record records[EFI_BINDING_CHILDREN];
static binding_endpoint entry_root={.signature=EFI_BINDING_FIXTURE_SIGNATURE};
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid binding_guid=EFI_DRIVER_BINDING_PROTOCOL_GUID;
static const efi_guid root_guid=EFI_BINDING_ROOT_PROTOCOL_GUID;
static const efi_guid bus_guid=EFI_BINDING_BUS_PROTOCOL_GUID;
static const efi_guid owner_guid=EFI_BINDING_OWNER_PROTOCOL_GUID;
static const efi_guid device_guid=EFI_BINDING_DEVICE_PROTOCOL_GUID;
static const efi_guid side_guid=EFI_BINDING_SIDE_PROTOCOL_GUID;
static const efi_guid component_name2_guid=EFI_COMPONENT_NAME2_PROTOCOL_GUID;
static const efi_guid supported_version_guid=EFI_DRIVER_SUPPORTED_EFI_VERSION_PROTOCOL_GUID;
static const char8 component_languages[]="en-US";
static const char16 component_driver_name[]=L"EFI Binding Fixture";
static const char16 component_controller_name[]=L"Binding Controller";
static const char16 component_child_name[]=L"Binding Child";

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static const efi_guid*consumed_guid(void){
	return config->role==BINDING_BUS_DRIVER?&root_guid:&bus_guid;
}

static const efi_guid*produced_guid(void){
	return config->role==BINDING_BUS_DRIVER?&owner_guid:&device_guid;
}

static bool record_call(binding_operation operation,efi_handle controller,uintn_t children,efi_device_path_protocol*remaining){
	binding_fixture_state*state=config->shared;
	unsigned index=state->trace_count++;
	if(index>=EFI_BINDING_TRACE_LIMIT){
		state->failed=true;
		return false;
	}
	state->trace[index]=(binding_trace){config->id,operation,controller,children,remaining!=NULL};
	if(controller!=state->root||!state->path_required||(operation!=BINDING_SUPPORTED&&operation!=BINDING_START))return true;
	if(!remaining||remaining==state->caller_path){
		state->failed=true;
		return false;
	}
	const uint8_t*bytes=(const void*)remaining;
	for(size_t i=0;i<sizeof(state->expected_path);i++)if(bytes[i]!=state->expected_path[i]){
		state->failed=true;
		return false;
	}
	if(operation==BINDING_SUPPORTED&&state->mutate_caller_path){
		memset(state->caller_path,0,sizeof(state->expected_path));
		state->mutate_caller_path=false;
	}
	return true;
}

static efi_status supported(efi_driver_binding_protocol*protocol,efi_handle controller,efi_device_path_protocol*remaining){
	config->supported++;
	if(protocol!=&binding||!record_call(BINDING_SUPPORTED,controller,0,remaining))return EFI_COMPROMISED_DATA;
	if(!config->enabled)return EFI_UNSUPPORTED;
	binding_concurrent_contract*concurrent=config->concurrent;
	if(concurrent&&controller==concurrent->controller){
		__atomic_add_fetch(&concurrent->support_calls,1,__ATOMIC_RELAXED);
		if(!__atomic_load_n(&concurrent->supported_entered,__ATOMIC_ACQUIRE)){
			__atomic_store_n(&concurrent->supported_entered,true,__ATOMIC_RELEASE);
			efi_event event=concurrent->gate;
			uintn_t index=1;
			efi_status status=boot->wait_for_event(1,&event,&index);
			if(status!=EFI_SUCCESS)return status;
			if(index)return EFI_COMPROMISED_DATA;
		}
	}
	void*interface=NULL;
	efi_status status=boot->open_proto(controller,consumed_guid(),&interface,binding.driver_binding,controller,EFI_OPEN_PROTOCOL_BY_DRIVER);
	if(status!=EFI_SUCCESS)return status;
	efi_status closed=boot->close_proto(controller,consumed_guid(),binding.driver_binding,controller);
	if(closed!=EFI_SUCCESS)return closed;
	binding_endpoint*endpoint=interface;
	if(!endpoint||endpoint->signature!=EFI_BINDING_FIXTURE_SIGNATURE)return EFI_UNSUPPORTED;
	return EFI_SUCCESS;
}

static binding_record*find_record(efi_handle controller){
	for(size_t i=0;i<EFI_BINDING_CHILDREN;i++)if(records[i].controller==controller)return &records[i];
	return NULL;
}

static bool component_language(char8*language){
	static const char8 expected[]="en-US";
	if(!language)return false;
	for(size_t i=0;i<sizeof(expected);i++)if(language[i]!=expected[i])return false;
	return true;
}

static efi_status get_driver_name(
	efi_component_name2_protocol*protocol,char8*language,char16**name
){
	if(protocol!=&component_name2||!language||!name)return EFI_INVALID_PARAMETER;
	if(!component_language(language))return EFI_UNSUPPORTED;
	*name=(char16*)component_driver_name;
	return EFI_SUCCESS;
}

static efi_status get_controller_name(
	efi_component_name2_protocol*protocol,efi_handle controller,efi_handle child,
	char8*language,char16**name
){
	binding_record*record;
	if(protocol!=&component_name2||!controller||!language||!name)return EFI_INVALID_PARAMETER;
	if(!component_language(language))return EFI_UNSUPPORTED;
	if(child){
		efi_guid**protocols=NULL;
		uintn_t count=0;
		efi_status status=boot->proto_per_handle(child,&protocols,&count);
		if(status!=EFI_SUCCESS)return status;
		status=boot->free_pool(protocols);
		if(status!=EFI_SUCCESS)return status;
	}
	record=find_record(controller);
	if(!record)return EFI_UNSUPPORTED;
	if(child){
		for(size_t i=0;i<EFI_BINDING_CHILDREN;i++)
			if(record->output.children[i]==child){*name=(char16*)component_child_name;return EFI_SUCCESS;}
		return EFI_UNSUPPORTED;
	}
	*name=(char16*)component_controller_name;
	return EFI_SUCCESS;
}

static efi_status create_child(binding_record*record,unsigned index){
	binding_endpoint*child=NULL;
	efi_status status=boot->alloc_pool(efi_bs_data,sizeof(*child),(void**)&child);
	if(status!=EFI_SUCCESS)return status;
	config->shared->child_pools++;
	*child=(binding_endpoint){.signature=EFI_BINDING_FIXTURE_SIGNATURE,.owner=config->id};
	efi_handle handle=NULL;
	status=boot->install_proto_interface(&handle,&bus_guid,efi_native_interface,child);
	if(status!=EFI_SUCCESS){
		if(boot->free_pool(child)==EFI_SUCCESS)config->shared->child_pools--;
		return status;
	}
	child->controller=handle;
	void*interface=NULL;
	status=boot->open_proto(record->controller,&root_guid,&interface,binding.driver_binding,handle,EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER);
	if(status!=EFI_SUCCESS){
		(void)boot->uninstall_proto_interface(handle,&bus_guid,child);
		if(boot->free_pool(child)==EFI_SUCCESS)config->shared->child_pools--;
		return status;
	}
	record->children[index]=child;
	record->output.children[index]=handle;
	return EFI_SUCCESS;
}

static efi_status destroy_child(binding_record*record,unsigned index){
	binding_endpoint*child=record->children[index];
	if(!child)return EFI_SUCCESS;
	efi_handle handle=record->output.children[index];
	efi_status status=boot->disconnect_controller(handle,NULL,NULL);
	if(status!=EFI_SUCCESS)return status;
	status=boot->close_proto(record->controller,&root_guid,binding.driver_binding,handle);
	if(status!=EFI_SUCCESS)return status;
	status=boot->uninstall_proto_interface(handle,&bus_guid,child);
	if(status!=EFI_SUCCESS)return status;
	status=boot->free_pool(child);
	if(status!=EFI_SUCCESS)return status;
	config->shared->child_pools--;
	record->children[index]=NULL;
	record->output.children[index]=NULL;
	return EFI_SUCCESS;
}

static efi_status start(efi_driver_binding_protocol*protocol,efi_handle controller,efi_device_path_protocol*remaining){
	config->starts++;
	if(protocol!=&binding||!record_call(BINDING_START,controller,0,remaining))return EFI_COMPROMISED_DATA;
	void*interface=NULL;
	efi_status status=boot->open_proto(controller,consumed_guid(),&interface,binding.driver_binding,controller,EFI_OPEN_PROTOCOL_BY_DRIVER);
	if(status!=EFI_SUCCESS)return status;
	binding_record*record=NULL;
	for(size_t i=0;i<EFI_BINDING_CHILDREN;i++)if(!records[i].controller){
		record=&records[i];
		break;
	}
	if(!record){
		(void)boot->close_proto(controller,consumed_guid(),binding.driver_binding,controller);
		return EFI_OUT_OF_RESOURCES;
	}
	record->controller=controller;
	record->output=(binding_endpoint){.signature=EFI_BINDING_FIXTURE_SIGNATURE,.owner=config->id,.controller=controller};
	status=boot->install_proto_interface(&controller,produced_guid(),efi_native_interface,&record->output);
	if(status!=EFI_SUCCESS)goto failed;
	if(config->role==BINDING_BUS_DRIVER)for(unsigned i=0;i<EFI_BINDING_CHILDREN;i++){
		if((status=create_child(record,i))!=EFI_SUCCESS)goto failed;
	}
	return EFI_SUCCESS;
failed:
	for(unsigned i=0;i<EFI_BINDING_CHILDREN;i++)if(record->children[i])(void)destroy_child(record,i);
	(void)boot->uninstall_proto_interface(controller,produced_guid(),&record->output);
	(void)boot->close_proto(controller,consumed_guid(),binding.driver_binding,controller);
	memset(record,0,sizeof(*record));
	return status;
}

static efi_status stop(efi_driver_binding_protocol*protocol,efi_handle controller,uintn_t children,efi_handle*buffer){
	binding_operation operation=children?BINDING_STOP_CHILDREN:BINDING_STOP_PARENT;
	if(protocol!=&binding||!record_call(operation,controller,children,NULL))return EFI_COMPROMISED_DATA;
	if(children)config->child_stops++;
	else config->parent_stops++;
	binding_fixture_state*state=config->shared;
	if(!children&&config->role==BINDING_BUS_DRIVER&&state->reentrant_mutation){
		state->reentrant_status=boot->reinstall_proto_interface(controller,&side_guid,state->side_interface,state->side_replacement);
		state->reentrant_mutations++;
		if(state->reentrant_status!=EFI_SUCCESS)state->failed=true;
		else{
			void*old=state->side_interface;
			state->side_interface=state->side_replacement;
			state->side_replacement=old;
		}
	}
	bool applies=!config->stop_controller||config->stop_controller==controller;
	unsigned stops=children?config->child_stops:config->parent_stops;
	if(config->stop_after&&stops<=config->stop_after)applies=false;
	if(applies&&((children&&config->stop_policy==BINDING_STOP_DENY_CHILDREN)||(!children&&config->stop_policy==BINDING_STOP_DENY_PARENT)))
		return EFI_ACCESS_DENIED;
	if(applies&&((children&&config->stop_policy==BINDING_STOP_ERROR_CHILDREN)||(!children&&config->stop_policy==BINDING_STOP_ERROR_PARENT)))
		return EFI_DEVICE_ERROR;
	binding_record*record=find_record(controller);
	if(!record)return EFI_NOT_STARTED;
	if(children){
		if(config->role!=BINDING_BUS_DRIVER||!buffer)return EFI_INVALID_PARAMETER;
		for(uintn_t i=0;i<children;i++){
			unsigned found=EFI_BINDING_CHILDREN;
			for(unsigned child=0;child<EFI_BINDING_CHILDREN;child++)if(record->output.children[child]==buffer[i])found=child;
			if(found==EFI_BINDING_CHILDREN)return EFI_INVALID_PARAMETER;
			efi_status status=destroy_child(record,found);
			if(status!=EFI_SUCCESS)return status;
		}
		return EFI_SUCCESS;
	}
	for(unsigned i=0;i<EFI_BINDING_CHILDREN;i++)if(record->children[i])return EFI_ACCESS_DENIED;
	efi_status status=boot->uninstall_proto_interface(controller,produced_guid(),&record->output);
	if(status!=EFI_SUCCESS)return status;
	status=boot->close_proto(controller,consumed_guid(),binding.driver_binding,controller);
	if(status!=EFI_SUCCESS)return status;
	memset(record,0,sizeof(*record));
	return EFI_SUCCESS;
}

static efi_status unload(efi_handle image){
	if(image!=config->image)return EFI_INVALID_PARAMETER;
	for(size_t i=0;i<EFI_BINDING_CHILDREN;i++)if(records[i].controller)return EFI_ACCESS_DENIED;
	if(config->created_root)return EFI_ACCESS_DENIED;
	efi_status status=boot->uninstall_multiple_proto_interfaces(
		binding.driver_binding,&binding_guid,&binding,&component_name2_guid,&component_name2,NULL
	);
	return status==EFI_INVALID_PARAMETER?EFI_ACCESS_DENIED:status;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_LOAD_ERROR;
	if(!loaded->load_options||loaded->load_options_size!=sizeof(*config))return EFI_LOAD_ERROR;
	config=loaded->load_options;
	if(config->signature!=EFI_BINDING_FIXTURE_SIGNATURE||!config->shared||config->shared->signature!=EFI_BINDING_FIXTURE_SIGNATURE)
		return EFI_COMPROMISED_DATA;
	config->image=image;
	component_name2=(efi_component_name2_protocol){
		.get_driver_name=get_driver_name,
		.get_controller_name=get_controller_name,
		.supported_languages=(char8*)component_languages,
	};
	efi_status status=EFI_SUCCESS;
	if(config->publish_supported_version){
		supported_version=(efi_driver_supported_efi_version_protocol){
			.length=config->supported_version_length,
			.firmware_version=config->supported_firmware_version,
		};
		efi_handle version_handle=image;
		status=boot->install_proto_interface(
			&version_handle,&supported_version_guid,efi_native_interface,&supported_version
		);
		if(status!=EFI_SUCCESS)return status;
		if(version_handle!=image)return EFI_COMPROMISED_DATA;
	}
	binding=(efi_driver_binding_protocol){
		.supported=supported,
		.start=start,
		.stop=stop,
		.version=config->version,
		.image=image,
	};
	efi_handle handle=NULL;
	status=boot->install_multiple_proto_interfaces(
		&handle,&binding_guid,&binding,&component_name2_guid,&component_name2,NULL
	);
	if(status!=EFI_SUCCESS)return status;
	binding.driver_binding=handle;
	config->binding=handle;
	loaded->unload=unload;
	if(config->entry_mode==BINDING_ENTRY_CREATE_ROOT){
		status=boot->install_proto_interface(&config->created_root,&root_guid,efi_native_interface,&entry_root);
		if(status!=EFI_SUCCESS){
			(void)boot->uninstall_multiple_proto_interfaces(
				binding.driver_binding,&binding_guid,&binding,&component_name2_guid,&component_name2,NULL
			);
			config->binding=NULL;
			loaded->unload=NULL;
			return status;
		}
		entry_root.controller=config->created_root;
		config->created_root_interface=&entry_root;
	}
	return EFI_SUCCESS;
}
