/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-image-test"
#include"../../uefi/providers/hii/image-private.h"
#include<kernel/tests/selftest.h>
#include<image-decode.h>
#include"../../../utils/efi-fixtures/image-codec-data.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void decoder_test(void){
	decoded_image image={0};
	check(
		!image_decode(image_fixture_png,sizeof(image_fixture_png),IMAGE_ENCODING_PNG,4,&image)&&image.width==2&&image.height==2,
		"generic PNG adapter decodes actual complete compressed image dimensions"
	);
	if(image.pixels)check(
		image.pixels[0]==17&&image.pixels[1]==201&&image.pixels[2]==83&&image.pixels[3]==255,
		"generic PNG output retains lossless RGBA channels"
	);
	image_decode_release(&image);
	check(
		!image_decode(image_fixture_jpeg,sizeof(image_fixture_jpeg),IMAGE_ENCODING_JPEG,4,&image)&&image.width==2&&image.height==2,
		"generic baseline JPEG adapter decodes a real JFIF/Huffman/quantized stream"
	);
	if(image.pixels)check(
		image.pixels[0]>=15&&image.pixels[0]<=19&&image.pixels[1]>=199&&image.pixels[2]>=81&&image.pixels[3]==255,
		"baseline JPEG output uses RGB component order and opaque alpha"
	);
	image_decode_release(&image);
	decoded_image marker={.pixels=(void*)1,.width=17,.height=19};
	image=marker;
	check(
		image_decode(image_fixture_png,sizeof(image_fixture_png),IMAGE_ENCODING_PNG,3,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"pixel quota rejects the image before decoding and preserves output ownership"
	);
	check(
		image_decode(image_fixture_jpeg,sizeof(image_fixture_jpeg),IMAGE_ENCODING_JPEG,3,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"JPEG dimensions use the same quota before allocating final pixels"
	);
	check(
		image_decode(image_fixture_png,8,IMAGE_ENCODING_PNG,4,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"truncated PNG data cannot return partial owned pixel output"
	);
	check(
		image_decode(image_fixture_jpeg,12,IMAGE_ENCODING_JPEG,4,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"JPEG source callback respects truncated input extents"
	);
	static const uint8_t short_frame[]={0xff,0xd8,0xff,0xc0,0,3,8,0xff,0xd9};
	check(
		image_decode(short_frame,sizeof(short_frame),IMAGE_ENCODING_JPEG,4,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"undersized JPEG frame segment is rejected before fixed component fields are accessed"
	);
	static const uint8_t short_restart[]={0xff,0xd8,0xff,0xdd,0,3,0,0xff,0xd9};
	check(
		image_decode(short_restart,sizeof(short_restart),IMAGE_ENCODING_JPEG,4,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"JPEG restart interval must carry exactly two parameter bytes"
	);
	uint8_t corrupt[sizeof(image_fixture_png)];
	memcpy(corrupt,image_fixture_png,sizeof(corrupt));
	corrupt[sizeof(corrupt)-1]^=1;
	check(
		image_decode(corrupt,sizeof(corrupt),IMAGE_ENCODING_PNG,4,&image)==EINVAL&&!memcmp(&image,&marker,sizeof(image)),
		"PNG checksum failures retain no output buffer or permissive decoder override"
	);
}

static void release(void*data){
	efi_domain_unref(data);
}

static void native(const char*path,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create isolated HII Image Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish complete Image/String/Database protocols atomically"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-hii-image",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual HII Image native method/codec/fault fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start HII Image fixture");
		user_task_discard(child);
	}else{
		int error=task_join(child,&code);
		if(fault)check(!error&&code!=0,"image-view write or GOP callback fault terminates only its Runtime");
		else check(
			!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native all-method, readonly-view, PNG/JPEG, GOP stack ABI and writable protocol hooks pass"
		);
	}
	task_put(pin);
	if(fault){
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault unwind drains method continuation, mapped pixels, guest argument stack and provider pins"
		);
	}else{
		(void)efi_domain_query(domain,&after);
		efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
		check(
			state&&!state->bytes&&state->image_views&&state->image_view_bytes,
			"database removal reclaims raw images while returned immutable snapshots retain their independent lifetime"
		);
		check(
			efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&!domain->provider_calls,
			"draw metadata/pixel pools and ten-argument guest stacks return to baseline"
		);
		check(!efi_domain_destroy(domain),"normal Runtime destruction quiesces image views before generic region teardown");
		(void)efi_domain_query(domain,&after);
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,
			"destroying the Runtime reclaims every retained image snapshot and related service backing"
		);
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int image_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/hii-image-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	decoder_test();
	native("/efi/hii-image-probe.efi",false);
	native("/efi/hii-image-fault.efi",true);
	native("/efi/hii-image-gop-fault.efi",true);
	log_info("EFI HII image self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_hii_image,"efi-hii-image","Native HII Image, compressed codecs and GOP callbacks",
	image_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
