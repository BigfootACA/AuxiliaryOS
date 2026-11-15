/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<auxmedia.h>
#include<kernel/media/mtcodec.h>

static int read_all(const char*path,uint8_t**data,size_t*size){
	FILE*f=fopen(path,"rb");
	if(!f)return -1;
	fseek(f,0,SEEK_END);
	long length=ftell(f);
	fseek(f,0,SEEK_SET);
	if(length<=0||length>16*1024*1024||fseek(f,0,SEEK_SET)){
		fclose(f);return errno=EINVAL,-1;
	}
	uint8_t*buffer=malloc((size_t)length);
	if(!buffer){fclose(f);return -1;}
	if(fread(buffer,1,(size_t)length,f)!=(size_t)length){
		free(buffer);fclose(f);return -1;
	}
	fclose(f);*data=buffer;*size=(size_t)length;
	return 0;
}

static int make_buffer(size_t size,uint8_t**map){
	int fd=memfd_create("mediactl-buffer",MFD_CLOEXEC);
	if(fd<0)return -1;
	if(ftruncate(fd,(off_t)size)){close(fd);return -1;}
	*map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(*map==MAP_FAILED){close(fd);return -1;}
	return fd;
}

static int decode(const char*path,const char*expected){
	uint8_t*data=NULL;
	size_t size=0;
	if(read_all(path,&data,&size))return 1;
	if(size<sizeof(mtcodec_frame_header)){
		fprintf(stderr,"mediactl: %s is too short\n",path);free(data);return 1;
	}
	mtcodec_frame_header header;
	memcpy(&header,data,sizeof(header));
	if(header.magic!=MTCODEC_MAGIC||header.header_size!=sizeof(header)||
	   !header.width||!header.height||
	   header.payload_size>size-sizeof(header)){
		fprintf(stderr,"mediactl: %s is not an mtcodec stream\n",path);
		free(data);return 1;
	}
	size_t raw_size=(size_t)header.width*header.height;
	aux_media_session session;
	if(aux_media_open(&session,"/kernel/media/mtcodec-stateful0","fwht",
	   "decode",header.width,header.height)){
		perror("mediactl: open");free(data);return 1;
	}
	uint8_t*bitstream=NULL,*frame=NULL;
	int bitstream_fd=-1,frame_fd=-1,r=1;
	if(aux_media_configure(&session,1)){perror("mediactl: configure");goto out;}
	bitstream_fd=make_buffer(size,&bitstream);
	frame_fd=make_buffer(raw_size,&frame);
	if(bitstream_fd<0||frame_fd<0){perror("mediactl: buffer");goto out;}
	memcpy(bitstream,data,size);
	if(aux_media_register(&session,0,"bitstream",bitstream_fd,size)||
	   aux_media_register(&session,64,"frame",frame_fd,raw_size)){
		perror("mediactl: register");goto out;
	}
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=1,
		.nr_slots=1,.slots={64},.user_data=1};
	aux_media_sqe submit={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.nr_slots=1,.slots={0},.bytes=(uint32_t)size,.user_data=2};
	if(aux_media_submit(&session,&give)||aux_media_submit(&session,&submit)){
		perror("mediactl: submit");goto out;
	}
	for(unsigned i=0;i<1024;i++){
		aux_media_cqe cqe;
		if(aux_media_wait(&session,&cqe,1000)){perror("mediactl: wait");goto out;}
		if(cqe.result<0){fprintf(stderr,"mediactl: job: %s\n",
			strerror(-cqe.result));goto out;}
		if(cqe.flags&AUX_CQE_FRAME){
			uint32_t checksum=mtcodec_checksum(frame,raw_size);
			printf("%u %u %08x\n",header.width,header.height,checksum);
			r=0;
			if(expected){
				char*end=NULL;
				unsigned long want=strtoul(expected,&end,16);
				if(!*expected||*end||want!=checksum){
					fprintf(stderr,"mediactl: checksum mismatch\n");
					r=1;
				}
			}
			break;
		}
	}
out:
	aux_media_close(&session);
	if(bitstream&&bitstream!=MAP_FAILED)munmap(bitstream,size);
	if(frame&&frame!=MAP_FAILED)munmap(frame,raw_size);
	if(bitstream_fd>=0)close(bitstream_fd);
	if(frame_fd>=0)close(frame_fd);
	free(data);
	return r;
}

int main(int argc,char**argv){
	if((argc==3||argc==4)&&!strcmp(argv[1],"decode"))
		return decode(argv[2],argc==4?argv[3]:NULL);
	fprintf(stderr,"usage: mediactl decode FILE.fwht [EXPECTED_CHECKSUM]\n");
	return 2;
}
