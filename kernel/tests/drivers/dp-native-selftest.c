// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dp-native-test"
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

struct native_fixture{
	device dev;
	display_dp_aux aux;
	void*buffer;
	size_t length;
	uint32_t address;
	uint8_t request;
	unsigned int attempts,failures;
	int first_error,later_error;
	bool short_transfer,valid;
};

static struct native_fixture*retained;
static unsigned int passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static int native_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,
	void*buffer,size_t length){
	struct native_fixture*f=aux->private;

	f->attempts++;
	if(request!=f->request||address!=f->address||buffer!=f->buffer||length!=f->length)
		f->valid=false;
	if(request==DISPLAY_DP_AUX_NATIVE_WRITE)
		for(size_t i=0;i<length;i++)if(((uint8_t*)buffer)[i]!=0xa5)f->valid=false;
	if(f->attempts<=f->failures){
		if(f->short_transfer)return (int)length-1;
		return -(f->attempts==1?f->first_error:f->later_error);
	}
	if(request==DISPLAY_DP_AUX_NATIVE_READ)memset(buffer,0x5a,length);
	return (int)length;
}

static const display_dp_aux_ops native_ops={.transfer=native_transfer};

static int native_selftest(void){
	struct native_fixture*f;
	uint8_t data[16];
	bool content=true;
	int r;

	if(retained)return EBUSY;
	if(!(f=zalloc(sizeof(*f))))return ENOMEM;
	passed=failed=0;
	f->aux=(display_dp_aux){
		.dev=&f->dev,.name="native-aux-fixture",.ops=&native_ops,.private=f,
	};
	r=display_dp_aux_register(&f->aux);
	check(!r,"register the isolated native AUX transport");
	if(r)goto out;
	f->buffer=data;f->length=sizeof(data);f->address=0x2003;
	f->request=DISPLAY_DP_AUX_NATIVE_READ;
	f->first_error=f->later_error=ETIMEDOUT;
	f->failures=31;f->valid=true;
	r=display_dp_dpcd_read(&f->aux,f->address,data,sizeof(data));
	for(size_t i=0;i<sizeof(data);i++)content&=data[i]==0x5a;
	check(!r&&f->attempts==32&&f->valid&&content,
		"the final allowed native attempt completes the unchanged packet");
	f->attempts=0;f->failures=32;f->later_error=EIO;
	r=display_dp_dpcd_read(&f->aux,f->address,data,sizeof(data));
	check(r==-ETIMEDOUT&&f->attempts==32&&f->valid,
		"native exhaustion preserves the first transport error and stops at 32 attempts");
	f->attempts=0;f->failures=2;f->short_transfer=true;
	r=display_dp_dpcd_read(&f->aux,f->address,data,sizeof(data));
	check(!r&&f->attempts==3&&f->valid,
		"a short native reply retries the same address buffer and length");
	f->attempts=0;f->failures=32;
	r=display_dp_dpcd_read(&f->aux,f->address,data,sizeof(data));
	check(r==-EPROTO&&f->attempts==32&&f->valid,
		"persistent short native replies report a protocol error");
	f->attempts=0;f->failures=4;f->short_transfer=false;
	f->first_error=f->later_error=EAGAIN;
	f->request=DISPLAY_DP_AUX_NATIVE_WRITE;
	memset(data,0xa5,sizeof(data));
	r=display_dp_dpcd_write(&f->aux,f->address,data,sizeof(data));
	check(!r&&f->attempts==5&&f->valid,
		"deferred writes retain the original packet contents until acknowledged");
	f->attempts=0;f->failures=32;f->first_error=EIO;f->later_error=ETIMEDOUT;
	r=display_dp_dpcd_write(&f->aux,f->address,data,sizeof(data));
	check(r==-EIO&&f->attempts==32&&f->valid,
		"write recovery uses the same bounded first-error policy");
	f->attempts=0;
	check(!display_dp_dpcd_read(&f->aux,0,NULL,0)&&!f->attempts,
		"an empty native read does not submit a packet");
	r=display_dp_aux_unregister(&f->aux);
	check(!r,"release the isolated native AUX transport");
	if(r){retained=f;return r;}
	log_info("DP native AUX self test: %u passed, %u failed",passed,failed);
out:
	free(f);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dp_native,"dp-native","DisplayPort native AUX recovery",
	native_selftest,SELFTEST_DEFAULT);
