#include "../auxfs.h"

#include <assert.h>
#include <errno.h>

int main(void)
{
	static const char files[] =
		"{\"extra\":{\"value\":true},\"files\":["
		"{\"index\":0,\"name\":\"AUXINSTALL1.manifest\","
		"\"kind\":\"plain\",\"size\":10,\"cipher_size\":10,"
		"\"cipher_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"index\":1,\"name\":\"boot.img.enc\",\"kind\":\"chunked\","
		"\"size\":1048577,\"cipher_size\":1048609,"
		"\"cipher_sha256\":\"abcdefabcdefabcdefabcdefabcdefabcdefabcdefabcdefabcdefabcdefabcd\""
		"}]}";
	struct auxfs_catalog catalog;

	assert(auxfs_catalog_parse_files(&catalog, files, sizeof(files) - 1) == 0);
	assert(catalog.count == 2 && catalog.enforcing == 0);
	assert(auxfs_catalog_find(&catalog, "boot.img.enc", 12));
	assert(auxfs_catalog_parse_files(&catalog, "{\"files\":[]}", 12) == -EINVAL);
	return 0;
}
