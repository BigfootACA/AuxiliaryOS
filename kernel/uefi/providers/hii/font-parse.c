/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-private.h"
#include"font-variable-private.h"

static bool charge(efi_hii_fonts*fonts,size_t bytes){
	if(bytes>EFI_HII_FONT_METADATA_LIMIT-fonts->metadata)return false;
	fonts->metadata+=bytes;
	return true;
}

void efi_hii_fonts_free(efi_hii_fonts*fonts){
	if(!fonts)return;
	while(fonts->packages){
		container_val(font,list_first(fonts->packages),efi_hii_font_package,node);
		list_obj_strip(&fonts->packages,&font->node);
		free(font->name);
		free(font->glyphs);
		free(font);
	}
	memzero(fonts,sizeof(*fonts));
}

const efi_hii_glyph*efi_hii_font_glyph_find(const efi_hii_font_package*font,uint16_t code){
	size_t first=0,last=font->count;
	while(first<last){
		size_t middle=first+(last-first)/2;
		if(font->glyphs[middle].code<code)first=middle+1;
		else last=middle;
	}
	if(first<font->count&&font->glyphs[first].code==code)return font->glyphs+first;
	return NULL;
}

static efi_status reserve(efi_hii_font_package*font,size_t count){
	if(count>UINT16_MAX+1U)return EFI_INVALID_PARAMETER;
	if(count<=font->capacity)return EFI_SUCCESS;
	size_t capacity=MIN(UINT16_MAX+1U,MAX(count,MAX(font->capacity*2,16)));
	size_t extra=(capacity-font->capacity)*sizeof(*font->glyphs);
	if(!charge(font->owner,extra))return EFI_OUT_OF_RESOURCES;
	efi_hii_glyph*glyphs=realloc(font->glyphs,capacity*sizeof(*glyphs));
	if(!glyphs)return EFI_OUT_OF_RESOURCES;
	font->glyphs=glyphs;
	font->capacity=capacity;
	return EFI_SUCCESS;
}

static bool cell_valid(const efi_hii_glyph_info*cell){
	return (size_t)cell->width*cell->height<=EFI_HII_GLYPH_PIXEL_LIMIT;
}

static efi_status glyph_block(efi_hii_font_package*font,const uint8_t*bytes,size_t size,efi_hii_glyph_info defaults,unsigned*code,size_t*used){
	uint8_t type=bytes[0],bits=1;
	efi_hii_glyph_info cell=defaults;
	size_t at=1;
	bool explicit=type==EFI_HII_GIBT_GLYPH||type==EFI_HII_GIBT_GLYPHS||type==EFI_HII_GIBT_GLYPH_VARIABILITY;
	bool multiple=type==EFI_HII_GIBT_GLYPHS||type==EFI_HII_GIBT_GLYPHS_DEFAULT;
	if(explicit){
		if(sizeof(cell)>size-at)return EFI_INVALID_PARAMETER;
		memcpy(&cell,bytes+at,sizeof(cell));
		at+=sizeof(cell);
	}
	if(!cell_valid(&cell))return EFI_OUT_OF_RESOURCES;
	uint16_t count=1;
	if(multiple){
		if(sizeof(count)>size-at)return EFI_INVALID_PARAMETER;
		memcpy(&count,bytes+at,sizeof(count));
		at+=sizeof(count);
	}
	if(type==EFI_HII_GIBT_GLYPH_VARIABILITY){
		if(at==size)return EFI_INVALID_PARAMETER;
		bits=bytes[at++];
	}
	if(!count||*code>UINT16_MAX||count>UINT16_MAX-*code+1)return EFI_INVALID_PARAMETER;
	size_t stride=((size_t)cell.width*bits+7)/8,length=stride*cell.height;
	if(type==EFI_HII_GIBT_GLYPH_VARIABILITY){
		efi_status status=efi_hii_variable_payload_size(&cell,bits,&length);
		if(status!=EFI_SUCCESS)return status;
	}
	if(length&&(size_t)count>(size-at)/length)return EFI_INVALID_PARAMETER;
	efi_status status=reserve(font,font->count+count);
	if(status!=EFI_SUCCESS)return status;
	for(unsigned i=0;i<count;i++){
		font->glyphs[font->count++]=(efi_hii_glyph){
			.code=(*code)++,
			.cell=cell,
			.bitmap=bytes+at+i*length,
			.size=length,
			.stride=stride,
			.encoding=type==EFI_HII_GIBT_GLYPH_VARIABILITY?EFI_HII_GLYPH_VARIABLE:EFI_HII_GLYPH_BIT_ROWS,
			.bits=bits,
		};
	}
	*used=at+count*length;
	return EFI_SUCCESS;
}

static efi_status extension(const uint8_t*bytes,size_t size,size_t*used){
	size_t header;
	if(bytes[0]==EFI_HII_GIBT_EXT1){
		header=sizeof(efi_hii_gibt_ext1_block);
		if(size<header)return EFI_INVALID_PARAMETER;
		*used=bytes[2];
	}else if(bytes[0]==EFI_HII_GIBT_EXT2){
		header=sizeof(efi_hii_gibt_ext2_block);
		if(size<header)return EFI_INVALID_PARAMETER;
		uint16_t length;
		memcpy(&length,bytes+2,sizeof(length));
		*used=length;
	}else{
		header=sizeof(efi_hii_gibt_ext4_block);
		if(size<header)return EFI_INVALID_PARAMETER;
		uint32_t length;
		memcpy(&length,bytes+2,sizeof(length));
		*used=length;
	}
	return *used>=header&&*used<=size?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

static efi_status name_copy(efi_hii_font_package*font,const uint8_t*bytes,size_t size){
	char16 name[EFI_HII_FONT_NAME_UNIT_LIMIT];
	size_t units=0;
	while(units<ARRAY_SIZE(name)&&sizeof(char16)<=size-units*sizeof(char16)){
		memcpy(name+units,bytes+units*sizeof(char16),sizeof(char16));
		if(!name[units++]){
			if(!charge(font->owner,units*sizeof(char16)))return EFI_OUT_OF_RESOURCES;
			font->name=malloc(units*sizeof(char16));
			if(!font->name)return EFI_OUT_OF_RESOURCES;
			memcpy(font->name,name,units*sizeof(char16));
			return EFI_SUCCESS;
		}
	}
	return EFI_INVALID_PARAMETER;
}

static efi_status font_parse(efi_hii_font_package*font){
	efi_hii_font_package_hdr header;
	if(font->size<sizeof(header)+sizeof(char16))return EFI_INVALID_PARAMETER;
	memcpy(&header,font->bytes,sizeof(header));
	if(header.hdr_size<sizeof(header)+sizeof(char16)||header.hdr_size>font->size||
		header.glyph_block_offset<header.hdr_size||header.glyph_block_offset>=font->size)return EFI_INVALID_PARAMETER;
	if(!cell_valid(&header.cell))return EFI_OUT_OF_RESOURCES;
	font->cell=header.cell;
	font->style=header.font_style;
	efi_status status=name_copy(font,font->bytes+sizeof(header),header.hdr_size-sizeof(header));
	if(status!=EFI_SUCCESS)return status;
	efi_hii_glyph_info defaults=header.cell;
	size_t at=header.glyph_block_offset;
	unsigned code=1;
	while(at<font->size){
		const uint8_t*bytes=font->bytes+at;
		size_t used=0,size=font->size-at;
		switch(bytes[0]){
			case EFI_HII_GIBT_END:return at+1==font->size?EFI_SUCCESS:EFI_INVALID_PARAMETER;
			case EFI_HII_GIBT_DEFAULTS:
				used=sizeof(efi_hii_gibt_defaults_block);
				if(used>size)return EFI_INVALID_PARAMETER;
				memcpy(&defaults,bytes+1,sizeof(defaults));
				if(!cell_valid(&defaults))return EFI_OUT_OF_RESOURCES;
				break;
			case EFI_HII_GIBT_SKIP1:case EFI_HII_GIBT_SKIP2:{
				uint16_t count;
				used=bytes[0]==EFI_HII_GIBT_SKIP1?sizeof(efi_hii_gibt_skip1_block):sizeof(efi_hii_gibt_skip2_block);
				if(used>size)return EFI_INVALID_PARAMETER;
				if(bytes[0]==EFI_HII_GIBT_SKIP1)count=bytes[1];
				else memcpy(&count,bytes+1,sizeof(count));
				if(!count||count>UINT16_MAX+1U-code)return EFI_INVALID_PARAMETER;
				code+=count;
				break;
			}
			case EFI_HII_GIBT_DUPLICATE:{
				uint16_t original;
				used=sizeof(efi_hii_gibt_duplicate_block);
				if(used>size||code>UINT16_MAX)return EFI_INVALID_PARAMETER;
				memcpy(&original,bytes+1,sizeof(original));
				const efi_hii_glyph*target=efi_hii_font_glyph_find(font,original);
				if(!original||original>=code||!target)return EFI_INVALID_PARAMETER;
				efi_hii_glyph glyph=*target;
				if((status=reserve(font,font->count+1))!=EFI_SUCCESS)return status;
				glyph.code=code++;
				font->glyphs[font->count++]=glyph;
				break;
			}
			case EFI_HII_GIBT_EXT1:case EFI_HII_GIBT_EXT2:case EFI_HII_GIBT_EXT4:
				if((status=extension(bytes,size,&used))!=EFI_SUCCESS)return status;
				break;
			case EFI_HII_GIBT_GLYPH:case EFI_HII_GIBT_GLYPHS:
			case EFI_HII_GIBT_GLYPH_DEFAULT:case EFI_HII_GIBT_GLYPHS_DEFAULT:case EFI_HII_GIBT_GLYPH_VARIABILITY:
				if((status=glyph_block(font,bytes,size,defaults,&code,&used))!=EFI_SUCCESS)return status;
				break;
			default:return EFI_INVALID_PARAMETER;
		}
		at+=used;
	}
	return EFI_INVALID_PARAMETER;
}

static void glyph_sift(efi_hii_glyph*glyphs,size_t root,size_t count){
	while(root<count/2){
		size_t child=root*2+1;
		if(child+1<count&&glyphs[child+1].code>glyphs[child].code)child++;
		if(glyphs[root].code>=glyphs[child].code)break;
		efi_hii_glyph temporary=glyphs[root];
		glyphs[root]=glyphs[child];
		glyphs[child]=temporary;
		root=child;
	}
}

static void glyph_sort(efi_hii_font_package*font){
	for(size_t first=font->count/2;first;first--)glyph_sift(font->glyphs,first-1,font->count);
	for(size_t count=font->count;count>1;count--){
		efi_hii_glyph temporary=font->glyphs[0];
		font->glyphs[0]=font->glyphs[count-1];
		font->glyphs[count-1]=temporary;
		glyph_sift(font->glyphs,0,count-1);
	}
}

static efi_status simple_parse(efi_hii_font_package*font){
	efi_hii_simple_font_package_hdr header;
	if(font->size<sizeof(header))return EFI_INVALID_PARAMETER;
	memcpy(&header,font->bytes,sizeof(header));
	size_t length=sizeof(header)+(size_t)header.narrow_glyphs_cnt*sizeof(efi_narrow_glyph)+(size_t)header.wide_glyphs_cnt*sizeof(efi_wide_glyph);
	if(length!=font->size)return EFI_INVALID_PARAMETER;
	font->simple=true;
	font->cell=(efi_hii_glyph_info){EFI_GLYPH_WIDTH,EFI_GLYPH_HEIGHT,0,0,EFI_GLYPH_WIDTH};
	efi_status status=reserve(font,(size_t)header.narrow_glyphs_cnt+header.wide_glyphs_cnt);
	if(status!=EFI_SUCCESS)return status;
	status=name_copy(font,(const uint8_t*)L"sysdefault",sizeof(L"sysdefault"));
	if(status!=EFI_SUCCESS)return status;
	size_t at=sizeof(header);
	for(size_t i=0;i<(size_t)header.narrow_glyphs_cnt+header.wide_glyphs_cnt;i++){
		bool wide=i>=header.narrow_glyphs_cnt;
		efi_narrow_glyph narrow;
		memcpy(&narrow,font->bytes+at,sizeof(narrow));
		if(narrow.attrs&~(EFI_GLYPH_WIDE|EFI_GLYPH_NON_SPACING))return EFI_INVALID_PARAMETER;
		font->glyphs[font->count++]=(efi_hii_glyph){
			.code=narrow.weight,
			.cell={wide?EFI_GLYPH_WIDTH*2:EFI_GLYPH_WIDTH,EFI_GLYPH_HEIGHT,0,0,narrow.attrs&EFI_GLYPH_NON_SPACING?0:wide?16:8},
			.bitmap=font->bytes+at+offsetof(efi_narrow_glyph,glyph_col1),
			.size=EFI_GLYPH_HEIGHT*(wide?2:1),
			.stride=wide?2:1,
			.encoding=wide?EFI_HII_GLYPH_WIDE_COLUMNS:EFI_HII_GLYPH_BIT_ROWS,
			.bits=1,
			.attributes=narrow.attrs,
		};
		at+=wide?sizeof(efi_wide_glyph):sizeof(efi_narrow_glyph);
	}
	if(font->count>1)glyph_sort(font);
	for(size_t i=1;i<font->count;i++)if(font->glyphs[i-1].code==font->glyphs[i].code)return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

efi_status efi_hii_fonts_parse(const uint8_t*bytes,size_t size,efi_hii_fonts*fonts){
	if(!bytes||!fonts)return EFI_INVALID_PARAMETER;
	memzero(fonts,sizeof(*fonts));
	size_t checked=0;
	if(!efi_hii_package_list_valid(bytes,size,&checked)||checked!=size)return EFI_INVALID_PARAMETER;
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		uint8_t type=efi_hii_package_type(bytes+at);
		if(type!=EFI_HII_PACKAGE_FONTS&&type!=EFI_HII_PACKAGE_SIMPLE_FONTS)continue;
		if(!charge(fonts,sizeof(efi_hii_font_package)))return EFI_OUT_OF_RESOURCES;
		efi_hii_font_package*font=zalloc(sizeof(*font));
		if(!font)return EFI_OUT_OF_RESOURCES;
		font->owner=fonts;
		font->bytes=bytes+at;
		font->size=efi_hii_package_size(bytes+at);
		list_obj_add(&fonts->packages,&font->node);
		efi_status status=type==EFI_HII_PACKAGE_FONTS?font_parse(font):simple_parse(font);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

bool efi_hii_fonts_have(const efi_hii_fonts*fonts,const efi_font_info*information){
	for(list*l=list_first(fonts->packages);l;l=list_next(l)){
		container_val(font,l,efi_hii_font_package,node);
		if(font->style==information->style&&font->cell.height==information->size&&!wcscmp(font->name,information->name))return true;
	}
	return false;
}
