#include<errno.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/file-cap.h>

static uint32_t read_le32(const uint8_t *value)
{
	return (uint32_t)value[0] | (uint32_t)value[1] << 8 |
	       (uint32_t)value[2] << 16 | (uint32_t)value[3] << 24;
}

int file_cap_decode(const void *value, size_t size, file_capabilities *caps)
{
	const uint8_t *bytes = value;
	uint32_t magic, revision;
	if (!value || !caps || size < 4)
		return EINVAL;
	magic = read_le32(bytes);
	revision = magic & 0xff000000U;
	if ((revision == 0x02000000U && size != 20) ||
	    (revision == 0x03000000U && size != 24) ||
	    (revision != 0x02000000U && revision != 0x03000000U) ||
	    (magic & 0x00fffffeU))
		return EINVAL;
	caps->permitted = (read_le32(bytes + 4) |
			   (uint64_t)read_le32(bytes + 12) << 32) & NS_CAP_FULL;
	caps->inheritable = (read_le32(bytes + 8) |
			     (uint64_t)read_le32(bytes + 16) << 32) & NS_CAP_FULL;
	caps->effective = magic & 1;
	caps->rootid = revision == 0x03000000U ? read_le32(bytes + 20) : 0;
	return 0;
}
