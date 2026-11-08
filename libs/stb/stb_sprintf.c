#include<defines.h>
#include<assert.h>
#include<stdint.h>
#define STB_SPRINTF_IMPLEMENTATION
#define STB_SPRINTF_NOUNALIGNED
#define stbsp__uintptr uintptr_t
#if IS_ENABLED(DISABLE_FLOAT)
#define STB_SPRINTF_NOFLOAT
#endif
#include"stb_sprintf.h"
