/* Exercise package preparation with range responses and real filesystem output. */
#include "../RPI/pkg.c"
#include "../RPI/sfo.c"

static uint8_t package[0x4000];
static bool short_sfo;
static unsigned downloads;

void KernelPrintOut(const char* fmt, ...) {}
const char* http_get_last_error(void) { return ""; }
bool http_get_file_size(const char* url, uint64_t* size, int ssl_verify) {
    *size = sizeof(package);
    return true;
}
bool http_download_file(const char* url, uint8_t** data, uint64_t* size,
                        uint64_t* total, uint64_t offset, int ssl_verify) {
    assert(offset <= sizeof(package) && *size <= sizeof(package) - offset);
    downloads++;
    if (offset == 0x2100 && short_sfo) --*size;
    *data = malloc(*size);
    assert(*data);
    memcpy(*data, package + offset, *size);
    if (total) *total = sizeof(package);
    return true;
}

static void make_package(void) {
    memset(package, 0, sizeof(package));
    struct pkg_header hdr = {0};
    memcpy(hdr.magic, "\x7f" "CNT", 4);
    hdr.entry_count = BE32(2);
    hdr.entry_table_offset = BE32(0x2000);
    hdr.package_size = BE64(sizeof(package));
    hdr.content_type = BE32(PKG_CONTENT_TYPE_GD);
    memcpy(package, &hdr, sizeof(hdr));
    struct pkg_table_entry entries[2] = {0};
    entries[0].id = BE32(PKG_ENTRY_ID__PARAM_SFO);
    entries[0].offset = BE32(0x2100);
    entries[0].size = BE32(256);
    entries[1].id = BE32(PKG_ENTRY_ID__ICON0_PNG);
    entries[1].offset = BE32(0x3000);
    entries[1].size = BE32(4);
    memcpy(package + 0x2000, entries, sizeof(entries));
    memcpy(package + 0x3000, "icon", 4);

    struct sfo_header sfo = {0};
    memcpy(sfo.magic, SFO_MAGIC, 4);
    sfo.entry_count = 2;
    sfo.key_table_offset = 52;
    sfo.value_table_offset = 80;
    memcpy(package + 0x2100, &sfo, sizeof(sfo));
    struct sfo_table_entry values[2] = {0};
    values[0].format = values[1].format = SFO_FORMAT_STRING;
    values[0].size = 10;
    values[0].max_size = 128;
    values[1].key_offset = 6;
    values[1].size = 37;
    values[1].max_size = 48;
    values[1].value_offset = 128;
    memcpy(package + 0x2100 + 20, values, sizeof(values));
    memcpy(package + 0x2100 + 52, "TITLE\0CONTENT_ID\0", 17);
    memcpy(package + 0x2100 + 80, "switchfin", 10);
    memcpy(package + 0x2100 + 208, "IV0001-SFIN00000_00-SFIN000000009400", 37);
    short_sfo = false;
    downloads = 0;
}

int main(int argc, char** argv) {
    char directory[] = "/tmp/ps4rpi-pkg.XXXXXX";
    assert(mkdtemp(directory));
    char manifest[256], icon[256], error[256];
    snprintf(manifest, sizeof(manifest), "%s/package.json", directory);
    snprintf(icon, sizeof(icon), "%s/icon.png", directory);
    char* urls[] = { "http://192.168.1.42:9000/ps4-pkg/token/part-000.pkg" };
    struct sfo* metadata = sfo_alloc();
    assert(metadata);
    enum pkg_content_type type;
    uint64_t size;
    bool patch, has_icon;
    for (int scenario = 0; scenario < 4; ++scenario) {
        make_package();
        if (scenario == 1) package[0x2100 + 8] = 0; /* Invalid key-table bounds, valid magic. */
        if (scenario == 2) short_sfo = true;
        if (scenario == 3) memset(package + 0x2000, 0, 4); /* Missing SFO entry. */
        bool ok = pkg_setup_prerequisites(urls, 1, manifest, metadata, icon,
            &type, &size, &patch, &has_icon, error, sizeof(error), 0);
        if (scenario == 0) {
            assert(ok && type == PKG_CONTENT_TYPE_GD && size == sizeof(package));
            assert(!patch && has_icon && downloads == 4);
            /* Download buffers have been freed by preparation; parsed values remain valid. */
            assert(strcmp(sfo_find_entry(metadata, "TITLE")->value, "switchfin") == 0);
            assert(strcmp(sfo_find_entry(metadata, "CONTENT_ID")->value,
                          "IV0001-SFIN00000_00-SFIN000000009400") == 0);
            FILE* fp = fopen(manifest, "rb");
            assert(fp);
            char json[1024] = {0};
            assert(fread(json, 1, sizeof(json) - 1, fp) > 0);
            fclose(fp);
            assert(strstr(json, urls[0]));
            assert(access(icon, F_OK) == 0);
        } else {
            assert(!ok && strstr(error, "param.sfo"));
            assert(access(manifest, F_OK) != 0 && access(icon, F_OK) != 0);
        }
    }
    /* Optional validation of metadata extracted from a user's actual PKG. */
    if (argc == 2) {
        make_package();
        FILE* fp = fopen(argv[1], "rb");
        assert(fp);
        size_t n = fread(package + 0x2100, 1, 0xf00, fp);
        assert(n > 0 && feof(fp));
        fclose(fp);
        uint32_t entry_size = BE32(n);
        memcpy(package + 0x2000 + 0x14, &entry_size, 4);
        assert(pkg_setup_prerequisites(urls, 1, manifest, metadata, icon,
            &type, &size, &patch, &has_icon, error, sizeof(error), 0));
        assert(strcmp(sfo_find_entry(metadata, "TITLE")->value, "switchfin") == 0);
    }
    unlink(manifest);
    unlink(icon);
    assert(rmdir(directory) == 0); /* No temporary SFO was created. */
    sfo_free(metadata);
    puts("package preparation: memory metadata, retained values, invalid and missing SFO passed");
}
