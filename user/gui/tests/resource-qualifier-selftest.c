/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/resource-qualifier.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>

static unsigned checks,failures;

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool selected(
	const gui_resource_validated_catalog*catalog,
	const gui_resource_config*config,
	gui_resource_kind kind,const char*key,const char*expected
){
	gui_resource_view view;
	if(gui_resource_resolve(catalog,config,kind,key,&view)<0)return false;
	return view.length==strlen(expected)&&!memcmp(view.data,expected,view.length);
}

static const char layout_base[]="layout-base";
static const char layout_wide[]="layout-wide";
static const char layout_wide_night[]="layout-wide-night";
static const char layout_expanded[]="layout-expanded";
static const char layout_expanded_night[]="layout-expanded-night";
static const char layout_zh[]="layout-zh";
static const char layout_zh_wide_night[]="layout-zh-wide-night";
static const char layout_zh_hans[]="layout-zh-hans";
static const char title_base[]="title-base";
static const char title_zh[]="title-zh";
static const char title_de[]="title-de";

static const gui_resource_blob blobs[]={
	{layout_base,sizeof(layout_base)-1U},
	{layout_wide,sizeof(layout_wide)-1U},
	{layout_wide_night,sizeof(layout_wide_night)-1U},
	{layout_expanded,sizeof(layout_expanded)-1U},
	{layout_expanded_night,sizeof(layout_expanded_night)-1U},
	{layout_zh,sizeof(layout_zh)-1U},
	{layout_zh_wide_night,sizeof(layout_zh_wide_night)-1U},
	{layout_zh_hans,sizeof(layout_zh_hans)-1U},
	{title_base,sizeof(title_base)-1U},
	{title_zh,sizeof(title_zh)-1U},
	{title_de,sizeof(title_de)-1U},
};

static const gui_resource_entry entries[]={
	{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
	{GUI_RESOURCE_LAYOUT,"main",NULL,600,0,false,1},
	{GUI_RESOURCE_LAYOUT,"main",NULL,600,GUI_RESOURCE_APPEARANCE_DARK,true,2},
	{GUI_RESOURCE_LAYOUT,"main",NULL,840,0,false,3},
	{GUI_RESOURCE_LAYOUT,"main",NULL,840,GUI_RESOURCE_APPEARANCE_DARK,true,4},
	{GUI_RESOURCE_LAYOUT,"main","zh",0,0,false,5},
	{GUI_RESOURCE_LAYOUT,"main","zh",600,GUI_RESOURCE_APPEARANCE_DARK,true,6},
	{GUI_RESOURCE_LAYOUT,"main","zh-Hans",0,0,false,7},
	{GUI_RESOURCE_TEXT,"title",NULL,0,0,false,8},
	{GUI_RESOURCE_TEXT,"title","zh",0,0,false,9},
	{GUI_RESOURCE_TEXT,"title","de",0,0,false,10},
};

static const gui_resource_catalog catalog={
	.entries=entries,.entry_count=sizeof(entries)/sizeof(entries[0]),
	.blobs=blobs,.blob_count=sizeof(blobs)/sizeof(blobs[0]),
};

static gui_resource_config config(
	const char*const*locales,size_t locale_count,uint64_t width_dp,
	bool width_known,gui_resource_appearance appearance,bool appearance_known
){
	return (gui_resource_config){
		.locales=locales,.locale_count=locale_count,.width_dp=width_dp,
		.width_known=width_known,.appearance=appearance,
		.appearance_known=appearance_known,
	};
}

static void test_selection(void){
	const char*en[]={"en"};
	const char*zh_tw[]={"zh-TW"};
	const char*zh_hant_tw[]={"zh-Hant-TW"};
	const char*zh_hans[]={"zh-Hans"};
	const char*duplicate_zh_tw[]={"zh-TW","ZH-tw"};
	const char*second[]={"xx","de"};
	gui_resource_validated_catalog validated={0};
	gui_resource_config current;
	check(gui_resource_catalog_validate(&catalog,&validated)==0,
		"the valid resource catalog validates");
	current=config(en,1,599,true,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-base"),
		"a width below 600dp uses the default layout");
	current.width_dp=600;
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-wide-night"),
		"600dp and dark select the matching wide layout");
	current.width_dp=839;
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-wide-night"),
		"839dp stays in the medium width variant");
	current.width_dp=840;
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-expanded-night"),
		"840dp selects the expanded dark layout");
	current.width_dp=841;
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-expanded-night"),
		"a width above 840dp stays in the expanded layout");
	current.appearance=GUI_RESOURCE_APPEARANCE_LIGHT;
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-expanded"),
		"a light appearance selects the unqualified expanded layout");
	current=config(zh_tw,1,600,true,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-zh-wide-night"),
		"a regional locale falls back through its language parent");
	check(selected(&validated,&current,GUI_RESOURCE_TEXT,"title","title-zh"),
		"each resource key resolves independently");
	current=config(zh_hant_tw,1,840,true,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-zh-wide-night"),
		"locale rank wins before width when a more specific locale width is absent");
	current=config(zh_hans,1,600,true,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-zh-hans"),
		"an exact script does not get confused with another script");
	current=config(zh_hant_tw,1,600,true,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-zh-wide-night"),
		"zh-Hant-TW does not select zh-Hans");
	current=config(duplicate_zh_tw,2,600,true,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-zh-wide-night"),
		"duplicate locale preferences are deduplicated in order");
	current=config(second,2,0,false,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_TEXT,"title","title-de"),
		"the second locale preference is used after the first misses");
	current=config(en,1,600,false,GUI_RESOURCE_APPEARANCE_DARK,true);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-base"),
		"unknown width only admits unqualified widths");
	current=config(en,1,600,true,GUI_RESOURCE_APPEARANCE_DARK,false);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-wide"),
		"unknown appearance only admits unqualified appearances");
	{
		static const gui_resource_entry no_combo[]={
			{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
			{GUI_RESOURCE_LAYOUT,"main",NULL,600,0,false,1},
			{GUI_RESOURCE_LAYOUT,"main",NULL,600,GUI_RESOURCE_APPEARANCE_DARK,true,2},
			{GUI_RESOURCE_LAYOUT,"main","zh",0,0,false,5},
		};
		gui_resource_catalog reduced={
			.entries=no_combo,.entry_count=4,.blobs=blobs,.blob_count=
				sizeof(blobs)/sizeof(blobs[0]),
		};
		gui_resource_validated_catalog reduced_validated={0};
		current=config(zh_tw,1,600,true,GUI_RESOURCE_APPEARANCE_DARK,true);
		check(gui_resource_catalog_validate(&reduced,&reduced_validated)==0,
			"the reduced resource catalog validates");
		check(selected(&reduced_validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-zh"),
			"a missing locale combination does not borrow another locale variant");
	}
	{
		gui_resource_entry reordered[sizeof(entries)/sizeof(entries[0])];
		gui_resource_catalog shuffled=catalog;
		gui_resource_validated_catalog shuffled_validated={0};
		for(size_t i=0;i<catalog.entry_count;i++)reordered[i]=entries[catalog.entry_count-1U-i];
		shuffled.entries=reordered;
		current=config(en,1,840,true,GUI_RESOURCE_APPEARANCE_DARK,true);
		check(gui_resource_catalog_validate(&shuffled,&shuffled_validated)==0,
			"the reordered resource catalog validates");
		check(selected(&shuffled_validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-expanded-night"),
			"directory order does not change the selected resource");
	}
}

static void test_errors(void){
	static const char one[]="one";
	static const gui_resource_blob one_blob[]={{one,sizeof(one)-1U}};
	static const gui_resource_entry duplicate[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
		{GUI_RESOURCE_LAYOUT,"main","zh-Hant",0,0,false,0},
		{GUI_RESOURCE_LAYOUT,"main","zh-hant",0,0,false,0},
	};
	static const gui_resource_entry missing_default[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,600,0,false,0},
	};
	static const gui_resource_entry invalid_key[]={
		{GUI_RESOURCE_LAYOUT,"Bad",NULL,0,0,false,0},
	};
	static const gui_resource_entry invalid_locale[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
		{GUI_RESOURCE_LAYOUT,"main","zh_CN",0,0,false,0},
	};
	static const gui_resource_entry invalid_locale_region_tail[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
		{GUI_RESOURCE_LAYOUT,"main","en-US-CA",0,0,false,0},
	};
	static const gui_resource_entry invalid_locale_numeric_tail[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
		{GUI_RESOURCE_LAYOUT,"main","en-419-123",0,0,false,0},
	};
	static const gui_resource_entry invalid_kind[]={
		{(gui_resource_kind)-1,"main",NULL,0,0,false,0},
	};
	static const gui_resource_entry invalid_appearance[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,0,(gui_resource_appearance)-1,false,0},
	};
	static const unsigned char bad_utf8[]={0xc3,0x28};
	static const unsigned char embedded_nul[]={'a',0,'b'};
	static const gui_resource_blob bad_blob[]={{bad_utf8,sizeof(bad_utf8)}};
	static const gui_resource_blob nul_blob[]={{embedded_nul,sizeof(embedded_nul)}};
	static unsigned char large_xml[GUI_RESOURCE_XML_MAX+1U];
	static unsigned char large_text[GUI_RESOURCE_TEXT_MAX+1U];
	static const gui_resource_entry default_entry[]={
		{GUI_RESOURCE_LAYOUT,"main",NULL,0,0,false,0},
	};
	gui_resource_validated_catalog validated={0};
	gui_resource_catalog bad={.entries=duplicate,.entry_count=3,.blobs=one_blob,.blob_count=1};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EEXIST,
		"normalized duplicate qualifiers are rejected");
	bad=(gui_resource_catalog){
		.entries=missing_default,.entry_count=1,.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"a resource key without an unqualified default is rejected");
	bad=(gui_resource_catalog){
		.entries=invalid_key,.entry_count=1,.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"resource keys reject uppercase names");
	bad=(gui_resource_catalog){
		.entries=invalid_locale,.entry_count=2,.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"resource locales reject underscore forms");
	bad=(gui_resource_catalog){
		.entries=invalid_locale_region_tail,.entry_count=2,
		.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"resource locales reject a region followed by another region");
	bad=(gui_resource_catalog){
		.entries=invalid_locale_numeric_tail,.entry_count=2,
		.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"resource locales reject a numeric region followed by another region");
	bad=(gui_resource_catalog){
		.entries=invalid_kind,.entry_count=1,.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"resource catalogs reject negative kinds");
	bad=(gui_resource_catalog){
		.entries=invalid_appearance,.entry_count=1,.blobs=one_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"resource catalogs reject negative appearances");
	bad=(gui_resource_catalog){
		.entries=default_entry,.entry_count=1,.blobs=bad_blob,.blob_count=1,
	};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"invalid UTF-8 is rejected");
	bad.blobs=nul_blob;
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==EINVAL,
		"embedded NUL bytes are rejected");
	memset(large_xml,'x',sizeof(large_xml));
	bad.blobs=(const gui_resource_blob[]){{large_xml,sizeof(large_xml)}};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==E2BIG,
		"oversized XML data is rejected");
	memset(large_text,'x',sizeof(large_text));
	bad.entries=(const gui_resource_entry[]){
		{GUI_RESOURCE_TEXT,"title",NULL,0,0,false,0},
	};
	bad.blobs=(const gui_resource_blob[]){{large_text,sizeof(large_text)}};
	errno=0;
	check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==E2BIG,
		"oversized text data is rejected");
	{
		static gui_resource_entry too_many[GUI_RESOURCE_MAX_ENTRIES+1U];
		bad=(gui_resource_catalog){
			.entries=too_many,.entry_count=GUI_RESOURCE_MAX_ENTRIES+1U,
			.blobs=one_blob,.blob_count=1,
		};
		errno=0;
		check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==E2BIG,
			"an overfull catalog is rejected");
	}
	{
		static gui_resource_entry too_many_variants[GUI_RESOURCE_MAX_VARIANTS+1U];
		for(size_t i=0;i<sizeof(too_many_variants)/sizeof(too_many_variants[0]);i++)
			too_many_variants[i]=(gui_resource_entry){
				GUI_RESOURCE_LAYOUT,"main",NULL,i?((uint32_t)i):0,0,false,0,
			};
		bad=(gui_resource_catalog){
			.entries=too_many_variants,.entry_count=sizeof(too_many_variants)/sizeof(too_many_variants[0]),
			.blobs=one_blob,.blob_count=1,
		};
		errno=0;
		check(gui_resource_catalog_validate(&bad,&validated)<0&&errno==E2BIG,
			"too many variants for one key are rejected");
	}
	{
		const char*unknown[]={"en"};
		gui_resource_config current=config(unknown,1,0,false,GUI_RESOURCE_APPEARANCE_DARK,false);
		gui_resource_view view;
		char long_key[GUI_RESOURCE_KEY_MAX+2U];
		bad=(gui_resource_catalog){
			.entries=default_entry,.entry_count=1,.blobs=one_blob,.blob_count=1,
		};
		check(gui_resource_catalog_validate(&bad,&validated)==0,
			"the error-test default catalog validates");
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_TEXT,"missing",&view)<0&&
			errno==ENOENT,"unknown resource keys return ENOENT");
		current.locale_count=GUI_RESOURCE_MAX_LOCALES+1U;
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==E2BIG,"an overlong locale preference list is rejected");
		current.locales=NULL;
		current.locale_count=1;
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==EINVAL,"a missing locale preference array is rejected");
		current.locales=(const char*const[]){NULL};
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==EINVAL,"a null locale preference is rejected");
		current.locale_count=1;
		current.locales=(const char*const[]){"zh_CN"};
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==EINVAL,"invalid configuration locales are rejected");
		current=config((const char*const[]){"en-US-CA"},1,0,false,
			GUI_RESOURCE_APPEARANCE_DARK,false);
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==EINVAL,"configuration locales reject a region followed by another region");
		current=config((const char*const[]){"en-419-123"},1,0,false,
			GUI_RESOURCE_APPEARANCE_DARK,false);
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==EINVAL,"configuration locales reject a numeric region followed by another region");
		memset(long_key,'a',sizeof(long_key));
		long_key[sizeof(long_key)-1U]=0;
		current=config(unknown,1,0,false,GUI_RESOURCE_APPEARANCE_DARK,false);
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,long_key,&view)<0&&
			errno==E2BIG,"lookup keys reject names longer than 63 bytes");
		errno=0;
		check(gui_resource_resolve(&validated,&current,(gui_resource_kind)-1,"main",&view)<0&&
			errno==EINVAL,"lookup kinds reject negative enum values");
		current.appearance=(gui_resource_appearance)-1;
		current.appearance_known=true;
		errno=0;
		check(gui_resource_resolve(&validated,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
			errno==EINVAL,"configuration appearances reject negative enum values");
		current.appearance_known=false;
		check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","one"),
			"unknown appearances fall back to unqualified resources");
	}
}

static void test_validated_catalog(void){
	const char*en[]={"en"};
	gui_resource_config current=config(en,1,599,true,GUI_RESOURCE_APPEARANCE_LIGHT,true);
	gui_resource_entry mutable_entries[sizeof(entries)/sizeof(entries[0])];
	gui_resource_blob mutable_blobs[sizeof(blobs)/sizeof(blobs[0])];
	static const gui_resource_entry replacement_entries[]={
		{(gui_resource_kind)-1,"main",NULL,0,0,false,0},
	};
	static const gui_resource_blob replacement_blobs[]={{"replacement",11}};
	gui_resource_catalog source={
		.entries=mutable_entries,.entry_count=sizeof(mutable_entries)/sizeof(mutable_entries[0]),
		.blobs=mutable_blobs,.blob_count=sizeof(mutable_blobs)/sizeof(mutable_blobs[0]),
	};
	gui_resource_validated_catalog validated={0};
	gui_resource_validated_catalog tampered;
	gui_resource_view view;
	memcpy(mutable_entries,entries,sizeof(mutable_entries));
	memcpy(mutable_blobs,blobs,sizeof(mutable_blobs));
	check(gui_resource_catalog_validate(&source,&validated)==0,
		"a catalog can produce a validated token");
	source.entries=replacement_entries;
	source.entry_count=sizeof(replacement_entries)/sizeof(replacement_entries[0]);
	source.blobs=replacement_blobs;
	source.blob_count=sizeof(replacement_blobs)/sizeof(replacement_blobs[0]);
	check(selected(&validated,&current,GUI_RESOURCE_LAYOUT,"main","layout-base"),
		"lookup uses the validated snapshot after source tables are replaced");
	tampered=validated;
	tampered.blob_count=1;
	errno=0;
	check(gui_resource_resolve(&tampered,&current,GUI_RESOURCE_LAYOUT,"main",&view)<0&&
		errno==EINVAL,"a validated token with replaced table metadata is rejected");
}

static void test_width(void){
	uint64_t width;
	check(gui_resource_width_dp(599,160,&width)==0&&width==599,
		"width conversion floors below 600dp");
	check(gui_resource_width_dp(1200,320,&width)==0&&width==600,
		"width conversion uses the logical DPI");
	check(gui_resource_width_dp(840,160,&width)==0&&width==840,
		"width conversion preserves the 840dp boundary");
	errno=0;
	check(gui_resource_width_dp(1,0,&width)<0&&errno==EINVAL,
		"zero logical DPI is rejected");
	errno=0;
	check(gui_resource_width_dp(UINT64_MAX,1,&width)<0&&errno==ERANGE,
		"width multiplication rejects uint64 overflow");
}

int main(void){
	test_selection();
	test_errors();
	test_validated_catalog();
	test_width();
	if(failures){
		printf("gui resource qualifier selftest: %u checks, %u failures\n",checks,failures);
		return 1;
	}
	printf("gui resource qualifier selftest: %u checks, all passed\n",checks);
	return 0;
}
