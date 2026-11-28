#include "console_share.h"
#include "power_api.h"
#include "KPutil.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <orbis/libkernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static bool title_id(const char *id)
{
    return strlen(id) == 9 && strncmp(id, "CUSA", 4) == 0 &&
           strspn(id + 4, "0123456789") == 5;
}

static bool next_id(FILE *file, char id[10])
{
    char line[32];
    while (fgets(line, sizeof(line), file)) {
        size_t length = strcspn(line, "\r\n");
        if (length == sizeof(line) - 1) {
            int c;
            while ((c = fgetc(file)) != EOF && c != '\n')
                ;
            continue;
        }
        line[length] = 0;
        if (title_id(line)) {
            memcpy(id, line, 10);
            return true;
        }
    }
    return false;
}

static bool safe_component(const char *name)
{
    size_t length = strlen(name);
    return length > 0 && length <= 255 && strcmp(name, ".") && strcmp(name, "..") &&
           strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") == length;
}

static bool pkg_name(const char *name)
{
    size_t length = strlen(name);
    return length > 4 && safe_component(name) && strcasecmp(name + length - 4, ".pkg") == 0;
}

static int open_directory(int parent, const char *name)
{
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW, 0);
}

static int open_title(const char *root, const char *id)
{
    int parent = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW, 0);
    if (parent < 0)
        return -1;
    int directory = open_directory(parent, id);
    close(parent);
    return directory;
}

static int open_regular(int directory, const char *name)
{
    int fd = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

static int open_dlc(int title, const char *name)
{
    int directory = open_directory(title, name);
    if (directory < 0)
        return -1;
    int fd = open_regular(directory, "ac.pkg");
    close(directory);
    return fd;
}

static int open_package(const char *root, const char *id, const char *name, bool dlc)
{
    int directory = open_title(root, id);
    if (directory < 0)
        return -1;
    int fd = dlc ? open_dlc(directory, name) : open_regular(directory, name);
    close(directory);
    return fd;
}

static int list_entry(sb_Stream *stream, bool catalog, const char *id,
                      const char *kind, const char *name)
{
    char route[288], filename[288];
    if (!name) {
        snprintf(route, sizeof(route), "/%s", id);
        snprintf(filename, sizeof(filename), "%s.pkg", id);
    } else {
        snprintf(route, sizeof(route), "/%s/%s/%s", id, kind, name);
        snprintf(filename, sizeof(filename), "%s.%s.%s", id, kind, name);
    }
    if (catalog)
        return sb_writef(stream, "%s\t%s\t%s\n", id, kind, route);
    return sb_writef(stream, "<li><a href=\"%s\">%s</a></li>", route, filename);
}

static int list_addons(sb_Stream *stream, bool catalog, const char *root, const char *id, bool dlc)
{
    int fd = open_title(root, id);
    if (fd < 0)
        return SB_ESUCCESS;
    DIR *directory = fdopendir(fd);
    if (!directory) {
        close(fd);
        return SB_ESUCCESS;
    }
    int result = SB_ESUCCESS;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        const char *name = entry->d_name;
        if (!(dlc ? safe_component(name) : pkg_name(name)))
            continue;
        int package = dlc ? open_dlc(fd, name) : open_regular(fd, name);
        if (package < 0)
            continue;
        close(package);
        result = list_entry(stream, catalog, id, dlc ? "dlc" : "patch", name);
        if (result != SB_ESUCCESS)
            break;
    }
    closedir(directory);
    return result;
}

static bool range_number(const char **part, uintmax_t *value)
{
    if (**part < '0' || **part > '9')
        return false;
    char *end;
    errno = 0;
    *value = strtoull(*part, &end, 10);
    *part = end;
    return errno != ERANGE;
}

static bool file_range(const char *range, uintmax_t size, uintmax_t *first, uintmax_t *last)
{
    if (strncmp(range, "bytes=", 6) != 0 || size == 0)
        return false;
    range += 6;
    if (*range == '-') {
        uintmax_t suffix;
        ++range;
        if (!range_number(&range, &suffix) || *range || !suffix)
            return false;
        *first = suffix >= size ? 0 : size - suffix;
        return true;
    }
    if (!range_number(&range, first) || *first >= size || *range != '-')
        return false;
    ++range;
    if (!*range)
        return true;
    uintmax_t end;
    if (!range_number(&range, &end) || *range || end < *first)
        return false;
    if (end < *last)
        *last = end;
    return true;
}

static int send_package(sb_Stream *stream, int fd, const char *filename, bool head)
{
    off_t size = lseek(fd, 0, SEEK_END);
    struct stat statbuf;
    if (size < 0 || fstat(fd, &statbuf) != 0) {
        close(fd);
        return sb_send_status(stream, 500, "Unable to read package");
    }
    char range[96], header[320], etag[192], if_range[192];
    snprintf(etag, sizeof(etag), "\"%llx-%llx-%llx-%lx-%llx-%lx-%llx\"",
             (unsigned long long)statbuf.st_dev, (unsigned long long)statbuf.st_ino,
             (unsigned long long)statbuf.st_mtim.tv_sec, statbuf.st_mtim.tv_nsec,
             (unsigned long long)statbuf.st_ctim.tv_sec, statbuf.st_ctim.tv_nsec,
             (unsigned long long)size);
    uintmax_t first = 0, last = size > 0 ? (uintmax_t)size - 1 : 0;
    int found = head ? SB_ENOTFOUND : sb_get_header(stream, "Range", range, sizeof(range));
    int validator = sb_get_header(stream, "If-Range", if_range, sizeof(if_range));
    bool partial = found != SB_ENOTFOUND &&
                   (validator == SB_ENOTFOUND || (validator == SB_ESUCCESS && !strcmp(if_range, etag)));
    if (partial && (found != SB_ESUCCESS || !file_range(range, (uintmax_t)size, &first, &last))) {
        close(fd);
        snprintf(header, sizeof(header), "bytes */%llu", (unsigned long long)size);
        sb_send_status(stream, 416, "Range Not Satisfiable");
        return sb_send_header(stream, "Content-Range", header);
    }
    sb_send_status(stream, partial ? 206 : 200, partial ? "Partial Content" : "OK");
    sb_send_header(stream, "Accept-Ranges", "bytes");
    sb_send_header(stream, "ETag", etag);
    sb_send_header(stream, "Cache-Control", "no-store");
    if (partial) {
        snprintf(header, sizeof(header), "bytes %llu-%llu/%llu",
                 (unsigned long long)first, (unsigned long long)last, (unsigned long long)size);
        sb_send_header(stream, "Content-Range", header);
    }
    snprintf(header, sizeof(header), "attachment; filename=\"%s\"", filename);
    sb_send_header(stream, "Content-Disposition", header);
    sb_send_header(stream, "Content-Type", "application/octet-stream");
    return sb_send_file_fd(stream, fd, (off_t)first, partial ? (off_t)(last - first + 1) : size, head);
}

int console_share_request(sb_Event *event)
{
    if (event->type != SB_EV_REQUEST)
        return SB_RES_OK;
    const struct console_share *share = event->udata;
    if (power_api_handle(event, share->controller_path, share->power))
        return SB_RES_OK;

    sb_Stream *stream = event->stream;
    bool head = strcmp(event->method, "HEAD") == 0;
    if (!head && strcmp(event->method, "GET") != 0) {
        sb_send_status(stream, 405, "Method Not Allowed");
        return SB_RES_OK;
    }
    bool catalog = strcmp(event->path, "/api/packages") == 0;
    bool index = strcmp(event->path, "/") == 0;
    char wanted[10] = {0};
    const char *root = share->root, *name = "app.pkg";
    bool dlc = false, patch = false;
    if (!index && !catalog) {
        const char *path = event->path + 1;
        if (event->path[0] != '/' || strcspn(path, "/") != 9)
            goto not_found;
        memcpy(wanted, path, 9);
        if (!title_id(wanted))
            goto not_found;
        const char *suffix = path + 9;
        if (!strncmp(suffix, "/patch/", 7) && pkg_name(suffix + 7)) {
            root = share->patch_root;
            name = suffix + 7;
            patch = true;
        } else if (!strncmp(suffix, "/dlc/", 5) && safe_component(suffix + 5)) {
            root = share->dlc_root;
            name = suffix + 5;
            dlc = true;
        } else if (*suffix) {
            goto not_found;
        }
    }

    FILE *list = fopen(share->allowlist, "r");
    if (!list)
        goto not_found;
    if (index || catalog) {
        sb_send_header(stream, "Content-Type",
                       catalog ? "text/plain; charset=utf-8" : "text/html; charset=utf-8");
        if (head) {
            fclose(list);
            return SB_RES_OK;
        }
        sb_writef(stream, catalog ? "rpi-ps4-packages-v1\n" :
                  "<!doctype html><title>PS4 package downloads</title>"
                  "<h1>PS4 package downloads</h1><ul>");
    }

    char id[10];
    while (next_id(list, id)) {
        if (!index && !catalog) {
            if (strcmp(wanted, id) != 0)
                continue;
            fclose(list);
            int fd = open_package(root, id, name, dlc);
            if (fd < 0)
                goto not_found;
            char filename[288];
            if (dlc)
                snprintf(filename, sizeof(filename), "%s.dlc.%s.pkg", id, name);
            else if (patch)
                snprintf(filename, sizeof(filename), "%s.%s", id, name);
            else
                snprintf(filename, sizeof(filename), "%s.pkg", id);
            return send_package(stream, fd, filename, head);
        }

        int fd = open_package(share->root, id, "app.pkg", false);
        if (fd < 0)
            continue;
        close(fd);
        if (list_entry(stream, catalog, id, "base", NULL) != SB_ESUCCESS ||
            list_addons(stream, catalog, share->patch_root, id, false) != SB_ESUCCESS ||
            list_addons(stream, catalog, share->dlc_root, id, true) != SB_ESUCCESS) {
            fclose(list);
            return SB_RES_CLOSE;
        }
    }
    fclose(list);
    if (index)
        return sb_writef(stream, "</ul>");
    if (catalog)
        return sb_writef(stream, "end\n");
not_found:
    sb_send_status(stream, 404, "Not Found");
    return SB_RES_OK;
}

static pthread_once_t power_once = PTHREAD_ONCE_INIT;
static int (*request_power_off)(int);
static int (*request_reboot)(int);

static void load_power_service(void)
{
    const char *modules[] = {
        "/system/common/lib/libSceSystemServicePowerControl.sprx",
        "/system/common/lib/libSceSystemService.sprx"
    };
    for (size_t i = 0; i < sizeof(modules) / sizeof(modules[0]); ++i) {
        int module = (int)sceKernelLoadStartModule(modules[i], 0, NULL, 0, NULL, NULL);
        if (module < 0)
            continue;
        if (!request_power_off &&
            sceKernelDlsym(module, "sceSystemServiceRequestPowerOff", (void **)&request_power_off) != 0)
            request_power_off = NULL;
        if (!request_reboot &&
            sceKernelDlsym(module, "sceSystemServiceRequestReboot", (void **)&request_reboot) != 0)
            request_reboot = NULL;
        if (request_power_off && request_reboot)
            return;
    }
}

static int ps4_power(bool restart)
{
    pthread_once(&power_once, load_power_service);
    int (*request)(int) = restart ? request_reboot : request_power_off;
    return request ? request(0) : -1;
}

static struct console_share share = {
    "/user/app", "/user/patch", "/user/addcont",
    "/data/rpi-downloads.txt", "/data/rpi-power-host", ps4_power
};
static const sb_Options options = {
    .handler = console_share_request, .udata = &share,
    .port = "12000", .max_request_size = "32768", .max_lifetime = "120000"
};
static sb_Server *listener;

void console_share_update(bool connected, bool address_changed)
{
    if (!connected || (access(share.allowlist, R_OK) != 0 && access(share.controller_path, R_OK) != 0)) {
        if (listener && listener->sockfd >= 0)
            sb_suspend_listener(listener);
        return;
    }
    if (!listener) {
        listener = sb_new_server(&options);
        if (listener)
            Notify("RPI\nPS4 downloads and power API on port 12000");
    } else if (address_changed || listener->sockfd < 0) {
        sb_reopen_listener(listener, NULL, options.port);
    }
}

void console_share_poll(void)
{
    if (!listener || listener->sockfd < 0)
        return;
    int result = sb_poll_server(listener);
    if (result == SB_EFAILURE || result == SB_EBADSTATE)
        sb_suspend_listener(listener);
}

void console_share_stop(void)
{
    if (listener) {
        sb_close_server(listener);
        listener = NULL;
    }
}
