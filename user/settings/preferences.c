/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"preferences.h"
#include<gui/wm-protocol.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static void settings_pin_clear(void*memory,size_t length){
	volatile unsigned char*bytes=memory;
	while(length--)*bytes++=0;
}

int settings_preferences_wm_socket(
	unsigned output,const char*override_path,char*path,size_t path_size
){
	int written;
	if(!path||!path_size||(override_path&&!override_path[0])){errno=EINVAL;return -1;}
	if(override_path)written=snprintf(path,path_size,"%s",override_path);
	else if(output)written=snprintf(path,path_size,"%s.%u",WM_SOCKET_DEFAULT,output);
	else written=snprintf(path,path_size,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=path_size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

uint32_t settings_preferences_step_dpi(uint32_t dpi,bool increase){
	if(dpi<SETTINGS_PREFERENCES_DPI_MIN)return SETTINGS_PREFERENCES_DPI_MIN;
	if(dpi>SETTINGS_PREFERENCES_DPI_MAX)return SETTINGS_PREFERENCES_DPI_MAX;
	if(increase){
		if(SETTINGS_PREFERENCES_DPI_MAX-dpi<SETTINGS_PREFERENCES_DPI_STEP)
			return SETTINGS_PREFERENCES_DPI_MAX;
		return dpi+SETTINGS_PREFERENCES_DPI_STEP;
	}
	if(dpi-SETTINGS_PREFERENCES_DPI_MIN<SETTINGS_PREFERENCES_DPI_STEP)
		return SETTINGS_PREFERENCES_DPI_MIN;
	return dpi-SETTINGS_PREFERENCES_DPI_STEP;
}

int settings_preferences_set_pin(shell_prefs*prefs,const char*pin){
	char hash[SHELL_PREFS_PIN_HASH_MAX];
	size_t length;
	if(!prefs||!pin){errno=EINVAL;return -1;}
	length=strlen(pin);
	if(length<SETTINGS_PIN_MIN_LENGTH||length>SETTINGS_PIN_MAX_LENGTH){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<length;index++)if(pin[index]<'0'||pin[index]>'9'){
		errno=EINVAL;
		return -1;
	}
	if(shell_prefs_hash_pin(pin,hash,sizeof(hash))<0)return -1;
	memcpy(prefs->lock_pin_hash,hash,strlen(hash)+1U);
	prefs->lock_enabled=true;
	settings_pin_clear(hash,sizeof(hash));
	return 0;
}

void settings_pin_entry_cancel(settings_pin_entry*entry){
	if(entry)settings_pin_clear(entry,sizeof(*entry));
}

void settings_pin_entry_begin(settings_pin_entry*entry){
	if(!entry)return;
	settings_pin_entry_cancel(entry);
	entry->stage=SETTINGS_PIN_STAGE_ENTER;
}

bool settings_pin_entry_active(const settings_pin_entry*entry){
	return entry&&(entry->stage==SETTINGS_PIN_STAGE_ENTER||
		entry->stage==SETTINGS_PIN_STAGE_CONFIRM);
}

bool settings_pin_entry_wants_ime(
	const settings_pin_entry*entry,bool focused,bool window_alive
){
	return settings_pin_entry_active(entry)&&focused&&window_alive;
}

int settings_pin_entry_digit(settings_pin_entry*entry,unsigned digit){
	size_t length;
	if(!settings_pin_entry_active(entry)||digit>9U){errno=EINVAL;return -1;}
	length=strlen(entry->input);
	if(length>=SETTINGS_PIN_MAX_LENGTH){errno=ENOSPC;return -1;}
	entry->input[length]=(char)('0'+digit);
	entry->input[length+1U]=0;
	entry->feedback=SETTINGS_PIN_FEEDBACK_NONE;
	return 1;
}

int settings_pin_entry_backspace(settings_pin_entry*entry){
	size_t length;
	if(!settings_pin_entry_active(entry)){errno=EINVAL;return -1;}
	length=strlen(entry->input);
	if(!length)return 0;
	entry->input[length-1U]=0;
	entry->feedback=SETTINGS_PIN_FEEDBACK_NONE;
	return 1;
}

int settings_pin_entry_submit(
	settings_pin_entry*entry,char*confirmed_pin,size_t confirmed_size
){
	size_t length;
	if(!settings_pin_entry_active(entry)||!confirmed_pin||
		confirmed_size<SETTINGS_PIN_MAX_LENGTH+1U){errno=EINVAL;return -1;}
	length=strlen(entry->input);
	if(length<SETTINGS_PIN_MIN_LENGTH){
		entry->feedback=SETTINGS_PIN_FEEDBACK_TOO_SHORT;
		return SETTINGS_PIN_SUBMIT_REJECTED;
	}
	if(entry->stage==SETTINGS_PIN_STAGE_ENTER){
		memcpy(entry->first,entry->input,length+1U);
		settings_pin_clear(entry->input,sizeof(entry->input));
		entry->stage=SETTINGS_PIN_STAGE_CONFIRM;
		entry->feedback=SETTINGS_PIN_FEEDBACK_NONE;
		return SETTINGS_PIN_SUBMIT_CONFIRM;
	}
	if(strcmp(entry->first,entry->input)){
		settings_pin_clear(entry->input,sizeof(entry->input));
		entry->feedback=SETTINGS_PIN_FEEDBACK_MISMATCH;
		return SETTINGS_PIN_SUBMIT_REJECTED;
	}
	memcpy(confirmed_pin,entry->input,length+1U);
	settings_pin_entry_cancel(entry);
	return SETTINGS_PIN_SUBMIT_COMPLETE;
}

int settings_preferences_commit(
	shell_prefs*current,const shell_prefs*previous,
	const settings_preferences_ops*ops,void*opaque,
	char*status,size_t status_size
){
	int saved;
	if(!current||!previous||!ops||!ops->save||!ops->notify||
		!status||!status_size){errno=EINVAL;return -1;}
	if(ops->save(opaque,current)<0){
		saved=errno?:EIO;
		*current=*previous;
		snprintf(status,status_size,"Save failed: %s",strerror(saved));
		errno=saved;
		return -1;
	}
	if(ops->notify(opaque)<0){
		saved=errno?:EIO;
		snprintf(
			status,status_size,"Saved; desktop reload failed: %s",
			strerror(saved)
		);
		return 1;
	}
	strlcpy(status,"Saved",status_size);
	return 0;
}
