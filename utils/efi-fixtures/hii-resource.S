/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hii-contract.h"

#define RESOURCE_STRING (1<<31)
#define RESOURCE_DIRECTORY (1<<31)
#define HII_PACKAGE_GUID 0x01
#define HII_PACKAGE_STRINGS 0x04
#define HII_PACKAGE_END 0xdf
#define HII_STRING_UCS2 0x14

/* GenFw excludes writable .hii from text/data and emits a readonly PE .rsrc section. */
.section .hii,"aw",%progbits
.balign 4
resource_start:
	.long 0,0
	.short 0,0,1,0
	.long RESOURCE_STRING|(type_name-resource_start)
	.long RESOURCE_DIRECTORY|(name_directory-resource_start)
name_directory:
	.long 0,0
	.short 0,0,1,0
	.long RESOURCE_STRING|(file_name-resource_start)
	.long RESOURCE_DIRECTORY|(language_directory-resource_start)
language_directory:
	.long 0,0
	.short 0,0,1,0
	.long RESOURCE_STRING|(language_name-resource_start)
	.long data_entry-resource_start
type_name:
	.short 3,'H','I','I'
file_name:
	.short 3,'E','F','I'
language_name:
	.short 3,'B','I','N'
data_entry:
	.long package_list-resource_start
	.long package_end-package_list
	.long 0,0
package_list:
	.long 0x331536a9
	.short 0x520e,0x4034
	.byte 0x85,0x5c,0x13,0x58,0xc4,0x3d,0xb1,0x80
	.long package_end-package_list
guid_package:
	.long (HII_PACKAGE_GUID<<24)|(guid_end-guid_package)
	.long 0x331536a9
	.short 0x520e,0x4034
	.byte 0x85,0x5c,0x13,0x58,0xc4,0x3d,0xb1,0x80
	.long EFI_HII_FIXTURE_MARKER
guid_end:
string_package:
	.long (HII_PACKAGE_STRINGS<<24)|(string_end-string_package)
	.long string_data-string_package
	.long string_data-string_package
	.fill 16,2,0
	.short 1
	.asciz "en-US"
string_data:
	.byte HII_STRING_UCS2
	.short 'H','e','l','l','o',0
	.byte 0
string_end:
	.long (HII_PACKAGE_END<<24)|4
package_end:

.section .note.GNU-stack,"",%progbits
