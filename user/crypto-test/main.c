/* SPDX-License-Identifier: BSD-3-Clause-only */
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/socket.h>
#include<linux/if_alg.h>

static unsigned checks,failures;
static void check(int ok,const char*name){
	checks++;
	if(!ok){failures++;printf("FAIL af_alg: %s (%d)\n",name,errno);}
}

static int parent(const char*type,const char*name,const void*key,size_t length){
	struct sockaddr_alg sa={.salg_family=AF_ALG};
	int fd=socket(AF_ALG,SOCK_SEQPACKET,0);
	if(fd<0)return -1;
	memcpy(sa.salg_type,type,strlen(type)+1);memcpy(sa.salg_name,name,strlen(name)+1);
	if(bind(fd,(const struct sockaddr*)&sa,sizeof(sa))<0||
		(key&&setsockopt(fd,SOL_ALG,ALG_SET_KEY,key,length)<0)){close(fd);return -1;}
	return fd;
}

static ssize_t request(int fd,unsigned op,const void*iv,size_t ivlen,unsigned aad,const void*data,size_t length){
	union{struct cmsghdr align;uint8_t bytes[160];}control={0};
	struct iovec iov={.iov_base=(void*)data,.iov_len=length};
	struct msghdr msg={.msg_iov=&iov,.msg_iovlen=1,.msg_control=control.bytes};
	struct cmsghdr*h=(void*)control.bytes;
	h->cmsg_level=SOL_ALG;h->cmsg_type=ALG_SET_OP;h->cmsg_len=CMSG_LEN(sizeof(op));
	memcpy(CMSG_DATA(h),&op,sizeof(op));
	size_t used=CMSG_SPACE(sizeof(op));
	if(iv){
		h=(void*)(control.bytes+used);h->cmsg_level=SOL_ALG;h->cmsg_type=ALG_SET_IV;
		h->cmsg_len=CMSG_LEN(sizeof(struct af_alg_iv)+ivlen);
		struct af_alg_iv*v=(void*)CMSG_DATA(h);v->ivlen=ivlen;memcpy(v->iv,iv,ivlen);
		used+=CMSG_SPACE(sizeof(*v)+ivlen);
	}
	h=(void*)(control.bytes+used);h->cmsg_level=SOL_ALG;h->cmsg_type=ALG_SET_AEAD_ASSOCLEN;
	h->cmsg_len=CMSG_LEN(sizeof(aad));memcpy(CMSG_DATA(h),&aad,sizeof(aad));
	msg.msg_controllen=used+(aad?CMSG_SPACE(sizeof(aad)):0);
	return sendmsg(fd,&msg,0);
}

static void hashes(void){
	static const uint8_t sha1[]={0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,
		0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d};
	int fd=parent("hash","sha1",NULL,0),op=-1,copy=-1;
	uint8_t out[64];
	check(fd>=0,"bind sha1");if(fd<0)return;
	check((op=accept(fd,NULL,NULL))>=0,"accept sha1");
	check(send(op,"a",1,MSG_MORE)==1,"hash first fragment");
	check((copy=accept(op,NULL,NULL))>=0,"clone pending hash");
	check(send(op,"bc",2,MSG_MORE)==2&&read(op,out,20)==20&&!memcmp(out,sha1,20),"read finalizes MSG_MORE stream");
	check(send(copy,"b",1,MSG_MORE)==1&&send(copy,"c",1,0)==1&&read(copy,out,20)==20&&
		!memcmp(out,sha1,20),"clone completes independently");
	close(copy);close(op);close(fd);
	fd=parent("hash","sha1",NULL,0);
	check(fd>=0,"bind SHA1 for finalized accept");
	if(fd>=0){
		op=accept(fd,NULL,NULL);
		check(op>=0&&send(op,"abc",3,0)==3&&read(op,out,20)==20,
			"finalize SHA1 before accepting a child");
		copy=accept(op,NULL,NULL);
		check(copy>=0,"accept a child from a finalized SHA1 parent");
		if(copy>=0){
			check(send(copy,"a",1,0)==1&&read(copy,out,20)==20,
				"finalized SHA1 parent creates a fresh child stream");
			close(copy);
		}
		close(op);close(fd);
	}
	static const uint8_t cmac[]={0xbb,0x1d,0x69,0x29,0xe9,0x59,0x37,0x28,0x7f,0xa3,0x7d,0x12,0x9b,0x75,0x67,0x46};
	static const uint8_t key[]={0x2b,0x7e,0x15,0x16,0x28,0xae,0xd2,0xa6,0xab,0xf7,0x15,0x88,0x09,0xcf,0x4f,0x3c};
	fd=parent("hash","cmac(aes)",key,16);
	check(fd>=0,"bind CMAC");if(fd<0)return;
	op=accept(fd,NULL,NULL);
	check(op>=0&&send(op,"",0,0)==0&&read(op,out,16)==16&&!memcmp(out,cmac,16),"RFC4493 empty CMAC");
	close(op);close(fd);
}

static void gcm(void){
	uint8_t key[16]={0},iv[12]={0},input[9]={1,2,3,4,5,6,7,8,9},cipher[25],plain[9];
	int fd=parent("aead","gcm(aes)",key,16),op=-1;
	check(fd>=0,"bind GCM");if(fd<0)return;
	check(!setsockopt(fd,SOL_ALG,ALG_SET_AEAD_AUTHSIZE,NULL,16),"authsize NULL optval and size in optlen");
	check((op=accept(fd,NULL,NULL))>=0,"accept GCM");
	check(request(op,ALG_OP_ENCRYPT,iv,12,4,input,9)==9,"GCM send assoclen cmsg");
	check(read(op,cipher,sizeof(cipher))==25&&!memcmp(cipher,input,4),"GCM returns AAD, ciphertext and tag");
	close(op);op=accept(fd,NULL,NULL);
	check(request(op,ALG_OP_DECRYPT,iv,12,4,cipher,25)==25&&read(op,plain,9)==9&&
		!memcmp(plain,input,9),"GCM decrypt authenticates AAD and plaintext");
	close(op);op=accept(fd,NULL,NULL);cipher[24]^=1;
	check(request(op,ALG_OP_DECRYPT,iv,12,4,cipher,25)==25&&read(op,plain,9)<0&&errno==EBADMSG,"GCM read rejects corrupt tag");
	close(op);close(fd);
}

static void keywrap(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	static const uint8_t wrapped[]={0x1f,0xa6,0x8b,0x0a,0x81,0x12,0xb4,0x47,0xae,0xf3,0x4b,0xd8,
		0xfb,0x5a,0x7b,0x82,0x9d,0x3e,0x86,0x23,0x71,0xd2,0xcf,0xe5};
	static const uint8_t expected[]={0,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
	uint8_t out[16];int fd=parent("skcipher","kw(aes)",key,16),op=-1;
	check(fd>=0,"bind keywrap");if(fd<0)return;
	op=accept(fd,NULL,NULL);
	check(op>=0&&request(op,ALG_OP_DECRYPT,wrapped,8,0,wrapped+8,16)==16&&read(op,out,16)==16&&
		!memcmp(out,expected,16),"RFC3394 unwrap with integrity prefix in IV");
	close(op);close(fd);
}

static void accept_state(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	uint8_t iv[16]={0},bad=0,output[16];
	int fd=parent("skcipher","cbc(aes)",key,sizeof(key)),op=-1,copy=-1;
	check(fd>=0,"bind CBC for accepted-state isolation");
	if(fd<0)return;
	op=accept(fd,NULL,NULL);
	check(op>=0,"accept CBC for accepted-state isolation");
	if(op<0){close(fd);return;}
	check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,&bad,sizeof(bad))==1,
		"queue an invalid CBC request before cloning");
	copy=accept(op,NULL,NULL);
	check(copy>=0,"clone a cipher socket after a failed request");
	if(copy>=0){
		errno=0;
		check(read(copy,output,sizeof(output))<0&&errno==EAGAIN,
			"accepted cipher state does not inherit a pending error");
		close(copy);
	}
	close(op);close(fd);
}

static void accept_alloc_failure(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	uint8_t digest[20];
	uint32_t fail_count;int fd,op,copy,probe;
	fd=parent("skcipher","cbc(aes)",key,sizeof(key));
	check(fd>=0,"bind CBC for accepted-key allocation failure");
	if(fd>=0){
		fail_count=1;
		check(!setsockopt(fd,SOL_ALG,ALG_SET_TEST_FAIL_ALLOC,&fail_count,sizeof(fail_count)),
			"inject accepted-key allocation failure");
		errno=0;copy=accept(fd,NULL,NULL);
		check(copy<0&&errno==ENOMEM,"reject an accepted child when key copy allocation fails");
		copy=accept(fd,NULL,NULL);
		check(copy>=0,"parent survives accepted-key allocation failure");
		if(copy>=0)close(copy);
		close(fd);
	}
	fd=parent("hash","hmac(sha1)",key,sizeof(key));
	check(fd>=0,"bind HMAC for accepted-input allocation failure");
	if(fd>=0){
		op=accept(fd,NULL,NULL);
		check(op>=0&&send(op,"a",1,MSG_MORE)==1,"prepare accepted-input allocation failure");
		if(op>=0){
			fail_count=2;
			check(!setsockopt(op,SOL_ALG,ALG_SET_TEST_FAIL_ALLOC,&fail_count,sizeof(fail_count)),
				"inject accepted-input allocation failure");
			errno=0;copy=accept(op,NULL,NULL);
			check(copy<0&&errno==ENOMEM,"reject an accepted child when input copy allocation fails");
			copy=accept(op,NULL,NULL);
			check(copy>=0,"parent can be accepted after input copy allocation failure");
			if(copy>=0){
				check(send(copy,"bc",2,0)==2&&read(copy,digest,sizeof(digest))==(ssize_t)sizeof(digest),
					"retry accepted HMAC stream after input copy allocation failure");
				close(copy);
			}
			close(op);
			check((probe=parent("hash","sha1",NULL,0))>=0,
				"kernel survives accepted-input allocation failure");
			if(probe>=0)close(probe);
		}
		close(fd);
	}
	fd=parent("hash","sha1",NULL,0);
	check(fd>=0,"bind SHA1 for accepted-hash allocation failure");
	if(fd>=0){
		op=accept(fd,NULL,NULL);
		check(op>=0&&send(op,"a",1,MSG_MORE)==1,"prepare accepted-hash allocation failure");
		if(op>=0){
			fail_count=1;
			check(!setsockopt(op,SOL_ALG,ALG_SET_TEST_FAIL_ALLOC,&fail_count,sizeof(fail_count)),
				"inject accepted-hash allocation failure");
			errno=0;copy=accept(op,NULL,NULL);
			check(copy<0&&errno==ENOMEM,"reject an accepted child when hash clone allocation fails");
			copy=accept(op,NULL,NULL);
			check(copy>=0,"parent survives accepted-hash allocation failure");
			if(copy>=0)close(copy);
			close(op);
		}
		close(fd);
	}
}

static void aead_limits(void){
	const unsigned assoc=(1U<<20)-8;
	uint8_t key[16]={0},iv[12]={0},input=0,output[32];
	int fd,op=-1;
	fd=parent("aead","gcm(aes)",key,sizeof(key));
	check(fd>=0,"bind GCM for assoclen boundary validation");
	if(fd<0)return;
	check(!setsockopt(fd,SOL_ALG,ALG_SET_AEAD_AUTHSIZE,NULL,16),
		"set the GCM authentication tag size");
	op=accept(fd,NULL,NULL);
	check(op>=0,"accept GCM for assoclen boundary validation");
	if(op>=0){
		check(request(op,ALG_OP_DECRYPT,iv,sizeof(iv),assoc,&input,sizeof(input))==1,
			"queue an AEAD request with an assoclen near the input limit");
		errno=0;
		check(read(op,output,sizeof(output))<0&&errno==EINVAL,
			"reject an AEAD assoclen above the submitted input length");
		close(op);
	}
	close(fd);
}

static void output_state(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	uint8_t iv[16]={0},block[16]={0},output[32];
	int fd=parent("skcipher","cbc(aes)",key,sizeof(key)),op=-1;
	check(fd>=0,"bind CBC for unread-output gating");
	if(fd<0)return;
	op=accept(fd,NULL,NULL);
	check(op>=0,"accept CBC for unread-output gating");
	if(op>=0){
		check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,block,sizeof(block))==16,
			"queue the first CBC output");
		errno=0;
		check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,block,sizeof(block))<0&&errno==EINVAL,
			"reject a send while CBC output is unread");
		check(read(op,output,sizeof(output))==16,"read the first CBC output");
		check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,block,sizeof(block))==16&&
			read(op,output,sizeof(output))==16,
			"a rejected unread-output send leaves no input behind");
		close(op);
	}
	close(fd);
}

static void pending_error(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	uint8_t iv[16]={0},bad=0,output[32];
	int fd=parent("skcipher","cbc(aes)",key,sizeof(key)),op=-1;
	check(fd>=0,"bind CBC for pending-error retention");
	if(fd<0)return;
	op=accept(fd,NULL,NULL);
	check(op>=0,"accept CBC for pending-error retention");
	if(op>=0){
		check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,&bad,sizeof(bad))==1,
			"queue a failing CBC request");
		errno=0;
		check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,&bad,sizeof(bad))<0&&errno==EINVAL,
			"reject a send while a CBC error is pending");
		errno=0;
		check(read(op,output,sizeof(output))<0&&errno==EINVAL,
			"the next recv reports the first cipher error");
		errno=0;
		check(read(op,output,sizeof(output))<0&&errno==EAGAIN,
			"a rejected pending-error send leaves no second error or output");
		close(op);
	}
	close(fd);
}

static void allocation_failure(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	uint8_t iv[16]={0},block[16]={0};
	uint32_t one=1;
	int fd=parent("skcipher","cbc(aes)",key,sizeof(key)),op=-1,probe;
	check(fd>=0,"bind CBC for output allocation failure");
	if(fd<0)return;
	op=accept(fd,NULL,NULL);
	check(op>=0,"accept CBC for output allocation failure");
	if(op>=0){
		check(!setsockopt(op,SOL_ALG,ALG_SET_TEST_FAIL_ALLOC,&one,sizeof(one)),
			"inject the next AF_ALG output allocation failure");
		check(request(op,ALG_OP_ENCRYPT,iv,sizeof(iv),0,block,sizeof(block))==16,
			"defer the injected output allocation failure");
		close(op);
		check((probe=parent("hash","sha1",NULL,0))>=0,
			"kernel survives closing after an output allocation failure");
		if(probe>=0)close(probe);
		close(fd);
	}else close(fd);
}

static int bind_again(int fd,const char*type,const char*name){
	struct sockaddr_alg sa={.salg_family=AF_ALG};
	memcpy(sa.salg_type,type,strlen(type)+1);memcpy(sa.salg_name,name,strlen(name)+1);
	return bind(fd,(const struct sockaddr*)&sa,sizeof(sa));
}

static void rebinding(void){
	static const uint8_t key[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
	static const uint8_t sha256[]={0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
		0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
	static const uint8_t sha512_empty[]={0xcf,0x83,0xe1,0x35,0x7e,0xef,0xb8,0xbd,0xf1,0x54,0x28,0x50,0xd6,0x6d,0x80,0x07,
		0xd6,0x20,0xe4,0x05,0x0b,0x57,0x15,0xdc,0x83,0xf4,0xa9,0x21,0xd3,0x6c,0xe9,0xce,
		0x47,0xd0,0xd1,0x3c,0x5d,0x85,0xf2,0xb0,0xff,0x83,0x18,0xd2,0x87,0x7e,0xec,0x2f,
		0x63,0xb9,0x31,0xbd,0x47,0x41,0x7a,0x81,0xa5,0x38,0x32,0x7a,0xf9,0x27,0xda,0x3e};
	uint8_t out[64];
	int fd=parent("hash","sha256",NULL,0),op;
	check(fd>=0,"bind SHA256 for rebinding");
	if(fd<0)return;
	op=accept(fd,NULL,NULL);
	errno=0;
	check(op>=0&&bind_again(fd,"hash","sha1")<0&&errno==EBUSY,"a parent with an accepted child keeps its algorithm");
	if(op>=0)close(op);
	check(!bind_again(fd,"hash","sha1"),"rebind once the child is closed");
	check(bind_again(fd,"hash","nope")<0&&errno==ENOENT&&!bind_again(fd,"hash","sha256")&&
		bind_again(fd,"hash","nope")<0,"an unknown algorithm is refused");
	op=accept(fd,NULL,NULL);
	check(op>=0&&send(op,"abc",3,0)==3&&read(op,out,32)==32&&!memcmp(out,sha256,32),
		"a refused bind leaves the socket as it was");
	if(op>=0)close(op);
	close(fd);
	fd=parent("hash","md5",NULL,0);
	check(fd>=0&&send(fd,"a",1,MSG_MORE)==1,"leave a hash pending on an unaccepted socket");
	check(!bind_again(fd,"hash","sha512")&&read(fd,out,64)==64&&!memcmp(out,sha512_empty,64),
		"rebinding drops the pending hash");
	if(fd>=0)close(fd);
	fd=parent("hash","hmac(sha1)",key,sizeof(key));
	check(fd>=0&&!bind_again(fd,"hash","hmac(sha1)"),"rebind a keyed socket");
	op=accept(fd,NULL,NULL);
	errno=0;
	check(op>=0&&send(op,"a",1,0)<0&&errno==EINVAL,"rebinding drops the key");
	if(op>=0)close(op);
	if(fd>=0)close(fd);
}

int main(void){
	hashes();gcm();keywrap();accept_state();accept_alloc_failure();aead_limits();output_state();pending_error();allocation_failure();
	rebinding();
	printf("af_alg: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
