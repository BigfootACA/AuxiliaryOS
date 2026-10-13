#include"psci-firmware.h"

const char*psci_ret_to_string(psci_ret ret,const char*def){
	switch(ret){
		case psci_ret_success:return "Success";
		case psci_ret_not_supported:return "Not Supported";
		case psci_ret_invalid_params:return "Invalid Parameters";
		case psci_ret_denied:return "Denied";
		case psci_ret_already_on:return "Already ON";
		case psci_ret_on_pending:return "On Pending";
		case psci_ret_internal_failure:return "Internal Failure";
		case psci_ret_not_present:return "Not Present";
		case psci_ret_disabled:return "Disabled";
		case psci_ret_invalid_address:return "Invalid Address";
		default:return def;
	}
}

const char*psci_ret_to_short_string(psci_ret ret,const char*def){
	switch(ret){
		case psci_ret_success:return "success";
		case psci_ret_not_supported:return "not_supported";
		case psci_ret_invalid_params:return "invalid_params";
		case psci_ret_denied:return "denied";
		case psci_ret_already_on:return "already_on";
		case psci_ret_on_pending:return "on_pending";
		case psci_ret_internal_failure:return "internal_failure";
		case psci_ret_not_present:return "not_present";
		case psci_ret_disabled:return "disabled";
		case psci_ret_invalid_address:return "invalid_address";
		default:return def;
	}
}

int psci_ret_to_errno(psci_ret ret,int def){
	switch(ret){
		case psci_ret_success:return 0;
		case psci_ret_not_supported:return ENOTSUP;
		case psci_ret_invalid_params:return EINVAL;
		case psci_ret_denied:return EPERM;
		case psci_ret_already_on:return EALREADY;
		case psci_ret_on_pending:return EINPROGRESS;
		case psci_ret_internal_failure:return EIO;
		case psci_ret_not_present:return ENODEV;
		case psci_ret_disabled:return ECANCELED;
		case psci_ret_invalid_address:return EFAULT;
		default:return def;
	}
}

bool psci_short_string_to_ret(psci_ret*ret,const char*val){
	if(unlikely(!ret||!val))return false;
	*ret=psci_ret_unknown;
	if(strcasecmp(val,"success")==0)
		*ret=psci_ret_success;
	else if(strcasecmp(val,"not_supported")==0)
		*ret=psci_ret_not_supported;
	else if(strcasecmp(val,"not-supported")==0)
		*ret=psci_ret_not_supported;
	else if(strcasecmp(val,"invalid_params")==0)
		*ret=psci_ret_invalid_params;
	else if(strcasecmp(val,"invalid-params")==0)
		*ret=psci_ret_invalid_params;
	else if(strcasecmp(val,"denied")==0)
		*ret=psci_ret_denied;
	else if(strcasecmp(val,"already_on")==0)
		*ret=psci_ret_already_on;
	else if(strcasecmp(val,"already-on")==0)
		*ret=psci_ret_already_on;
	else if(strcasecmp(val,"on_pending")==0)
		*ret=psci_ret_on_pending;
	else if(strcasecmp(val,"on-pending")==0)
		*ret=psci_ret_on_pending;
	else if(strcasecmp(val,"internal_failure")==0)
		*ret=psci_ret_internal_failure;
	else if(strcasecmp(val,"internal-failure")==0)
		*ret=psci_ret_internal_failure;
	else if(strcasecmp(val,"not_present")==0)
		*ret=psci_ret_not_present;
	else if(strcasecmp(val,"not-present")==0)
		*ret=psci_ret_not_present;
	else if(strcasecmp(val,"disabled")==0)
		*ret=psci_ret_disabled;
	else if(strcasecmp(val,"invalid_address")==0)
		*ret=psci_ret_invalid_address;
	else if(strcasecmp(val,"invalid-address")==0)
		*ret=psci_ret_invalid_address;
	else return false;
	return true;
}
