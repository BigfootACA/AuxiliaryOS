/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * BGRT: the boot logo for the next OS to keep on screen while it starts. It
 * is the kernel's own boot logo, drawn from the same SVG, black around it,
 * on the square the kernel's boot screen put it in on the same screen.
 */

#define TAG "acpi-tables"
#include"generate-private.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/video/bootlogo.h>

#define ACPI_BGRT_VERSION 1U
#define ACPI_BGRT_IMAGE_BITMAP 0U
#define ACPI_BMP_HEADER 54U

typedef struct __attribute__((packed)) acpi_bgrt_payload{
	uint16_t version;
	uint8_t status;
	uint8_t image_type;
	uint64_t image;
	uint32_t x;
	uint32_t y;
}acpi_bgrt_payload;

static void put16(uint8_t*at,uint16_t value){
	at[0]=(uint8_t)value,at[1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*at,uint32_t value){
	put16(at,(uint16_t)value),put16(at+2,(uint16_t)(value>>16));
}

/* A bottom-up 24-bit BMP of the logo, side x side, rows padded to four bytes. */
static uint8_t*bgrt_bitmap(uint32_t side,size_t*size){
	size_t row=((size_t)side*3U+3U)&~(size_t)3U,pixels=row*side;
	uint32_t*logo=malloc((size_t)side*side*sizeof(*logo));
	uint8_t*bitmap=zalloc(ACPI_BMP_HEADER+pixels);
	int r;
	if(!logo||!bitmap){
		free(logo),free(bitmap);
		return NULL;
	}
	if((r=bootlogo_render(logo,side,side,BOOTLOGO_BACKGROUND))!=0){
		free(logo),free(bitmap);
		errno=r;
		return NULL;
	}
	bitmap[0]='B',bitmap[1]='M';
	put32(bitmap+2,(uint32_t)(ACPI_BMP_HEADER+pixels));
	put32(bitmap+10,ACPI_BMP_HEADER);
	put32(bitmap+14,40U);
	put32(bitmap+18,side);
	put32(bitmap+22,side);
	put16(bitmap+26,1U);
	put16(bitmap+28,24U);
	put32(bitmap+34,(uint32_t)pixels);
	for(uint32_t y=0;y<side;y++){
		const uint32_t*source=logo+(size_t)(side-1U-y)*side;
		uint8_t*line=bitmap+ACPI_BMP_HEADER+(size_t)y*row;
		for(uint32_t x=0;x<side;x++){
			line[x*3U]=(uint8_t)source[x];
			line[x*3U+1U]=(uint8_t)(source[x]>>8);
			line[x*3U+2U]=(uint8_t)(source[x]>>16);
		}
	}
	free(logo);
	*size=ACPI_BMP_HEADER+pixels;
	return bitmap;
}

int acpi_arm_add_bgrt(acpi_arm_generation*generation){
	acpi_bgrt_payload payload={.version=ACPI_BGRT_VERSION,.image_type=ACPI_BGRT_IMAGE_BITMAP};
	acpi_table_token table,image;
	uint32_t width,height,x,y,side;
	uint8_t*bitmap;
	size_t size=0;
	int error;
	if(generation->objects->context.view!=ACPI_RESOURCE_VIEW_PHYSICAL)return 0;
	/* No screen showed the logo: the next OS draws its own. */
	if(!bootlogo_screen_size(&width,&height))return 0;
	side=bootlogo_geometry(width,height,&x,&y);
	if(!(bitmap=bgrt_bitmap(side,&size))){
		log_warn("cannot draw the BGRT logo: %s",strerr);
		return 0;
	}
	payload.x=x,payload.y=y;
	/* The status stays 0: by the time the next OS reads it, the logo is no longer what the screen shows. */
	error=acpi_set_add_asset(generation->tables,bitmap,size,&image);
	free(bitmap);
	if(!error)error=acpi_set_add_table(generation->tables,"BGRT",1,&payload,sizeof(payload),&table);
	if(!error)error=acpi_set_link(generation->tables,table,ACPI_TABLE_LINK_BGRT_IMAGE,image);
	return error;
}
