#include "tv.h"
#include "tv_font.h"

static void rectangle(uint32_t* p, int x, int y, int w, int h, uint32_t color) {
    int right = x + w < TV_WIDTH ? x + w : TV_WIDTH;
    int bottom = y + h < TV_HEIGHT ? y + h : TV_HEIGHT;
    for (int row = y < 0 ? 0 : y; row < bottom; ++row)
        for (int col = x < 0 ? 0 : x; col < right; ++col) p[row * TV_WIDTH + col] = color;
}

static void glyph(uint32_t* pixels, int x, int y, unsigned ch, int scale, uint32_t color) {
    if (ch < 32 || ch > 126) ch = '?';
    unsigned g = ch - 32, position = 0;
    for (unsigned i = 0; i < glyphs[g].count; ++i) {
        unsigned run = font_runs[glyphs[g].offset + i];
        unsigned alpha = run & 15, count = run >> 4;
        for (unsigned j = 0; j < count; ++j, ++position) {
            if (!alpha) continue;
            int px = x + (int)(position % glyphs[g].width) * scale;
            int py = y + (int)(position / glyphs[g].width) * scale;
            for (int dy = 0; dy < scale; ++dy) for (int dx = 0; dx < scale; ++dx) {
                int xx = px + dx, yy = py + dy;
                if (xx < 0 || yy < 0 || xx >= TV_WIDTH || yy >= TV_HEIGHT) continue;
                uint32_t bg = pixels[yy * TV_WIDTH + xx], blended = 0xff000000;
                for (unsigned shift = 0; shift <= 16; shift += 8)
                    blended |= (((((color >> shift) & 255) * alpha) + (((bg >> shift) & 255) * (15 - alpha))) / 15) << shift;
                pixels[yy * TV_WIDTH + xx] = blended;
            }
        }
    }
}

static void text(uint32_t* p, int x, int y, int scale, int right, uint32_t color, const char* value) {
    const unsigned char* s = (const unsigned char*)value;
    while (*s) {
        unsigned ch = *s++;
        if (ch >= 128) { while ((*s & 0xc0) == 0x80) ++s; ch = '?'; }
        if (ch < 32 || ch > 126) ch = ' ';
        int width = (int)glyphs[ch - 32].width * scale;
        if (x + width > right - 3 * (int)glyphs['.' - 32].width * scale) {
            for (int i = 0; i < 3; ++i) {
                glyph(p, x, y, '.', scale, color);
                x += (int)glyphs['.' - 32].width * scale;
            }
            break;
        }
        glyph(p, x, y, ch, scale, color);
        x += width;
    }
}

static void bytes_text(char* out, size_t size, double bytes) {
    if (bytes >= 1073741824.0) snprintf(out, size, "%.2f GiB", bytes / 1073741824.0);
    else if (bytes >= 1048576.0) snprintf(out, size, "%.1f MiB", bytes / 1048576.0);
    else if (bytes >= 1024.0) snprintf(out, size, "%.1f KiB", bytes / 1024.0);
    else snprintf(out, size, "%.0f B", bytes);
}

void tv_draw(uint32_t* p, const struct tv_status* s) {
    const uint32_t foreground = 0xfff0f3fc, muted = 0xff9baac3;
    uint32_t accent = s->phase == TV_FAILED ? 0xffff847f : 0xff8fe3c4;
    if (s->phase == TV_PAUSED || s->phase == TV_STOPPED) accent = 0xffffcf8a;
    for (int y = 0; y < TV_HEIGHT; ++y) {
        unsigned light = (unsigned)(TV_HEIGHT - y) / 160;
        rectangle(p, 0, y, TV_WIDTH, 1, 0xff000000 | ((12 + light) << 16) | ((18 + light) << 8) | (30 + light));
    }
    rectangle(p, 96, 103, 8, 91, accent);
    text(p, 132, 89, 3, 420, foreground, "RPI");
    text(p, 430, 125, 1, 1080, muted, "REMOTE PACKAGE INSTALLER");
    char address[96];
    if (*s->ip) snprintf(address, sizeof(address), "%s:%d", s->ip, s->port);
    else snprintf(address, sizeof(address), "Waiting for network");
    text(p, 1260, 116, 1, 1800, accent, address);
    rectangle(p, 96, 235, 1728, 2, 0xff2c374b);
    rectangle(p, 96, 284, 1728, 542, 0xff1a2538);
    const char* phase = "READY TO INSTALL";
    switch (s->phase) {
        case TV_PREPARING: phase = "PREPARING DOWNLOAD"; break;
        case TV_DOWNLOADING: phase = "DOWNLOADING"; break;
        case TV_PAUSED: phase = "PAUSED"; break;
        case TV_STOPPED: phase = "STOPPED"; break;
        case TV_COMPLETE: phase = "TRANSFER COMPLETE"; break;
        case TV_FAILED: phase = "INSTALLATION ERROR"; break;
        default: break;
    }
    text(p, 144, 318, 1, 1450, accent, phase);
    char task[48];
    if (s->task_id >= 0) snprintf(task, sizeof(task), "TASK %d", s->task_id);
    else snprintf(task, sizeof(task), "PS4");
    text(p, 1570, 318, 1, 1790, muted, task);
    const char* title = *s->title ? s->title : s->phase == TV_PREPARING ? "Reading package metadata..." : "Your next game starts here.";
    text(p, 144, 388, 2, 1776, foreground, title);
    text(p, 144, 485, 1, 1200, muted, *s->content_id ? s->content_id : "Send a package from your manager to begin.");
    double percent = s->total ? (double)s->transferred * 100.0 / (double)s->total : 0;
    if (percent > 100) percent = 100;
    char value[96];
    if (s->total) snprintf(value, sizeof(value), "%.1f%%", percent);
    else snprintf(value, sizeof(value), "--");
    text(p, 1430, 470, 2, 1776, foreground, value);
    rectangle(p, 144, 567, 1632, 18, 0xff344058);
    if (percent > 0) rectangle(p, 144, 567, (int)(1632 * percent / 100), 18, accent);

    const char* labels[] = { "DOWNLOADED", "PACKAGE SIZE", "SPEED", "TIME REMAINING" };
    for (int i = 0; i < 4; ++i) {
        int x = 144 + 416 * i;
        text(p, x, 638, 1, x + 400, muted, labels[i]);
        if (i == 0) bytes_text(value, sizeof(value), (double)s->transferred);
        if (i == 1) { if (s->total) bytes_text(value, sizeof(value), (double)s->total); else snprintf(value, sizeof(value), "--"); }
        if (i == 2) {
            if (s->speed > 0) {
                char speed[64]; bytes_text(speed, sizeof(speed), s->speed);
                snprintf(value, sizeof(value), "%s/s", speed);
            } else snprintf(value, sizeof(value), "--");
        }
        if (i == 3) {
            if (s->phase == TV_COMPLETE) snprintf(value, sizeof(value), "Done");
            else if (s->eta < 0 || !s->speed) snprintf(value, sizeof(value), "--");
            else {
                unsigned seconds = s->eta > 3599999 ? 3599999 : (unsigned)s->eta;
                if (seconds >= 3600) snprintf(value, sizeof(value), "%uh %02um", seconds / 3600, seconds / 60 % 60);
                else snprintf(value, sizeof(value), "%um %02us", seconds / 60, seconds % 60);
            }
        }
        text(p, x, 704, 1, x + 400, foreground, value);
    }
    if (s->error) {
        snprintf(value, sizeof(value), "PS4 ERROR  0x%08X", s->error);
        text(p, 96, 858, 1, 1824, accent, value);
    } else text(p, 96, 858, 1, 1824, muted, *s->detail ? s->detail :
        s->phase == TV_COMPLETE ? "The download is complete. Check PS4 Notifications for final installation status." :
        "Keep RPI open while your package is being prepared.");
    text(p, 96, 927, 1, 1824, s->phase == TV_FAILED ? accent : muted,
        s->phase == TV_FAILED && *s->detail ? s->detail : "Live progress updates every 3 seconds. Manage the queue from your phone or computer.");
}
