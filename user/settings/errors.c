/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"errors.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

const char*settings_error_reason(int error){
	switch(error){
	case EACCES:
	case EPERM:return _("Permission denied");
	case ENODEV:return _("Device unavailable");
	case ENOENT:
	case ESTALE:return _("Device removed");
	case EIO:return _("I/O error");
	case ECANCELED:return _("Operation canceled");
	case EINVAL:return _("Invalid request");
	case ETIMEDOUT:return _("Timed out");
	case ENOMEM:return _("Out of memory");
	case EBUSY:return _("Device busy");
	case EKEYREJECTED:return _("Key was rejected");
	default:
		if(error==EOPNOTSUPP)return _("Not supported");
		return NULL;
	}
}

void settings_error_text(char*out,size_t size,int error){
	const char*reason=settings_error_reason(error);
	if(!size)return;
	if(reason)snprintf(out,size,"%s",reason);
	else snprintf(out,size,_("Error %d"),error?:EIO);
}

void settings_error_message(char*out,size_t size,const char*operation,int error){
	const char*reason=settings_error_reason(error);
	if(!size)return;
	if(reason)snprintf(out,size,_("%s failed: %s"),operation,reason);
	else snprintf(out,size,"%s failed: %s",operation,strerror(error?:EIO));
}
