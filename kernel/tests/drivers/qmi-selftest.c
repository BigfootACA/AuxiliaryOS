/* SPDX-License-Identifier: GPL-2.0-only */

#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/soc/qcom/qmi.h>
#include<kernel/tests/selftest.h>

typedef struct qmi_test_child{
	uint64_t address;
	char name[8];
}qmi_test_child;

typedef struct qmi_test_message{
	qmi_response_type_v01 resp;
	uint8_t valid;
	uint32_t count;
	uint16_t values[3];
	qmi_test_child child;
}qmi_test_message;

static const qmi_elem_info child_ei[]={
	{QMI_UNSIGNED_8_BYTE,1,8,NO_ARRAY,0,offsetof(qmi_test_child,address),NULL},
	{QMI_STRING,8,1,NO_ARRAY,0,offsetof(qmi_test_child,name),NULL},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info message_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,offsetof(qmi_test_message,resp),qmi_response_type_v01_ei},
	{QMI_OPT_FLAG,1,1,NO_ARRAY,0x10,offsetof(qmi_test_message,valid),NULL},
	{QMI_DATA_LEN,1,1,NO_ARRAY,0x10,offsetof(qmi_test_message,count),NULL},
	{QMI_UNSIGNED_2_BYTE,3,2,VAR_LEN_ARRAY,0x10,offsetof(qmi_test_message,values),NULL},
	{QMI_STRUCT,1,sizeof(qmi_test_child),NO_ARRAY,0x11,offsetof(qmi_test_message,child),child_ei},
	{.data_type=QMI_EOTI},
};

static int qmi_selftest(void){
	static const uint8_t vector[]={
		2,0x34,0x12,0x24,0,0x1d,0,
		2,4,0,0,0,0,0,
		0x10,5,0,2,0x34,0x12,0xcd,0xab,
		0x11,11,0,8,7,6,5,4,3,2,1,2,'f','w',
	};
	qmi_test_message in={
		.valid=1,.count=2,.values={0x1234,0xabcd},
		.child={.address=0x0102030405060708ULL,.name="fw"},
	},out={0};
	uint8_t malformed[sizeof(vector)+8];
	void*encoded=NULL;
	size_t len=sizeof(vector)-sizeof(qmi_header);
	int r;
	r=qmi_encode_message(&encoded,QMI_RESPONSE,0x24,&len,0x1234,message_ei,&in);
	if(r)return r;
	if(len!=sizeof(vector)||memcmp(encoded,vector,len)){r=EIO;goto out;}
	r=qmi_decode_message(encoded,len,message_ei,&out);
	if(r)goto out;
	if(!out.valid||out.count!=2||out.values[0]!=0x1234||out.values[1]!=0xabcd||
		out.child.address!=in.child.address||strcmp(out.child.name,"fw")){r=EIO;goto out;}
	free(encoded),encoded=NULL;
	/* Optional TLVs may be omitted only at complete element boundaries. */
	for(size_t i=0;i<sizeof(vector);i++){
		memcpy(malformed,vector,sizeof(vector));
		if(i>=sizeof(qmi_header))malformed[5]=i-sizeof(qmi_header);
		r=qmi_decode_message(malformed,i,message_ei,&out);
		if((i==14||i==22)?r!=0:r==0)return EIO;
	}
	memcpy(malformed,vector,sizeof(vector));
	malformed[17]=4;
	if(!qmi_decode_message(malformed,sizeof(vector),message_ei,&out))return EIO;
	memcpy(malformed,vector,sizeof(vector));
	malformed[33]=7;
	if(!qmi_decode_message(malformed,sizeof(vector),message_ei,&out))return EIO;
	memcpy(malformed,vector,sizeof(vector));
	malformed[sizeof(vector)]=0x80;
	malformed[sizeof(vector)+1]=1;
	malformed[sizeof(vector)+2]=0;
	malformed[sizeof(vector)+3]=0xaa;
	malformed[5]+=4;
	if(qmi_decode_message(malformed,sizeof(vector)+4,message_ei,&out))return EIO;
	malformed[sizeof(vector)]=1;
	if(!qmi_decode_message(malformed,sizeof(vector)+4,message_ei,&out))return EIO;
	memcpy(malformed,vector,sizeof(vector));
	memcpy(malformed+sizeof(vector),vector+7,7);
	malformed[5]+=7;
	if(!qmi_decode_message(malformed,sizeof(vector)+7,message_ei,&out))return EIO;
	len=sizeof(vector)-sizeof(qmi_header)-1;
	if(qmi_encode_message(&encoded,QMI_RESPONSE,0x24,&len,0x1234,message_ei,&in)!=EMSGSIZE||encoded)return EIO;
	in.valid=0;
	len=sizeof(vector);
	if((r=qmi_encode_message(&encoded,QMI_RESPONSE,0x24,&len,1,message_ei,&in)))return r;
	out.valid=1;
	if(qmi_decode_message(encoded,len,message_ei,&out)||out.valid){r=EIO;goto out;}
	free(encoded),encoded=NULL;
	in.valid=1,in.count=0;
	len=sizeof(vector);
	if((r=qmi_encode_message(&encoded,QMI_RESPONSE,0x24,&len,1,message_ei,&in)))return r;
	if(qmi_decode_message(encoded,len,message_ei,&out)||!out.valid||out.count){r=EIO;goto out;}
	free(encoded),encoded=NULL;
	in.count=256;
	len=sizeof(vector);
	if(qmi_encode_message(&encoded,QMI_RESPONSE,0x24,&len,1,message_ei,&in)!=EINVAL||encoded)return EIO;
	len=0;
	if((r=qmi_encode_message(&encoded,QMI_REQUEST,0x24,&len,1,NULL,NULL)))return r;
	if(len!=7||((uint8_t*)encoded)[5])r=EIO;
out:
	free(encoded);
	return r;
}

REGISTER_DRIVER_SELFTEST(qmi,"qmi","QMI codec self test",qmi_selftest,SELFTEST_DEFAULT);
