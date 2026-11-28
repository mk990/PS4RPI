#include "console_share.h"
#include "power_api.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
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

static bool child_path(char path[PATH_MAX], const char *parent, const char *name)
{
    int n = snprintf(path, PATH_MAX, "%s/%s", parent, name);
    return n >= 0 && n < PATH_MAX;
}

static DIR *child_directory(int fd)
{
    if (fd < 0)
        return NULL;
    DIR *dir = fdopendir(fd);
    if (!dir)
        close(fd);
    return dir;
}

static DIR *open_root(const char *path)
{
    return child_directory(open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK));
}

/* Look up the entry in an open parent directory. Absolute opens also work
   with console filesystems that reject descriptor-relative opens. Match the
   opened inode to the directory entry before serving any bytes. */
static int open_entry(DIR *parent, const struct dirent *entry, const char *path, bool directory)
{
    struct stat st, parent_st;
    int flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK;
    int fd = open(path, flags);
    if (fd < 0)
        return -1;
#if defined(__FreeBSD__) && defined(d_fileno)
    /* The OpenOrbis header declares d_fileno, then aliases it to d_ino. */
#undef d_fileno
    ino_t ino = entry->d_fileno;
#else
    ino_t ino = entry->d_ino;
#endif
    if (fstat(fd, &st) == 0 && fstat(dirfd(parent), &parent_st) == 0 &&
        ino && st.st_ino == ino && st.st_dev == parent_st.st_dev &&
        (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)))
        return fd;
    close(fd);
    /* Mount points can legitimately have a different device or inode. */
    fd = openat(dirfd(parent), entry->d_name, flags);
    if (fd >= 0 && (fstat(fd, &st) != 0 ||
                    !(directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)))) {
        close(fd);
        return -1;
    }
    return fd;
}

static int find_entry(DIR *parent, const char *path, const char *name, bool directory)
{
    struct dirent *entry;
    while ((entry = readdir(parent)) != NULL)
        if (strcmp(entry->d_name, name) == 0)
            return open_entry(parent, entry, path, directory);
    return -1;
}

static DIR *open_title(const char *root, const char *id, char path[PATH_MAX])
{
    if (!child_path(path, root, id))
        return NULL;
    DIR *parent = open_root(root);
    if (!parent)
        return NULL;
    int fd = find_entry(parent, path, id, true);
    closedir(parent);
    return child_directory(fd);
}

static int open_package_entry(DIR *dir, const struct dirent *entry, const char *title_path, bool dlc)
{
    char path[PATH_MAX], file[PATH_MAX];
    if (!child_path(path, title_path, entry->d_name))
        return -1;
    int fd = open_entry(dir, entry, path, dlc);
    if (!dlc)
        return fd;
    DIR *addon = child_directory(fd);
    if (!addon)
        return -1;
    fd = child_path(file, path, "ac.pkg") ? find_entry(addon, file, "ac.pkg", false) : -1;
    closedir(addon);
    return fd;
}

static int open_package(const char *root, const char *id, const char *name, bool dlc)
{
    char title_path[PATH_MAX];
    DIR *dir = open_title(root, id, title_path);
    if (!dir)
        return -1;
    int fd = -1;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, name) == 0) {
            fd = open_package_entry(dir, entry, title_path, dlc);
            break;
        }
    }
    closedir(dir);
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
    char title_path[PATH_MAX];
    DIR *directory = open_title(root, id, title_path);
    if (!directory)
        return SB_ESUCCESS;
    int result = SB_ESUCCESS;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        const char *name = entry->d_name;
        if (!(dlc ? safe_component(name) : pkg_name(name)))
            continue;
        int package = open_package_entry(directory, entry, title_path, dlc);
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

static int serve_packages(sb_Event *event, const struct console_share *share)
{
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
    if (!list && errno != ENOENT)
        return sb_send_status(stream, 500, "Cannot read package list");

    if (!index && !catalog) {
        if (list) {
            char id[10];
            bool allowed = false;
            while (next_id(list, id)) {
                if (!strcmp(wanted, id)) {
                    allowed = true;
                    break;
                }
            }
            fclose(list);
            if (!allowed)
                goto not_found;
        }
        int fd = open_package(root, wanted, name, dlc);
        if (fd < 0)
            goto not_found;
        char filename[288];
        if (dlc)
            snprintf(filename, sizeof(filename), "%s.dlc.%s.pkg", wanted, name);
        else if (patch)
            snprintf(filename, sizeof(filename), "%s.%s", wanted, name);
        else
            snprintf(filename, sizeof(filename), "%s.pkg", wanted);
        return send_package(stream, fd, filename, head);
    }

    DIR *apps = open_root(share->root);
    if (!apps) {
        if (list)
            fclose(list);
        return sb_send_status(stream, 503, "Cannot read installed games");
    }
    sb_send_header(stream, "Content-Type",
                   catalog ? "text/plain; charset=utf-8" : "text/html; charset=utf-8");
    if (!head)
        sb_writef(stream, catalog ? "rpi-ps4-packages-v1\n" :
                  "<!doctype html><title>PS4 package downloads</title>"
                  "<h1>PS4 package downloads</h1><ul>");
    int result = SB_RES_OK;
    char listed[10];
    while (!head) {
        const char *id = listed;
        if (list) {
            if (!next_id(list, listed))
                break;
        } else {
            errno = 0;
            struct dirent *entry = readdir(apps);
            if (!entry) {
                if (errno)
                    result = SB_RES_CLOSE;
                break;
            }
            id = entry->d_name;
            if (!title_id(id))
                continue;
        }
        int fd = open_package(share->root, id, "app.pkg", false);
        if (fd < 0)
            continue;
        close(fd);
        if (list_entry(stream, catalog, id, "base", NULL) != SB_ESUCCESS ||
            list_addons(stream, catalog, share->patch_root, id, false) != SB_ESUCCESS ||
            list_addons(stream, catalog, share->dlc_root, id, true) != SB_ESUCCESS) {
            result = SB_RES_CLOSE;
            break;
        }
    }
    if (list) {
        if (ferror(list))
            result = SB_RES_CLOSE;
        fclose(list);
    }
    closedir(apps);
    if (head || result != SB_RES_OK)
        return result;
    if (index)
        return sb_writef(stream, "</ul>");
    if (catalog)
        return sb_writef(stream, "end\n");
not_found:
    sb_send_status(stream, 404, "Not Found");
    return SB_RES_OK;
}

/* OpenOrbis exposes these through the PowerControl library interface of
   libSceSystemService. The console has a single SystemService module. */
extern int sceSystemServiceRequestPowerOff(void);
extern int sceSystemServiceRequestReboot(void);

static int ps4_power(bool restart)
{
    return restart ? sceSystemServiceRequestReboot() : sceSystemServiceRequestPowerOff();
}

bool console_share_handle(sb_Event *event, const struct console_share *share, int *result)
{
    static const struct console_share default_share = {
        "/user/app", "/user/patch", "/user/addcont",
        "/data/rpi-downloads.txt", ps4_power
    };
    if (event->type != SB_EV_REQUEST)
        return false;
    if (!share)
        share = &default_share;
    if (power_api_handle(event, share->power)) {
        *result = SB_RES_OK;
        return true;
    }
    const char *path = event->path;
    if (strcmp(path, "/") != 0 && strcmp(path, "/api/packages") != 0 &&
        strncmp(path, "/CUSA", 5) != 0)
        return false;
    *result = serve_packages(event, share);
    return true;
}
