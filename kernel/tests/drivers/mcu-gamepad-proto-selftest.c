/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The gamepad microcontroller's protocol (docs/design/uart-gamepad-mcu.md
 * section 9.1): a byte-chunk state machine with a spy for what it answers
 * and a clock the test moves.
 */

#define TAG "mcu-gamepad-proto-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/mcu-gamepad-proto.h"

static unsigned passed,failed;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* The spy: what the protocol asked of the device. */
static unsigned answers,configured,reports;
static uint8_t last_report[MCU_REPORT_USED];
static void spy_answer(void*ctx){(void)ctx;answers++;}
static void spy_configured(void*ctx){(void)ctx;configured++;}
static void spy_report(void*ctx,const uint8_t data[MCU_REPORT_USED]){
	(void)ctx;
	reports++;
	memcpy(last_report,data,MCU_REPORT_USED);
}
static const mcu_proto_ops spy={.answer=spy_answer,.configured=spy_configured,.report=spy_report};
static void spy_reset(void){answers=configured=reports=0;memzero(last_report,sizeof(last_report));}

/* A frame around data, with its check byte; returns its length. */
static size_t make(uint8_t*out,uint8_t sequence,uint8_t command,uint16_t length,const uint8_t*data,size_t given){
	uint8_t check=0;
	memcpy(out,mcu_header,MCU_HEADER_LENGTH);
	out[4]=sequence,out[5]=command,out[6]=(uint8_t)length,out[7]=(uint8_t)(length>>8);
	memcpy(out+8,data,given);
	for(size_t i=4;i<8U+given;i++)check^=out[i];
	out[8+given]=check;
	return 9U+given;
}
static size_t hello(uint8_t*out,uint8_t sequence){
	const uint8_t data[1]={MCU_CONTROL_HELLO};
	return make(out,sequence,MCU_CMD_CONTROL,1,data,1);
}
static size_t report(uint8_t*out,uint8_t sequence,size_t length){
	uint8_t data[26];
	for(size_t i=0;i<sizeof(data);i++)data[i]=(uint8_t)(0x10+i);
	return make(out,sequence,MCU_CMD_REPORT,(uint16_t)length,data,length<=26?length:26);
}

static unsigned feed(mcu_proto*proto,const uint8_t*data,size_t count,uint64_t now){
	return mcu_proto_feed(proto,data,count,now,&spy,NULL);
}

static void test_parser(void){
	mcu_proto proto;
	uint8_t frame[64],noise[96];
	size_t n,whole;

	/* A header split across chunks, a byte at a time. */
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,1,14);
	for(size_t i=0;i<n;i++)feed(&proto,frame+i,1,0);
	check(reports==1&&!memcmp(last_report,"\x10\x11\x12\x13",4),"a report split into single bytes is accepted");
	spy_reset();
	feed(&proto,frame,2,0),feed(&proto,frame+2,3,0),feed(&proto,frame+5,n-5,0);
	check(reports==1,"a report whose header is split across chunks is accepted");

	/* Resynchronisation in noise, header bytes in it included. */
	mcu_proto_reset(&proto),spy_reset();
	const uint8_t junk[]={0x00,0xa5,0xd3,0x11,0xa5,0xa5,0xd3,0x5a,0x00,0xff,0xa5};
	memcpy(noise,junk,sizeof(junk));
	n=sizeof(junk)+report(noise+sizeof(junk),2,14);
	feed(&proto,noise,n,0);
	check(reports==1,"a report after noise with partial headers is found");

	/* A false header prefix right before a real header: the real frame is still found. */
	mcu_proto_reset(&proto),spy_reset();
	const uint8_t fake[]={0xa5,0xd3,0x5a,0xa5,0xd3,0xa5};
	memcpy(noise,fake,sizeof(fake));
	n=sizeof(fake)+report(noise+sizeof(fake),2,14);
	feed(&proto,noise,n,0);
	check(reports==1,"a report right after false header prefixes is found");

	/* A frame whose payload holds a false prefix, its check failing, then a real frame. */
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,3,14);
	frame[10]=0xa5,frame[11]=0xd3,frame[12]=0x5a,frame[13]=0xa5;
	memcpy(noise,frame,n);
	whole=report(noise+n,4,14);
	feed(&proto,noise,n+whole,0);
	check(reports==1&&proto.parser.bad>=1,"a bad frame holding a false prefix in its payload gives way to the next real frame");

	/* Inside a truncated frame: a report that stops short, then a whole one. */
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,3,14);
	memcpy(noise,frame,12);
	whole=report(noise+12,4,14);
	feed(&proto,noise,12+whole,0);
	check(reports==1&&proto.parser.bad>=1,"a whole report inside a truncated one is found, the truncated one counted bad");

	/* The idle timeout: a frame not done within 20 ms of its first header byte is abandoned. */
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,5,14);
	feed(&proto,frame,10,0);
	feed(&proto,frame+10,n-10,MCU_IDLE_TIMEOUT_MS+1);
	check(!reports&&proto.parser.bad==1,"a frame still open after 20 ms is abandoned");
	feed(&proto,frame,n,100);
	check(reports==1,"the next whole frame after a timeout is accepted");
	spy_reset();
	feed(&proto,frame,10,200);
	feed(&proto,frame+10,n-10,200+MCU_IDLE_TIMEOUT_MS);
	check(reports==1,"a frame done exactly at 20 ms is still accepted");

	/* Report lengths: only 14 and 26 pass; 26 uses its first 14 bytes. */
	const size_t lengths[]={13,14,26,300,65535};
	const unsigned want[]={0,1,1,0,0};
	for(size_t k=0;k<ARRAY_SIZE(lengths);k++){
		mcu_proto_reset(&proto),spy_reset();
		n=report(frame,6,lengths[k]);
		/* A rejected length is dropped at once, so the next frame still passes. */
		size_t next=report(frame+n,7,14);
		feed(&proto,frame,n+next,0);
		char name[80];
		snprintf(name,sizeof(name),"a report of length %zu is %s",lengths[k],want[k]?"accepted":"dropped");
		check(reports==want[k]+1U,name);
	}
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,8,26);
	feed(&proto,frame,n,0);
	check(reports==1&&last_report[13]==0x10+13,"a 26-byte report passes its first 14 bytes");

	/* A bad check byte. */
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,9,14);
	frame[n-1]^=0x40;
	check(feed(&proto,frame,n,0)==1&&!reports,"a report with a bad check byte is dropped and counted");
}

static void test_answers(void){
	mcu_proto proto;
	uint8_t frame[64];
	size_t n;

	/* Unknown commands and wrong-length hellos are never answered. */
	mcu_proto_reset(&proto),spy_reset();
	const uint8_t one[1]={MCU_CONTROL_HELLO},two[2]={MCU_CONTROL_HELLO,0};
	n=make(frame,1,0x03,1,one,1);
	feed(&proto,frame,n,0);
	n=make(frame,2,MCU_CMD_CONTROL,2,two,2);
	feed(&proto,frame,n,0);
	const uint8_t other[1]={0x02};
	n=make(frame,3,MCU_CMD_CONTROL,1,other,1);
	feed(&proto,frame,n,0);
	check(!answers&&!configured&&proto.parser.bad==3,"unknown commands, wrong-length hellos and unknown controls are dropped, unanswered");

	/* A hello is answered; an acknowledgement or a report marks the MCU configured. */
	n=hello(frame,4);
	feed(&proto,frame,n,1000);
	check(answers==1&&!proto.configured,"a hello is answered");
	const uint8_t ack[1]={MCU_CONTROL_ACK};
	n=make(frame,5,MCU_CMD_CONTROL,1,ack,1);
	feed(&proto,frame,n,1010);
	check(configured==1&&proto.configured,"an acknowledgement marks the MCU configured");

	/* Hellos are rate-limited to one answer per 250 ms; one after configuration is a reset. */
	n=hello(frame,6);
	feed(&proto,frame,n,1100);
	check(answers==1&&!proto.configured,"a hello within 250 ms is not answered again, and unconfigures");
	feed(&proto,frame,n,1000+MCU_HELLO_INTERVAL_MS);
	check(answers==2,"a hello 250 ms after the last answer is answered");
	n=report(frame,7,14);
	feed(&proto,frame,n,1300);
	check(configured==2&&proto.configured&&reports==1,"a report marks the MCU configured again");

	/* No hello means no answer. */
	mcu_proto_reset(&proto),spy_reset();
	n=report(frame,8,14);
	feed(&proto,frame,n,0);
	check(!answers,"reports alone are never answered");
}

static void test_writes(void){
	mcu_proto proto;
	uint8_t frame[MCU_REPORT_CONFIG_FRAME];
	static const uint8_t expected[MCU_REPORT_CONFIG_FRAME]={
		0xa5,0xd3,0x5a,0x3d,0x01,0x01,0x0a,0x00,
		0x05,0x01,0x00,0x00,0x00,0x0a,0x00,0x00,0x00,0x04,
		/* XOR of 01 01 0a 00 05 01 00 00 00 0a 00 00 00 04 */
		0x00,
	};
	mcu_proto_reset(&proto);
	check(mcu_build_report_config(&proto,frame)==MCU_REPORT_CONFIG_FRAME&&!memcmp(frame,expected,sizeof(frame)),
		"the report configuration frame is byte-exact, sequence 1");

	/* The sequence runs 1 to 255 and wraps to 1, never 0. */
	bool ordered=true;
	for(unsigned want=2;want<=255U;want++){
		mcu_build_report_config(&proto,frame);
		uint8_t check_byte=0;
		for(size_t i=4;i<MCU_REPORT_CONFIG_FRAME-1U;i++)check_byte^=frame[i];
		if(frame[4]!=want||frame[MCU_REPORT_CONFIG_FRAME-1U]!=check_byte)ordered=false;
	}
	mcu_build_report_config(&proto,frame);
	check(ordered&&frame[4]==1,"the sequence runs 1 to 255, every frame checked, then wraps to 1");

	/* A retry starts over: its first frame uses 1 again. */
	mcu_build_report_config(&proto,frame);
	mcu_proto_reset(&proto);
	mcu_build_report_config(&proto,frame);
	check(frame[4]==1,"after a reset the next frame uses sequence 1");
}

static void test_decode(void){
	/* Buttons are big-endian; each ADC word is little-endian and 12 bits. */
	const uint8_t data[MCU_REPORT_USED]={0x80,0x01,0x23,0xf1,0xff,0x0f,0x00,0x08,0x34,0x02,0x00,0x00,0xff,0xff};
	mcu_report r;
	mcu_report_decode(data,&r);
	check(r.buttons==0x8001&&r.adc[0]==0x123&&r.adc[1]==0xfff&&r.adc[2]==0x800&&r.adc[3]==0x234&&
		r.adc[4]==0&&r.adc[5]==0xfff,"a report decodes to big-endian buttons and 12-bit little-endian ADC words");
}

static int run_tests(void){
	passed=failed=0;
	test_parser();
	test_answers();
	test_writes();
	test_decode();
	log_info("mcu gamepad protocol self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mcu_gamepad_proto,"mcu-gamepad-proto","gamepad microcontroller protocol",run_tests,SELFTEST_DEFAULT);
