/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"database-private.h"

#define EFI_HII_LAYOUT_LIMIT (UINT16_MAX/sizeof(efi_guid))

static bool descriptors_valid(const efi_hii_keyboard_layout*layout){
	bool seen[efi_key_intl9+1]={0};
	uint8_t dependency[efi_key_intl9+1]={0};
	unsigned dead=0;
	for(unsigned i=0;i<layout->count;i++){
		const efi_key_descriptor*key=&layout->descriptors[i];
		if(key->key>efi_key_intl9||key->modifier>EFI_MENU_MODIFIER||
			(key->affected_attr&~(EFI_AFFECTED_BY_STANDARD_SHIFT|EFI_AFFECTED_BY_CAPS_LOCK|EFI_AFFECTED_BY_NUM_LOCK)))return false;
		if(key->modifier==EFI_NS_KEY_DEPENDENCY_MODIFIER){
			if(!dead||dependency[key->key]==dead)return false;
			dependency[key->key]=dead;
		}else{
			if(seen[key->key])return false;
			seen[key->key]=true;
			dead=key->modifier==EFI_NS_KEY_MODIFIER?i+1:0;
		}
	}
	return true;
}

bool efi_hii_keyboard_valid(const uint8_t*package,size_t size){
	efi_hii_keyboard_package_hdr header;
	if(size<sizeof(header))return false;
	memcpy(&header,package,sizeof(header));
	size_t at=sizeof(header);
	for(unsigned i=0;i<header.count;i++){
		efi_hii_keyboard_layout layout;
		if(sizeof(layout)>size-at)return false;
		memcpy(&layout,package+at,sizeof(layout));
		size_t descriptors=sizeof(layout)+(size_t)layout.count*sizeof(efi_key_descriptor);
		if(layout.length>size-at||layout.length<descriptors||layout.offset<descriptors||
			layout.offset>layout.length||sizeof(uint16_t)>layout.length-layout.offset)return false;
		if(!descriptors_valid((const void*)(package+at)))return false;
		uint16_t count;
		memcpy(&count,package+at+layout.offset,sizeof(count));
		size_t cursor=layout.offset+sizeof(count);
		for(unsigned description=0;description<count;description++){
			bool space=false,terminated=false;
			while(sizeof(char16)<=layout.length-cursor){
				char16 character;
				memcpy(&character,package+at+cursor,sizeof(character));
				cursor+=sizeof(character);
				if(character==' ')space=true;
				if(!character){
					terminated=true;
					break;
				}
			}
			if(!space||!terminated)return false;
		}
		if(cursor!=layout.length)return false;
		at+=layout.length;
	}
	return at==size;
}

typedef struct layout_cursor{
	const uint8_t*package;
	const uint8_t*end;
	const uint8_t*next;
	unsigned remaining;
}layout_cursor;

static layout_cursor layouts(const uint8_t*bytes,size_t size){
	return (layout_cursor){.package=bytes+sizeof(efi_hii_package_list_header),.end=bytes+size-sizeof(uint32_t)};
}

static const efi_hii_keyboard_layout*layout_next(layout_cursor*cursor){
	while(!cursor->remaining){
		if(cursor->package==cursor->end)return NULL;
		const uint8_t*package=cursor->package;
		cursor->package+=efi_hii_package_size(package);
		if(efi_hii_package_type(package)!=EFI_HII_PACKAGE_KEYBOARD_LAYOUT)continue;
		const efi_hii_keyboard_package_hdr*header=(const void*)package;
		cursor->remaining=header->count;
		cursor->next=package+sizeof(*header);
	}
	const efi_hii_keyboard_layout*layout=(const void*)cursor->next;
	cursor->next+=layout->length;
	cursor->remaining--;
	return layout;
}

static int guid_compare(const uint8_t*a,const uint8_t*b){
	return memcmp(a,b,sizeof(efi_guid));
}

static void guid_swap(const uint8_t**a,const uint8_t**b){
	const uint8_t*tmp=*a;
	*a=*b;
	*b=tmp;
}

static void guid_sift(const uint8_t**guids,size_t root,size_t count){
	while(root<count/2){
		size_t child=root*2+1;
		if(child+1<count&&guid_compare(guids[child+1],guids[child])>0)child++;
		if(guid_compare(guids[root],guids[child])>=0)break;
		guid_swap(&guids[root],&guids[child]);
		root=child;
	}
}

static bool guid_conflict(const uint8_t**guids,size_t count,layout_cursor*cursor){
	const efi_hii_keyboard_layout*layout;
	while((layout=layout_next(cursor))){
		size_t first=0,last=count;
		while(first<last){
			size_t middle=first+(last-first)/2;
			int cmp=guid_compare(layout->guid,guids[middle]);
			if(!cmp)return true;
			if(cmp<0)last=middle;
			else first=middle+1;
		}
	}
	return false;
}

efi_status efi_hii_keyboard_check_list(efi_hii_database*state,const efi_hii_list*skip,const uint8_t*bytes,size_t size){
	layout_cursor cursor=layouts(bytes,size);
	size_t count=0;
	while(layout_next(&cursor))if(++count>EFI_HII_LAYOUT_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(!count)return EFI_SUCCESS;
	const uint8_t**guids=malloc(count*sizeof(*guids));
	if(!guids)return EFI_OUT_OF_RESOURCES;
	cursor=layouts(bytes,size);
	for(size_t i=0;i<count;i++)guids[i]=layout_next(&cursor)->guid;
	for(size_t i=count/2;i;i--)guid_sift(guids,i-1,count);
	for(size_t i=count;i>1;i--){
		guid_swap(&guids[0],&guids[i-1]);
		guid_sift(guids,0,i-1);
	}
	efi_status status=EFI_INVALID_PARAMETER;
	for(size_t i=1;i<count;i++)if(!guid_compare(guids[i-1],guids[i]))goto done;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live||record==skip)continue;
		cursor=layouts(record->bytes,record->size);
		if(guid_conflict(guids,count,&cursor))goto done;
		efi_hii_operation*pending=record->mutation;
		/* Update notifications can reenter the database before commit. */
		if(pending&&pending->method==EFI_HII_UPDATE_LIST&&pending->replacement){
			cursor=layouts(pending->replacement,pending->replacement_size);
			if(guid_conflict(guids,count,&cursor))goto done;
		}
	}
	status=EFI_SUCCESS;
done:
	free(guids);
	return status;
}

static const uint8_t*find_layout(efi_hii_database*state,const efi_guid*guid,size_t*size){
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		layout_cursor cursor=layouts(record->bytes,record->size);
		const efi_hii_keyboard_layout*layout;
		while((layout=layout_next(&cursor)))if(!guid_compare(layout->guid,(const void*)guid)){
			*size=layout->length;
			return (const void*)layout;
		}
	}
	return NULL;
}

static efi_status find_layouts(efi_hii_database*state,const uint64_t*args){
	uint16_t capacity;
	if(!efi_hii_output(state,args[1],sizeof(capacity))||mm_copy_from_user(state->domain->mm,&capacity,args[1],sizeof(capacity))||
		(capacity&&!args[2]))return EFI_INVALID_PARAMETER;
	size_t count=0;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		layout_cursor cursor=layouts(record->bytes,record->size);
		while(layout_next(&cursor))if(++count>EFI_HII_LAYOUT_LIMIT)return EFI_OUT_OF_RESOURCES;
	}
	if(!count)return EFI_NOT_FOUND;
	uint16_t bytes=count*sizeof(efi_guid);
	if(capacity<bytes){
		if(mm_copy_to_user(state->domain->mm,args[1],&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_hii_output(state,args[2],bytes))return EFI_INVALID_PARAMETER;
	efi_guid*guids=malloc(bytes);
	if(!guids)return EFI_OUT_OF_RESOURCES;
	size_t index=0;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		layout_cursor cursor=layouts(record->bytes,record->size);
		const efi_hii_keyboard_layout*layout;
		while((layout=layout_next(&cursor)))memcpy(&guids[index++],layout->guid,sizeof(efi_guid));
	}
	int error=mm_copy_to_user(state->domain->mm,args[2],guids,bytes)||mm_copy_to_user(state->domain->mm,args[1],&bytes,sizeof(bytes));
	free(guids);
	return error?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static void replace_layout(efi_domain*domain,efi_hii_keyboard_layout*layout){
	spinlock_lock(&domain->keyboard_layout_lock);
	efi_hii_keyboard_layout*old=domain->keyboard_layout;
	domain->keyboard_layout=layout;
	domain->keyboard_layout_generation++;
	spinlock_unlock(&domain->keyboard_layout_lock);
	free(old);
}

void efi_hii_keyboard_clear(efi_domain*domain){
	replace_layout(domain,NULL);
}

efi_status efi_hii_keyboard_method(efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_FIND_LAYOUTS)return find_layouts(state,args);
	efi_guid guid;
	if((method==EFI_HII_SET_LAYOUT&&!args[1])||
		(args[1]&&mm_copy_from_user(state->domain->mm,&guid,args[1],sizeof(guid))))return EFI_INVALID_PARAMETER;
	size_t size=0;
	const efi_hii_keyboard_layout*current=state->domain->keyboard_layout;
	const uint8_t*layout=(const void*)current;
	if(args[1])layout=find_layout(state,&guid,&size);
	else if(current)size=current->length;
	if(method==EFI_HII_SET_LAYOUT){
		if(!layout)return EFI_NOT_FOUND;
		efi_hii_keyboard_layout*copy=malloc(size);
		if(!copy)return EFI_OUT_OF_RESOURCES;
		memcpy(copy,layout,size);
		replace_layout(state->domain,copy);
		static const efi_guid changed=EFI_HII_SET_KEYBOARD_LAYOUT_EVENT_GUID;
		efi_events_signal_group(state->domain,&changed);
		return EFI_SUCCESS;
	}
	uint16_t capacity;
	if(!efi_hii_output(state,args[2],sizeof(capacity))||mm_copy_from_user(state->domain->mm,&capacity,args[2],sizeof(capacity))||
		(capacity&&!args[3]))return EFI_INVALID_PARAMETER;
	if(!layout)return EFI_NOT_FOUND;
	uint16_t bytes=size;
	if(capacity<bytes){
		if(mm_copy_to_user(state->domain->mm,args[2],&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_hii_output(state,args[3],bytes)||mm_copy_to_user(state->domain->mm,args[3],layout,bytes)||
		mm_copy_to_user(state->domain->mm,args[2],&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}
