/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Append-only AML encoder, ACPI 6.5 section 20 and 6.4 resource descriptors. */

#include<kernel/firmware/aml-bytes.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define AML_ZERO 0x00
#define AML_ONE 0x01
#define AML_ALIAS 0x06
#define AML_NAME 0x08
#define AML_BYTE_PREFIX 0x0a
#define AML_WORD_PREFIX 0x0b
#define AML_DWORD_PREFIX 0x0c
#define AML_STRING_PREFIX 0x0d
#define AML_QWORD_PREFIX 0x0e
#define AML_SCOPE 0x10
#define AML_BUFFER 0x11
#define AML_PACKAGE 0x12
#define AML_VAR_PACKAGE 0x13
#define AML_METHOD 0x14
#define AML_DUAL_NAME 0x2e
#define AML_MULTI_NAME 0x2f
#define AML_EXT 0x5b
#define AML_ROOT 0x5c
#define AML_PARENT 0x5e
#define AML_LOCAL0 0x60
#define AML_ARG0 0x68
#define AML_STORE 0x70
#define AML_INCREMENT 0x75
#define AML_SHIFT_RIGHT 0x7a
#define AML_AND 0x7b
#define AML_OR 0x7d
#define AML_DEREF_OF 0x83
#define AML_NOTIFY 0x86
#define AML_SIZE_OF 0x87
#define AML_INDEX 0x88
#define AML_CREATE_DWORD_FIELD 0x8a
#define AML_CREATE_BYTE_FIELD 0x8c
#define AML_OBJECT_TYPE 0x8e
#define AML_LAND 0x90
#define AML_LNOT 0x92
#define AML_LEQUAL 0x93
#define AML_LGREATER 0x94
#define AML_TO_INTEGER 0x99
#define AML_IF 0xa0
#define AML_ELSE 0xa1
#define AML_RETURN 0xa4
#define AML_EXT_MUTEX 0x01
#define AML_EXT_SLEEP 0x22
#define AML_EXT_ACQUIRE 0x23
#define AML_EXT_RELEASE 0x27
#define AML_EXT_CREATE_FIELD 0x13
#define AML_EXT_REGION 0x80
#define AML_EXT_FIELD 0x81
#define AML_EXT_DEVICE 0x82
#define AML_EXT_POWER_RESOURCE 0x84
#define AML_EXT_THERMAL_ZONE 0x85
#define AML_FIELD_RESERVED 0x00
#define AML_FIELD_EXT_ACCESS 0x03
#define AML_FIELD_CONNECTION 0x02

#define AML_RD_REGISTER 0x82
#define AML_RD_MEMORY32_FIXED 0x86
#define AML_RD_WORD_SPACE 0x88
#define AML_RD_INTERRUPT 0x89
#define AML_RD_QWORD_SPACE 0x8a
#define AML_RD_GPIO 0x8c
#define AML_RD_SERIAL_BUS 0x8e
#define AML_RD_END_TAG 0x79

/* GPIO descriptor: 23-byte fixed part; its length excludes tag and length. */
#define AML_RD_GPIO_HEADER 23U
#define AML_RD_GPIO_LENGTH_BIAS 3U
#define AML_RD_GPIO_TYPE_INT 0x00
#define AML_RD_GPIO_TYPE_IO 0x01
#define AML_RD_GPIO_PULL_NONE 0x03
#define AML_RD_GPIO_CONSUMER 0x0001
#define AML_RD_GPIO_IO_UNRESTRICTED 0x0000
#define AML_RD_GPIO_IO_INPUT_ONLY 0x0001

/* Serial bus descriptor common part is 12 bytes, type data follows. */
#define AML_RD_SERIAL_HEADER 12U
#define AML_RD_SERIAL_I2C 1
#define AML_RD_SERIAL_SPI 2
#define AML_RD_SERIAL_UART 3
#define AML_RD_SERIAL_CONSUMER (1U<<1)

#define AML_OSC_UNRECOGNISED_UUID (1U<<2)
#define AML_OSC_UNRECOGNISED_REVISION (1U<<3)
#define AML_OSC_CAPABILITIES_MASKED (1U<<4)
#define AML_OSC_STATUS "CDW1"
#define AML_OSC_CONTROL "CDWC"
#define AML_CRS_BUFFER "RBUF"
#define AML_FIELD_DWORD_PRESERVE 0x03
#define AML_FIELD_ENTRY_BITS 32U

#define AML_CHUNK 1024U

void aml_bytes_init(aml_bytes*bytes){
	memset(bytes,0,sizeof(*bytes));
}

void aml_bytes_free(aml_bytes*bytes){
	free(bytes->data);
	aml_bytes_init(bytes);
}

void aml_bytes_append(aml_bytes*bytes,const void*data,size_t size){
	if(bytes->error||!size)return;
	if(size>SIZE_MAX-bytes->size){
		bytes->error=E2BIG;
		return;
	}
	if(bytes->size+size>bytes->capacity){
		size_t wanted=(bytes->size+size+AML_CHUNK-1)/AML_CHUNK*AML_CHUNK;
		uint8_t*grown=realloc(bytes->data,wanted);
		if(!grown){
			bytes->error=ENOMEM;
			return;
		}
		bytes->data=grown;
		bytes->capacity=wanted;
	}
	memcpy(bytes->data+bytes->size,data,size);
	bytes->size+=size;
}

void aml_bytes_append_byte(aml_bytes*bytes,uint8_t value){
	aml_bytes_append(bytes,&value,1);
}

static void append_le(aml_bytes*bytes,uint64_t value,size_t size){
	uint8_t raw[8];
	for(size_t i=0;i<size;i++)raw[i]=(uint8_t)(value>>(i*8));
	aml_bytes_append(bytes,raw,size);
}

void aml_bytes_append_bytes(aml_bytes*bytes,const aml_bytes*source){
	if(source->error){
		if(!bytes->error)bytes->error=source->error;
		return;
	}
	aml_bytes_append(bytes,source->data,source->size);
}

/* Takes the first error of @source into @bytes; true when @source failed. */
static bool failed(aml_bytes*bytes,const aml_bytes*source){
	if(!source||!source->error)return false;
	if(!bytes->error)bytes->error=source->error;
	return true;
}

static size_t pkg_length_bytes(size_t payload){
	for(size_t width=1;width<=4;width++){
		size_t limit=width==1?0x3f:((size_t)1<<(4+8*(width-1)))-1;
		if(payload+width<=limit)return width;
	}
	return 0;
}

void aml_gen_pkg_length(aml_bytes*bytes,size_t payload){
	size_t width=pkg_length_bytes(payload);
	if(!width){
		if(!bytes->error)bytes->error=E2BIG;
		return;
	}
	size_t total=payload+width;
	if(width==1){
		aml_bytes_append_byte(bytes,(uint8_t)total);
		return;
	}
	aml_bytes_append_byte(bytes,(uint8_t)(((width-1)<<6)|(total&0x0f)));
	for(size_t i=1;i<width;i++)aml_bytes_append_byte(bytes,(uint8_t)(total>>(4+8*(i-1))));
}

/* A field length uses the PkgLength form but counts bits, not its own bytes. */
void aml_gen_field_length(aml_bytes*bytes,size_t bits){
	if(bits<=0x3f){
		aml_bytes_append_byte(bytes,(uint8_t)bits);
		return;
	}
	size_t width;
	for(width=2;width<=4;width++)if(bits<((size_t)1<<(4+8*(width-1))))break;
	if(width>4){
		if(!bytes->error)bytes->error=E2BIG;
		return;
	}
	aml_bytes_append_byte(bytes,(uint8_t)(((width-1)<<6)|(bits&0x0f)));
	for(size_t i=1;i<width;i++)aml_bytes_append_byte(bytes,(uint8_t)(bits>>(4+8*(i-1))));
}

void aml_gen_integer(aml_bytes*bytes,uint64_t value){
	if(!value)aml_bytes_append_byte(bytes,AML_ZERO);
	else if(value==1)aml_bytes_append_byte(bytes,AML_ONE);
	else if(value<=UINT8_MAX){
		aml_bytes_append_byte(bytes,AML_BYTE_PREFIX);
		append_le(bytes,value,1);
	}else if(value<=UINT16_MAX){
		aml_bytes_append_byte(bytes,AML_WORD_PREFIX);
		append_le(bytes,value,2);
	}else if(value<=UINT32_MAX){
		aml_bytes_append_byte(bytes,AML_DWORD_PREFIX);
		append_le(bytes,value,4);
	}else{
		aml_bytes_append_byte(bytes,AML_QWORD_PREFIX);
		append_le(bytes,value,8);
	}
}

static size_t name_segment(aml_bytes*bytes,const char*path){
	char segment[4];
	size_t length;
	for(length=0;length<4&&path[length]&&path[length]!='.';length++);
	if(length==4&&path[length]&&path[length]!='.'){
		if(!bytes->error)bytes->error=EINVAL;
		return length;
	}
	for(size_t i=0;i<4;i++)segment[i]=i<length?path[i]:'_';
	aml_bytes_append(bytes,segment,4);
	return length;
}

void aml_gen_name_string(aml_bytes*bytes,const char*path){
	size_t segments=0;
	if(*path=='\\'){
		aml_bytes_append_byte(bytes,AML_ROOT);
		path++;
	}
	while(*path=='^'){
		aml_bytes_append_byte(bytes,AML_PARENT);
		path++;
	}
	if(*path){
		segments=1;
		for(const char*walk=path;*walk;walk++)if(*walk=='.')segments++;
	}
	if(!segments){
		aml_bytes_append_byte(bytes,AML_ZERO);
		return;
	}
	if(segments==2)aml_bytes_append_byte(bytes,AML_DUAL_NAME);
	else if(segments>2){
		if(segments>UINT8_MAX){
			if(!bytes->error)bytes->error=E2BIG;
			return;
		}
		aml_bytes_append_byte(bytes,AML_MULTI_NAME);
		aml_bytes_append_byte(bytes,(uint8_t)segments);
	}
	for(size_t i=0;i<segments;i++){
		path+=name_segment(bytes,path);
		if(*path=='.')path++;
	}
}

static void name_header(aml_bytes*bytes,const char*path){
	aml_bytes_append_byte(bytes,AML_NAME);
	aml_gen_name_string(bytes,path);
}

void aml_gen_name_integer(aml_bytes*bytes,const char*path,uint64_t value){
	name_header(bytes,path);
	aml_gen_integer(bytes,value);
}

/* Always QWord-encoded, for names that something patches or scans for. */
void aml_gen_name_qword(aml_bytes*bytes,const char*path,uint64_t value){
	name_header(bytes,path);
	aml_bytes_append_byte(bytes,AML_QWORD_PREFIX);
	append_le(bytes,value,8);
}

void aml_gen_name_bytes(aml_bytes*bytes,const char*path,const aml_bytes*value){
	name_header(bytes,path);
	aml_bytes_append_bytes(bytes,value);
}

void aml_gen_string(aml_bytes*bytes,const char*value){
	aml_bytes_append_byte(bytes,AML_STRING_PREFIX);
	aml_bytes_append(bytes,value,strlen(value)+1);
}

void aml_gen_name_string8(aml_bytes*bytes,const char*path,const char*value){
	name_header(bytes,path);
	aml_gen_string(bytes,value);
}

/* Wraps an already encoded body behind @opcode and a PkgLength. */
static void wrap(aml_bytes*bytes,const uint8_t*opcode,size_t opcode_size,const aml_bytes*body){
	if(failed(bytes,body))return;
	aml_bytes_append(bytes,opcode,opcode_size);
	aml_gen_pkg_length(bytes,body->size);
	aml_bytes_append_bytes(bytes,body);
}

void aml_gen_buffer(aml_bytes*bytes,const void*data,size_t size){
	static const uint8_t opcode[]={AML_BUFFER};
	aml_bytes body;
	aml_bytes_init(&body);
	aml_gen_integer(&body,size);
	aml_bytes_append(&body,data,size);
	wrap(bytes,opcode,sizeof(opcode),&body);
	aml_bytes_free(&body);
}

void aml_gen_sized_buffer(aml_bytes*bytes,size_t size){
	static const uint8_t opcode[]={AML_BUFFER};
	aml_bytes body;
	aml_bytes_init(&body);
	aml_gen_integer(&body,size);
	wrap(bytes,opcode,sizeof(opcode),&body);
	aml_bytes_free(&body);
}

void aml_gen_package(aml_bytes*bytes,size_t count,const aml_bytes*elements){
	if(failed(bytes,elements))return;
	uint8_t opcode=count<=UINT8_MAX?AML_PACKAGE:AML_VAR_PACKAGE;
	aml_bytes body;
	aml_bytes_init(&body);
	if(count<=UINT8_MAX)aml_bytes_append_byte(&body,(uint8_t)count);
	else aml_gen_integer(&body,count);
	aml_bytes_append_bytes(&body,elements);
	wrap(bytes,&opcode,1,&body);
	aml_bytes_free(&body);
}

void aml_gen_name_unicode(aml_bytes*bytes,const char*path,const char*value){
	size_t count=strlen(value)+1;
	uint8_t*wide=calloc(count,2);
	if(!wide){
		if(!bytes->error)bytes->error=ENOMEM;
		return;
	}
	for(size_t i=0;i<count;i++)wide[i*2]=(uint8_t)value[i];
	name_header(bytes,path);
	aml_gen_buffer(bytes,wide,count*2);
	free(wide);
}

void aml_gen_resources(aml_bytes*bytes,const aml_bytes*resources){
	if(failed(bytes,resources))return;
	aml_bytes body;
	aml_bytes_init(&body);
	aml_bytes_append_bytes(&body,resources);
	aml_bytes_append_byte(&body,AML_RD_END_TAG);
	aml_bytes_append_byte(&body,0);
	if(!failed(bytes,&body))aml_gen_buffer(bytes,body.data,body.size);
	aml_bytes_free(&body);
}

void aml_gen_name_resources(aml_bytes*bytes,const char*path,const aml_bytes*resources){
	if(failed(bytes,resources))return;
	name_header(bytes,path);
	aml_gen_resources(bytes,resources);
}

void aml_gen_alias(aml_bytes*bytes,const char*source,const char*alias){
	aml_bytes_append_byte(bytes,AML_ALIAS);
	aml_gen_name_string(bytes,source);
	aml_gen_name_string(bytes,alias);
}

static void named_scope(aml_bytes*bytes,const uint8_t*opcode,size_t opcode_size,const char*path,const aml_bytes*body){
	if(failed(bytes,body))return;
	aml_bytes named;
	aml_bytes_init(&named);
	aml_gen_name_string(&named,path);
	aml_bytes_append_bytes(&named,body);
	wrap(bytes,opcode,opcode_size,&named);
	aml_bytes_free(&named);
}

void aml_gen_device(aml_bytes*bytes,const char*path,const aml_bytes*body){
	static const uint8_t opcode[]={AML_EXT,AML_EXT_DEVICE};
	named_scope(bytes,opcode,sizeof(opcode),path,body);
}

void aml_gen_thermal_zone(aml_bytes*bytes,const char*path,const aml_bytes*body){
	static const uint8_t opcode[]={AML_EXT,AML_EXT_THERMAL_ZONE};
	named_scope(bytes,opcode,sizeof(opcode),path,body);
}

void aml_gen_power_resource(aml_bytes*bytes,const char*path,uint8_t level,uint16_t order,const aml_bytes*body){
	static const uint8_t opcode[]={AML_EXT,AML_EXT_POWER_RESOURCE};
	if(failed(bytes,body))return;
	aml_bytes header;
	aml_bytes_init(&header);
	aml_bytes_append_byte(&header,level);
	append_le(&header,order,2);
	aml_bytes_append_bytes(&header,body);
	named_scope(bytes,opcode,sizeof(opcode),path,&header);
	aml_bytes_free(&header);
}

void aml_gen_scope(aml_bytes*bytes,const char*path,const aml_bytes*body){
	static const uint8_t opcode[]={AML_SCOPE};
	named_scope(bytes,opcode,sizeof(opcode),path,body);
}

static int hex_value(char digit){
	if(digit>='0'&&digit<='9')return digit-'0';
	if(digit>='a'&&digit<='f')return digit-'a'+10;
	if(digit>='A'&&digit<='F')return digit-'A'+10;
	return -1;
}

void aml_gen_uuid(aml_bytes*bytes,const char*uuid){
	uint8_t raw[16],out[16];
	size_t digit=0;
	if(strlen(uuid)!=36){
		if(!bytes->error)bytes->error=EINVAL;
		return;
	}
	for(size_t i=0;i<16;i++){
		while(uuid[digit]=='-')digit++;
		int high=hex_value(uuid[digit]),low=hex_value(uuid[digit+1]);
		if(high<0||low<0){
			if(!bytes->error)bytes->error=EINVAL;
			return;
		}
		raw[i]=(uint8_t)(high<<4|low);
		digit+=2;
	}
	/* The first three groups are little-endian numbers, the rest bytes. */
	static const uint8_t order[16]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
	for(size_t i=0;i<16;i++)out[i]=raw[order[i]];
	aml_gen_buffer(bytes,out,sizeof(out));
}

void aml_gen_rd_memory32_fixed(aml_bytes*bytes,bool writable,uint32_t base,uint32_t length){
	aml_bytes_append_byte(bytes,AML_RD_MEMORY32_FIXED);
	append_le(bytes,9,2);
	aml_bytes_append_byte(bytes,writable?1:0);
	append_le(bytes,base,4);
	append_le(bytes,length,4);
}

void aml_gen_rd_register(aml_bytes*bytes,uint8_t space,uint8_t width,uint8_t offset,uint64_t address,uint8_t access){
	aml_bytes_append_byte(bytes,AML_RD_REGISTER);
	append_le(bytes,12,2);
	aml_bytes_append_byte(bytes,space);
	aml_bytes_append_byte(bytes,width);
	aml_bytes_append_byte(bytes,offset);
	aml_bytes_append_byte(bytes,access);
	append_le(bytes,address,8);
}

void aml_gen_rd_qword_space(
	aml_bytes*bytes,uint8_t type,uint8_t general,uint8_t specific,
	uint64_t minimum,uint64_t maximum,uint64_t translation,uint64_t length
){
	aml_bytes_append_byte(bytes,AML_RD_QWORD_SPACE);
	append_le(bytes,3+5*8,2);
	aml_bytes_append_byte(bytes,type);
	aml_bytes_append_byte(bytes,general);
	aml_bytes_append_byte(bytes,specific);
	append_le(bytes,0,8);
	append_le(bytes,minimum,8);
	append_le(bytes,maximum,8);
	append_le(bytes,translation,8);
	append_le(bytes,length,8);
}

void aml_gen_rd_word_space(
	aml_bytes*bytes,uint8_t type,uint8_t general,uint8_t specific,
	uint16_t minimum,uint16_t maximum,uint16_t translation,uint16_t length
){
	aml_bytes_append_byte(bytes,AML_RD_WORD_SPACE);
	append_le(bytes,3+5*2,2);
	aml_bytes_append_byte(bytes,type);
	aml_bytes_append_byte(bytes,general);
	aml_bytes_append_byte(bytes,specific);
	append_le(bytes,0,2);
	append_le(bytes,minimum,2);
	append_le(bytes,maximum,2);
	append_le(bytes,translation,2);
	append_le(bytes,length,2);
}

void aml_gen_rd_interrupt(aml_bytes*bytes,uint8_t flags,const uint32_t*interrupts,size_t count){
	if(!count||count>UINT8_MAX){
		if(!bytes->error)bytes->error=EINVAL;
		return;
	}
	aml_bytes_append_byte(bytes,AML_RD_INTERRUPT);
	append_le(bytes,2+count*4,2);
	aml_bytes_append_byte(bytes,flags);
	aml_bytes_append_byte(bytes,(uint8_t)count);
	for(size_t i=0;i<count;i++)append_le(bytes,interrupts[i],4);
}

static void gpio(
	aml_bytes*bytes,uint8_t type,uint16_t flags,uint8_t pull,uint16_t pin,
	const char*controller,const uint8_t*vendor,uint16_t vendor_length
){
	size_t name_size=strlen(controller)+1;
	uint16_t pin_offset=AML_RD_GPIO_HEADER,name_offset=pin_offset+2;
	uint16_t vendor_offset=(uint16_t)(name_offset+name_size);
	aml_bytes_append_byte(bytes,AML_RD_GPIO);
	append_le(bytes,vendor_offset+vendor_length-AML_RD_GPIO_LENGTH_BIAS,2);
	aml_bytes_append_byte(bytes,1);
	aml_bytes_append_byte(bytes,type);
	append_le(bytes,AML_RD_GPIO_CONSUMER,2);
	append_le(bytes,flags,2);
	aml_bytes_append_byte(bytes,pull);
	append_le(bytes,0,2);
	append_le(bytes,0,2);
	append_le(bytes,pin_offset,2);
	aml_bytes_append_byte(bytes,0);
	append_le(bytes,name_offset,2);
	append_le(bytes,vendor_offset,2);
	append_le(bytes,vendor_length,2);
	append_le(bytes,pin,2);
	aml_bytes_append(bytes,controller,name_size);
	if(vendor_length)aml_bytes_append(bytes,vendor,vendor_length);
}

/* GpioIo carries no polarity; _DSD says which level is asserted. */
void aml_gen_rd_gpio_io(aml_bytes*bytes,uint16_t pin,bool active_low,const char*controller){
	(void)active_low;
	gpio(bytes,AML_RD_GPIO_TYPE_IO,AML_RD_GPIO_IO_UNRESTRICTED,AML_RD_GPIO_PULL_NONE,pin,controller,NULL,0);
}

void aml_gen_rd_gpio_input(aml_bytes*bytes,uint16_t pin,uint8_t pull,const char*controller){
	gpio(bytes,AML_RD_GPIO_TYPE_IO,AML_RD_GPIO_IO_INPUT_ONLY,pull?pull:AML_RD_GPIO_PULL_NONE,pin,controller,NULL,0);
}

/* Drops the '_' padding of each segment, as ASL source would spell it. */
static void unpad_path(char*out,size_t size,const char*source){
	size_t used=0;
	while(*source=='\\'||*source=='^'){
		if(used+1<size)out[used++]=*source;
		source++;
	}
	for(;;){
		size_t start,end;
		for(start=0;source[start]&&source[start]!='.';start++);
		for(end=start;end>1&&source[end-1]=='_';end--);
		if(used+end+1>=size)break;
		memcpy(out+used,source,end);
		used+=end;
		if(source[start]!='.')break;
		out[used++]='.';
		source+=start+1;
	}
	out[used]=0;
}

void aml_gen_rd_gpio_int(
	aml_bytes*bytes,uint16_t pin,uint16_t flags,uint8_t pull,const char*controller,
	const uint8_t*vendor,uint16_t vendor_length
){
	char unpadded[128];
	unpad_path(unpadded,sizeof(unpadded),controller);
	gpio(bytes,AML_RD_GPIO_TYPE_INT,flags,pull,pin,unpadded,vendor,vendor_length);
}

static void serial_header(aml_bytes*bytes,uint8_t type,uint16_t flags,size_t data,const char*controller){
	aml_bytes_append_byte(bytes,AML_RD_SERIAL_BUS);
	append_le(bytes,AML_RD_SERIAL_HEADER+data-3+strlen(controller)+1,2);
	aml_bytes_append_byte(bytes,1);
	aml_bytes_append_byte(bytes,0);
	aml_bytes_append_byte(bytes,type);
	aml_bytes_append_byte(bytes,AML_RD_SERIAL_CONSUMER);
	append_le(bytes,flags,2);
	aml_bytes_append_byte(bytes,1);
	append_le(bytes,data,2);
}

void aml_gen_rd_i2c(aml_bytes*bytes,uint16_t address,uint32_t speed,const char*controller){
	serial_header(bytes,AML_RD_SERIAL_I2C,0,6,controller);
	append_le(bytes,speed,4);
	append_le(bytes,address,2);
	aml_bytes_append(bytes,controller,strlen(controller)+1);
}

void aml_gen_rd_spi(
	aml_bytes*bytes,uint16_t select,uint32_t speed,uint8_t bits,uint8_t phase,uint8_t polarity,const char*controller
){
	serial_header(bytes,AML_RD_SERIAL_SPI,0,9,controller);
	append_le(bytes,speed,4);
	aml_bytes_append_byte(bytes,bits);
	aml_bytes_append_byte(bytes,phase);
	aml_bytes_append_byte(bytes,polarity);
	append_le(bytes,select,2);
	aml_bytes_append(bytes,controller,strlen(controller)+1);
}

void aml_gen_rd_uart(aml_bytes*bytes,uint32_t baud,uint16_t flags,uint8_t lines,uint16_t fifo,const char*controller){
	serial_header(bytes,AML_RD_SERIAL_UART,flags,10,controller);
	append_le(bytes,baud,4);
	append_le(bytes,fifo,2);
	append_le(bytes,fifo,2);
	aml_bytes_append_byte(bytes,0);
	aml_bytes_append_byte(bytes,lines);
	aml_bytes_append(bytes,controller,strlen(controller)+1);
}

void aml_gen_method(aml_bytes*bytes,const char*path,uint8_t arguments,bool serialized,const aml_bytes*body){
	static const uint8_t opcode[]={AML_METHOD};
	if(failed(bytes,body))return;
	if(arguments>AML_MAX_ARGS){
		if(!bytes->error)bytes->error=EINVAL;
		return;
	}
	aml_bytes named;
	aml_bytes_init(&named);
	aml_gen_name_string(&named,path);
	aml_bytes_append_byte(&named,(uint8_t)((arguments&7)|(serialized?8:0)));
	aml_bytes_append_bytes(&named,body);
	wrap(bytes,opcode,sizeof(opcode),&named);
	aml_bytes_free(&named);
}

void aml_gen_arg(aml_bytes*bytes,uint8_t index){
	if(index>=AML_MAX_ARGS){
		if(!bytes->error)bytes->error=EINVAL;
		return;
	}
	aml_bytes_append_byte(bytes,(uint8_t)(AML_ARG0+index));
}

void aml_gen_local(aml_bytes*bytes,uint8_t index){
	if(index>=AML_MAX_LOCALS){
		if(!bytes->error)bytes->error=EINVAL;
		return;
	}
	aml_bytes_append_byte(bytes,(uint8_t)(AML_LOCAL0+index));
}

void aml_gen_name_ref(aml_bytes*bytes,const char*path){
	aml_gen_name_string(bytes,path);
}

void aml_gen_return(aml_bytes*bytes,const aml_bytes*value){
	if(failed(bytes,value))return;
	aml_bytes_append_byte(bytes,AML_RETURN);
	aml_bytes_append_bytes(bytes,value);
}

void aml_gen_if_else(aml_bytes*bytes,const aml_bytes*predicate,const aml_bytes*then,const aml_bytes*otherwise){
	static const uint8_t if_op[]={AML_IF},else_op[]={AML_ELSE};
	if(failed(bytes,predicate)||failed(bytes,then))return;
	aml_bytes body;
	aml_bytes_init(&body);
	aml_bytes_append_bytes(&body,predicate);
	aml_bytes_append_bytes(&body,then);
	wrap(bytes,if_op,sizeof(if_op),&body);
	aml_bytes_free(&body);
	if(otherwise&&otherwise->size)wrap(bytes,else_op,sizeof(else_op),otherwise);
}

static void binary(aml_bytes*bytes,uint8_t opcode,const aml_bytes*left,const aml_bytes*right){
	if(failed(bytes,left)||failed(bytes,right))return;
	aml_bytes_append_byte(bytes,opcode);
	aml_bytes_append_bytes(bytes,left);
	aml_bytes_append_bytes(bytes,right);
}

static void binary_target(aml_bytes*bytes,uint8_t opcode,const aml_bytes*left,const aml_bytes*right,const aml_bytes*target){
	if(failed(bytes,target))return;
	binary(bytes,opcode,left,right);
	aml_bytes_append_bytes(bytes,target);
}

void aml_gen_equal(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right){
	binary(bytes,AML_LEQUAL,left,right);
}

void aml_gen_not_equal(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right){
	aml_bytes_append_byte(bytes,AML_LNOT);
	aml_gen_equal(bytes,left,right);
}

void aml_gen_and(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right,const aml_bytes*target){
	binary_target(bytes,AML_AND,left,right,target);
}

void aml_gen_or(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right,const aml_bytes*target){
	binary_target(bytes,AML_OR,left,right,target);
}

void aml_gen_store(aml_bytes*bytes,const aml_bytes*source,const aml_bytes*target){
	binary(bytes,AML_STORE,source,target);
}

void aml_gen_index(aml_bytes*bytes,const aml_bytes*source,const aml_bytes*index,const aml_bytes*target){
	binary_target(bytes,AML_INDEX,source,index,target);
}

void aml_gen_shift_right(aml_bytes*bytes,const aml_bytes*operand,const aml_bytes*count,const aml_bytes*target){
	binary_target(bytes,AML_SHIFT_RIGHT,operand,count,target);
}

void aml_gen_notify(aml_bytes*bytes,const aml_bytes*object,const aml_bytes*value){
	binary(bytes,AML_NOTIFY,object,value);
}

void aml_gen_to_integer(aml_bytes*bytes,const aml_bytes*source){
	if(failed(bytes,source))return;
	aml_bytes_append_byte(bytes,AML_TO_INTEGER);
	aml_bytes_append_bytes(bytes,source);
	aml_bytes_append_byte(bytes,AML_ZERO);
}

static void unary(aml_bytes*bytes,uint8_t opcode,const aml_bytes*operand){
	if(failed(bytes,operand))return;
	aml_bytes_append_byte(bytes,opcode);
	aml_bytes_append_bytes(bytes,operand);
}

void aml_gen_land(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right){
	binary(bytes,AML_LAND,left,right);
}

void aml_gen_lnot(aml_bytes*bytes,const aml_bytes*operand){
	unary(bytes,AML_LNOT,operand);
}

void aml_gen_greater(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right){
	binary(bytes,AML_LGREATER,left,right);
}

void aml_gen_increment(aml_bytes*bytes,const aml_bytes*target){
	unary(bytes,AML_INCREMENT,target);
}

void aml_gen_object_type(aml_bytes*bytes,const aml_bytes*object){
	unary(bytes,AML_OBJECT_TYPE,object);
}

void aml_gen_size_of(aml_bytes*bytes,const aml_bytes*object){
	unary(bytes,AML_SIZE_OF,object);
}

void aml_gen_deref_of(aml_bytes*bytes,const aml_bytes*reference){
	unary(bytes,AML_DEREF_OF,reference);
}

void aml_gen_byte_at(aml_bytes*bytes,const aml_bytes*source,uint64_t index){
	aml_bytes position,null,element;
	aml_bytes_init(&position);
	aml_bytes_init(&null);
	aml_bytes_init(&element);
	aml_gen_integer(&position,index);
	aml_bytes_append_byte(&null,AML_ZERO);
	aml_gen_index(&element,source,&position,&null);
	aml_gen_deref_of(bytes,&element);
	aml_bytes_free(&element);
	aml_bytes_free(&null);
	aml_bytes_free(&position);
}

void aml_gen_mutex(aml_bytes*bytes,const char*path,uint8_t sync_level){
	if(sync_level>15){
		if(!bytes->error)bytes->error=EINVAL;
		return;
	}
	aml_bytes_append_byte(bytes,AML_EXT);
	aml_bytes_append_byte(bytes,AML_EXT_MUTEX);
	aml_gen_name_string(bytes,path);
	aml_bytes_append_byte(bytes,sync_level);
}

void aml_gen_acquire(aml_bytes*bytes,const char*mutex,uint16_t timeout){
	aml_bytes_append_byte(bytes,AML_EXT);
	aml_bytes_append_byte(bytes,AML_EXT_ACQUIRE);
	aml_gen_name_string(bytes,mutex);
	aml_bytes_append_byte(bytes,(uint8_t)timeout);
	aml_bytes_append_byte(bytes,(uint8_t)(timeout>>8));
}

void aml_gen_release(aml_bytes*bytes,const char*mutex){
	aml_bytes_append_byte(bytes,AML_EXT);
	aml_bytes_append_byte(bytes,AML_EXT_RELEASE);
	aml_gen_name_string(bytes,mutex);
}

static void create_field(aml_bytes*bytes,uint8_t opcode,const aml_bytes*source,uint32_t index,const char*name){
	if(failed(bytes,source))return;
	aml_bytes_append_byte(bytes,opcode);
	aml_bytes_append_bytes(bytes,source);
	aml_gen_integer(bytes,index);
	aml_gen_name_string(bytes,name);
}

void aml_gen_create_dword_field(aml_bytes*bytes,const aml_bytes*source,uint32_t index,const char*name){
	create_field(bytes,AML_CREATE_DWORD_FIELD,source,index,name);
}

void aml_gen_create_byte_field(aml_bytes*bytes,const aml_bytes*source,uint32_t index,const char*name){
	create_field(bytes,AML_CREATE_BYTE_FIELD,source,index,name);
}

void aml_gen_create_field(aml_bytes*bytes,const aml_bytes*source,uint32_t bit,uint32_t bits,const char*name){
	if(failed(bytes,source))return;
	aml_bytes_append_byte(bytes,AML_EXT);
	aml_bytes_append_byte(bytes,AML_EXT_CREATE_FIELD);
	aml_bytes_append_bytes(bytes,source);
	aml_gen_integer(bytes,bit);
	aml_gen_integer(bytes,bits);
	aml_gen_name_string(bytes,name);
}

/* _CRS as a method returning a named template, as ASL compilers emit it. */
void aml_gen_current_resources(aml_bytes*bytes,const aml_bytes*resources){
	aml_bytes body,value;
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_name_resources(&body,AML_CRS_BUFFER,resources);
	aml_gen_name_ref(&value,AML_CRS_BUFFER);
	aml_gen_return(&body,&value);
	aml_gen_method(bytes,"_CRS",0,false,&body);
	aml_bytes_free(&value);
	aml_bytes_free(&body);
}

void aml_gen_dsm(aml_bytes*bytes,const char*uuid,const aml_dsm_function*functions,size_t count){
	static const uint8_t unsupported[]={0x00};
	aml_bytes body,matched,predicate,value,scratch,index,statement;
	aml_bytes_init(&body);
	aml_bytes_init(&matched);
	for(size_t i=0;i<count;i++){
		const aml_dsm_function*function=functions+i;
		aml_bytes_init(&index);
		aml_bytes_init(&scratch);
		aml_gen_arg(&scratch,2);
		aml_gen_to_integer(&index,&scratch);
		aml_bytes_free(&scratch);
		aml_gen_integer(&scratch,function->function);
		aml_bytes_init(&predicate);
		aml_gen_equal(&predicate,&index,&scratch);
		aml_bytes_free(&index);
		aml_bytes_free(&scratch);
		aml_bytes_init(&value);
		switch(function->kind){
			case AML_DSM_RETURN_BUFFER:aml_gen_buffer(&value,function->bytes,function->size);break;
			case AML_DSM_RETURN_METHOD:aml_gen_name_ref(&value,function->method);break;
			case AML_DSM_RETURN_PACKAGE:
				for(size_t j=0;j<function->integer_count;j++)aml_gen_integer(&scratch,function->integers[j]);
				aml_gen_package(&value,function->integer_count,&scratch);
				aml_bytes_free(&scratch);
				break;
			default:aml_gen_integer(&value,function->value);break;
		}
		aml_bytes_init(&statement);
		aml_gen_return(&statement,&value);
		aml_bytes_free(&value);
		aml_gen_if_else(&matched,&predicate,&statement,NULL);
		aml_bytes_free(&predicate);
		aml_bytes_free(&statement);
	}
	aml_bytes_init(&predicate);
	aml_bytes_init(&index);
	aml_bytes_init(&scratch);
	aml_gen_arg(&index,0);
	aml_gen_uuid(&scratch,uuid);
	aml_gen_equal(&predicate,&index,&scratch);
	aml_bytes_free(&index);
	aml_bytes_free(&scratch);
	aml_gen_if_else(&body,&predicate,&matched,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&matched);
	aml_bytes_init(&value);
	aml_gen_buffer(&value,unsupported,sizeof(unsupported));
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(bytes,"_DSM",4,true,&body);
	aml_bytes_free(&body);
}

static void or_into_name(aml_bytes*bytes,const char*name,uint64_t bits){
	aml_bytes left,right,target;
	aml_bytes_init(&left);
	aml_bytes_init(&right);
	aml_bytes_init(&target);
	aml_gen_name_ref(&left,name);
	aml_gen_integer(&right,bits);
	aml_gen_name_ref(&target,name);
	aml_gen_or(bytes,&left,&right,&target);
	aml_bytes_free(&left);
	aml_bytes_free(&right);
	aml_bytes_free(&target);
}

static void arg_vs(aml_bytes*predicate,uint8_t arg,const aml_bytes*right,bool equal){
	aml_bytes left;
	aml_bytes_init(&left);
	aml_gen_arg(&left,arg);
	if(equal)aml_gen_equal(predicate,&left,right);
	else aml_gen_not_equal(predicate,&left,right);
	aml_bytes_free(&left);
}

void aml_gen_osc(aml_bytes*bytes,const char*uuid,uint64_t revision,size_t control,uint32_t grant){
	aml_bytes body,matched,predicate,statement,left,right,target;
	aml_bytes_init(&body);
	aml_bytes_init(&matched);
	aml_bytes_init(&left);
	aml_gen_arg(&left,3);
	aml_gen_create_dword_field(&body,&left,0,AML_OSC_STATUS);
	aml_gen_create_dword_field(&matched,&left,(uint32_t)(control*4),AML_OSC_CONTROL);
	aml_bytes_free(&left);
	aml_bytes_init(&target);
	aml_gen_name_ref(&left,AML_OSC_CONTROL);
	aml_gen_local(&target,0);
	aml_gen_store(&matched,&left,&target);
	aml_bytes_free(&left);
	aml_bytes_free(&target);
	aml_bytes_init(&right);
	aml_gen_name_ref(&left,AML_OSC_CONTROL);
	aml_gen_integer(&right,grant);
	aml_gen_name_ref(&target,AML_OSC_CONTROL);
	aml_gen_and(&matched,&left,&right,&target);
	aml_bytes_free(&left);
	aml_bytes_free(&right);
	aml_bytes_free(&target);
	aml_bytes_init(&predicate);
	aml_gen_integer(&right,revision);
	arg_vs(&predicate,1,&right,false);
	aml_bytes_free(&right);
	aml_bytes_init(&statement);
	or_into_name(&statement,AML_OSC_STATUS,AML_OSC_UNRECOGNISED_REVISION);
	aml_gen_if_else(&matched,&predicate,&statement,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&statement);
	aml_gen_local(&left,0);
	aml_gen_name_ref(&right,AML_OSC_CONTROL);
	aml_gen_not_equal(&predicate,&left,&right);
	aml_bytes_free(&left);
	aml_bytes_free(&right);
	or_into_name(&statement,AML_OSC_STATUS,AML_OSC_CAPABILITIES_MASKED);
	aml_gen_if_else(&matched,&predicate,&statement,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&statement);
	aml_gen_arg(&left,3);
	aml_gen_return(&matched,&left);
	aml_bytes_free(&left);
	aml_gen_uuid(&right,uuid);
	arg_vs(&predicate,0,&right,true);
	aml_bytes_free(&right);
	aml_gen_if_else(&body,&predicate,&matched,NULL);
	aml_bytes_free(&predicate);
	aml_bytes_free(&matched);
	or_into_name(&body,AML_OSC_STATUS,AML_OSC_UNRECOGNISED_UUID);
	aml_gen_arg(&left,3);
	aml_gen_return(&body,&left);
	aml_bytes_free(&left);
	aml_gen_method(bytes,"_OSC",4,true,&body);
	aml_bytes_free(&body);
}

void aml_gen_operation_region(aml_bytes*bytes,const char*name,uint8_t space,uint64_t offset,uint64_t length){
	aml_bytes_append_byte(bytes,AML_EXT);
	aml_bytes_append_byte(bytes,AML_EXT_REGION);
	aml_gen_name_string(bytes,name);
	aml_bytes_append_byte(bytes,space);
	aml_gen_integer(bytes,offset);
	aml_gen_integer(bytes,length);
}

static void field(aml_bytes*bytes,const aml_bytes*list){
	static const uint8_t opcode[]={AML_EXT,AML_EXT_FIELD};
	wrap(bytes,opcode,sizeof(opcode),list);
}

/* DWord fields at byte offsets; gaps become reserved field units. */
void aml_gen_field(aml_bytes*bytes,const char*region,const aml_field_entry*entries,size_t count){
	aml_bytes list;
	uint32_t position=0;
	aml_bytes_init(&list);
	aml_gen_name_string(&list,region);
	aml_bytes_append_byte(&list,AML_FIELD_DWORD_PRESERVE);
	for(size_t i=0;i<count;i++){
		uint32_t at=entries[i].byte_offset*8;
		if(at<position){
			if(!list.error)list.error=EINVAL;
			break;
		}
		if(at!=position){
			aml_bytes_append_byte(&list,AML_FIELD_RESERVED);
			aml_gen_field_length(&list,at-position);
		}
		aml_gen_name_string(&list,entries[i].name);
		aml_gen_field_length(&list,AML_FIELD_ENTRY_BITS);
		position=at+AML_FIELD_ENTRY_BITS;
	}
	field(bytes,&list);
	aml_bytes_free(&list);
}

void aml_gen_field_units(aml_bytes*bytes,const char*region,uint8_t flags,const aml_field_unit*units,size_t count){
	aml_bytes list;
	aml_bytes_init(&list);
	aml_gen_name_string(&list,region);
	aml_bytes_append_byte(&list,flags);
	for(size_t i=0;i<count;i++){
		aml_gen_name_string(&list,units[i].name);
		aml_gen_field_length(&list,units[i].bits);
	}
	field(bytes,&list);
	aml_bytes_free(&list);
}

void aml_gen_connection_field(
	aml_bytes*bytes,const char*region,uint8_t flags,const aml_bytes*connection,
	uint8_t access_type,uint8_t access_attrib,uint8_t access_length,const char*name,size_t bits
){
	if(failed(bytes,connection))return;
	aml_bytes list;
	aml_bytes_init(&list);
	aml_gen_name_string(&list,region);
	aml_bytes_append_byte(&list,flags);
	aml_bytes_append_byte(&list,AML_FIELD_CONNECTION);
	aml_gen_buffer(&list,connection->data,connection->size);
	if(access_type!=AML_FIELD_ACCESS_NONE){
		aml_bytes_append_byte(&list,AML_FIELD_EXT_ACCESS);
		aml_bytes_append_byte(&list,access_type);
		aml_bytes_append_byte(&list,access_attrib);
		aml_bytes_append_byte(&list,access_length);
	}
	aml_gen_name_string(&list,name);
	aml_gen_field_length(&list,bits);
	field(bytes,&list);
	aml_bytes_free(&list);
}

void aml_gen_sleep(aml_bytes*bytes,uint64_t milliseconds){
	aml_bytes_append_byte(bytes,AML_EXT);
	aml_bytes_append_byte(bytes,AML_EXT_SLEEP);
	aml_gen_integer(bytes,milliseconds);
}
