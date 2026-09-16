#include "sfo.h"
#include "util.h"

#include <fcntl.h>
#include <sys/stat.h>

#include "uthash.h"
#include "utarray.h"
#include "utlist.h"

#define SIZEOF_SFO_HEADER 0x14

TYPE_BEGIN(struct sfo_header, SIZEOF_SFO_HEADER);
	TYPE_FIELD(char magic[4], 0x00);
	TYPE_FIELD(uint32_t version, 0x04);
	TYPE_FIELD(uint32_t key_table_offset, 0x08);
	TYPE_FIELD(uint32_t value_table_offset, 0x0C);
	TYPE_FIELD(uint32_t entry_count, 0x10);
TYPE_END();
TYPE_CHECK_SIZE(struct sfo_header, SIZEOF_SFO_HEADER);

#define SIZEOF_SFO_TABLE_ENTRY 0x10

TYPE_BEGIN(struct sfo_table_entry, SIZEOF_SFO_TABLE_ENTRY);
	TYPE_FIELD(uint16_t key_offset, 0x00);
	TYPE_FIELD(uint16_t format, 0x02);
	TYPE_FIELD(uint32_t size, 0x04);
	TYPE_FIELD(uint32_t max_size, 0x08);
	TYPE_FIELD(uint32_t value_offset, 0x0C);
TYPE_END();
TYPE_CHECK_SIZE(struct sfo_table_entry, SIZEOF_SFO_TABLE_ENTRY);

struct sfo* sfo_alloc(void) {
	struct sfo* sfo = NULL;

	sfo = (struct sfo*)malloc(sizeof(*sfo));
	if (!sfo)
		goto error;
	memset(sfo, 0, sizeof(*sfo));

	return sfo;

error:
	if (sfo)
		free(sfo);

	return NULL;
}

static void sfo_clear(struct sfo* sfo) {
	struct sfo_entry* entry;
	struct sfo_entry* tmp;

	if (!sfo)
		return;

	DL_FOREACH_SAFE(sfo->entries, entry, tmp)
	{
		DL_DELETE(sfo->entries, entry);
	
		if (entry->key)
			free(entry->key);
	
		if (entry->value)
			free(entry->value);
	
		free(entry);
	}

}

void sfo_free(struct sfo* sfo) {
	sfo_clear(sfo);
	free(sfo);
}

bool sfo_load_from_file(struct sfo* sfo, const char* file_path) {
	struct stat stats;
	uint8_t* data = NULL;
	size_t data_size;
	ssize_t nread;
	int fd = -1;
	bool status = false;
	int ret;

	assert(sfo != NULL);
	assert(file_path != NULL);

	fd = open(file_path, O_RDONLY);
	if (fd < 0) {
		EPRINTF("Unable to open file.\n");
		goto err;
	}

	ret = fstat(fd, &stats);
	if (ret < 0) {
		EPRINTF("Unable to get file information.\n");
		goto err;
	}
	if (stats.st_size < SIZEOF_SFO_HEADER || stats.st_size > SFO_MAX_SIZE) {
		EPRINTF("Invalid SFO file size.\n");
		goto err;
	}
	data_size = (size_t)stats.st_size;

	data = (uint8_t*)malloc(data_size);
	if (!data) {
		EPRINTF("Unable to allocate memory of 0x%" PRIuMAX " bytes.\n", (uintmax_t)data_size);
		goto err;
	}

	nread = read(fd, data, data_size);
	if (nread < 0) {
		EPRINTF("Unable to read file.\n");
		goto err;
	}
	if ((size_t)nread != data_size) {
		EPRINTF("Insufficient data read.\n");
		goto err;
	}

	if (!sfo_load_from_memory(sfo, data, data_size)) {
		EPRINTF("Unable to load system file object.\n");
		goto err;
	}

	status = true;

err:
	if (data) {
		free(data);
	}

	if (fd >= 0) {
		close(fd);
	}

	return status;
}

bool sfo_load_from_memory(struct sfo* sfo, const void* data, size_t data_size) {
	struct sfo_header hdr;
	struct sfo_table_entry entry;
	struct sfo parsed = {0};
	const uint8_t* bytes = data;
	size_t entry_count, key_offset, value_offset, allocated = 0;

	if (!sfo || !data || data_size < sizeof(hdr) || data_size > SFO_MAX_SIZE) {
		return false;
	}
	/* Copy fixed fields: callers need not provide naturally aligned memory. */
	memcpy(&hdr, bytes, sizeof(hdr));
	if (memcmp(hdr.magic, SFO_MAGIC, sizeof(hdr.magic)) != 0) goto err;
	entry_count = LE32(hdr.entry_count);
	key_offset = LE32(hdr.key_table_offset);
	value_offset = LE32(hdr.value_table_offset);
	if (entry_count > (data_size - sizeof(hdr)) / sizeof(entry) ||
	    key_offset < sizeof(hdr) + entry_count * sizeof(entry) ||
	    key_offset > value_offset || value_offset > data_size) goto err;

	for (size_t i = 0; i < entry_count; ++i) {
		memcpy(&entry, bytes + sizeof(hdr) + i * sizeof(entry), sizeof(entry));
		size_t key = LE16(entry.key_offset);
		size_t value = LE32(entry.value_offset);
		size_t size = LE32(entry.size);
		size_t area = LE32(entry.max_size);
		enum sfo_value_format format = LE16(entry.format);
		if (key >= value_offset - key_offset ||
		    !memchr(bytes + key_offset + key, '\0', value_offset - key_offset - key) ||
		    area < size || value > data_size - value_offset ||
		    area > data_size - value_offset - value || area > data_size - allocated) goto err;
		if (format == SFO_FORMAT_STRING &&
		    (!size || !memchr(bytes + value_offset + value, '\0', size))) goto err;
		if (format == SFO_FORMAT_UINT32 && size != sizeof(uint32_t)) goto err;

		struct sfo_entry* item = calloc(1, sizeof(*item));
		if (!item) goto err;
		/* Link immediately, so every failure is covered by one cleanup path. */
		DL_APPEND(parsed.entries, item);
		item->format = format;
		item->size = size;
		item->area = area;
		item->key = strdup((const char*)bytes + key_offset + key);
		item->value = calloc(area ? area : 1, 1);
		if (!item->key || !item->value) goto err;
		memcpy(item->value, bytes + value_offset + value, size);
		allocated += area;
	}

	sfo_clear(sfo);
	sfo->entries = parsed.entries;
	return true;

err:
	sfo_clear(&parsed);
	EPRINTF("Invalid or incomplete SFO metadata.\n");
	return false;
}

struct sfo_entry* sfo_find_entry(struct sfo* sfo, const char* key) {
	struct sfo_entry* entry;

	assert(sfo != NULL);
	assert(key != NULL);

	DL_FOREACH(sfo->entries, entry)
	{
		if (strcmp(entry->key, key) == 0) {
			return entry;
		}
	}

	return NULL;
}
