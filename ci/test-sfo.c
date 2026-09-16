#include <assert.h>
#include "../RPI/sfo.c"

void KernelPrintOut(const char* fmt, ...) {}

static void make_sfo(uint8_t* data, size_t size) {
    memset(data, 0, size);
    struct sfo_header hdr = {0};
    memcpy(hdr.magic, SFO_MAGIC, 4);
    hdr.entry_count = 2;
    hdr.key_table_offset = 52;
    hdr.value_table_offset = 64;
    struct sfo_table_entry entry = {0};
    entry.format = SFO_FORMAT_STRING;
    entry.size = entry.max_size = 4;
    memcpy(data, &hdr, sizeof(hdr));
    memcpy(data + 20, &entry, sizeof(entry));
    entry.key_offset = 6;
    entry.value_offset = 4;
    memcpy(data + 36, &entry, sizeof(entry));
    memcpy(data + 52, "TITLE\0OTHER\0", 12);
    memcpy(data + 64, "abc\0def\0", 8);
}

int main(void) {
    uint8_t data[72];
    struct sfo* sfo = sfo_alloc();
    assert(sfo);
    make_sfo(data, sizeof(data));
    assert(sfo_load_from_memory(sfo, data, sizeof(data)));
    assert(strcmp(sfo_find_entry(sfo, "TITLE")->value, "abc") == 0);
    assert(sfo_load_from_memory(sfo, data, sizeof(data))); /* Replacement must not leak. */
    for (size_t size = 0; size < sizeof(data); size++) {
        assert(!sfo_load_from_memory(sfo, data, size));
    }
    assert(strcmp(sfo_find_entry(sfo, "OTHER")->value, "def") == 0);
    uint32_t bad = UINT32_MAX;
    memcpy(data + 8, &bad, 4);
    assert(!sfo_load_from_memory(sfo, data, sizeof(data)));
    make_sfo(data, sizeof(data));
    memcpy(data + 36 + 12, &bad, 4); /* Bad second value after first allocation. */
    assert(!sfo_load_from_memory(sfo, data, sizeof(data)));
    make_sfo(data, sizeof(data));
    memset(data + 52, 'a', 12); /* Unterminated key. */
    assert(!sfo_load_from_memory(sfo, data, sizeof(data)));
    make_sfo(data, sizeof(data));
    memset(data + 64, 'a', 8); /* Unterminated title. */
    assert(!sfo_load_from_memory(sfo, data, sizeof(data)));
    make_sfo(data, sizeof(data));
    memcpy(data + 36 + 8, &bad, 4); /* Oversized allocation. */
    assert(!sfo_load_from_memory(sfo, data, sizeof(data)));
    make_sfo(data, sizeof(data));
    uint8_t unaligned[73];
    memcpy(unaligned + 1, data, sizeof(data));
    assert(sfo_load_from_memory(sfo, unaligned + 1, sizeof(data)));
    sfo_free(sfo);
    puts("metadata: truncation, bad offsets, invalid strings, allocation limits and replacement passed");
}
