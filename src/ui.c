#include "ui.h"
#include <tiny3d.h>
#include <libfont.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <math.h>
#include <malloc.h>
#include <string.h>
#include <stdio.h>
#include <sys/thread.h>
#include <sys/mutex.h>
#include <sys/memory.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>
#include <sysutil/sysutil.h>
#include <sysutil/osk.h>
#include <sysutil/msg.h>
#include <unistd.h>
#include <lv2/systime.h>
#include "input.h"
#include <Limelight.h>
#include "video.h"
#include "audio.h"
#include "net_logger.h"

#define CONFIG_DIR  "/dev_hdd0/game/MNLT00001/USRDIR"
#define CONFIG_PATH "/dev_hdd0/game/MNLT00001/USRDIR/config.ini"

static sys_ppu_thread_t ui_thread;
static int ui_thread_started = 0;
static volatile int ui_running = 1;
static int ui_width = 1280;
static int ui_height = 720;
static float ui_safe_x = 0.0f;
static float ui_safe_y = 0.0f;
static float ui_safe_w = 1280.0f;
static float ui_safe_h = 720.0f;
static float scale_x = 1.0f;
static float scale_y = 1.0f;
static float scale_font = 1.0f;
static volatile int ui_state = UI_STATE_IP_ENTRY;

// SX/SY scale relative sizes/offsets; UX/UY map 1280x720 virtual coordinates into the overscan safe area.
#define SX(x) ((float)(x) * scale_x)
#define SY(y) ((float)(y) * scale_y)
#define UX(x) (ui_safe_x + ((float)(x) * scale_x))
#define UY(y) (ui_safe_y + ((float)(y) * scale_y))
#define SF(s) ((u32)(((float)(s) * scale_font < 8.0f) ? 8.0f : ((float)(s) * scale_font)))

// Host list and active IP state
typedef struct {
    char address[HOST_ADDR_LEN];
    char name[HOST_NAME_LEN];
    uint8_t paired;
} ps3_host_entry_t;

static ps3_host_entry_t host_list[MAX_HOSTS];
static int host_count = 0;
static int active_host_idx = 0;
static int selected_host_idx = 0;

static int ip_octets[4] = {192, 168, 1, 1};
static char target_ip_str[64] = "";

// Video and stream preferences
static int ui_fps = 60;
/*
 * Target streaming bitrate presets in Kilobits per second (Kbps):
 * Converted from user-selected values [2.5, 5.0, 10.0, 12.5, 15.0] Mbps
 * by multiplying by 1000:
 *   - 2.5 Mbps  -> 2500 Kbps  (Index 0)
 *   - 5.0 Mbps  -> 5000 Kbps  (Index 1)
 *   - 10.0 Mbps -> 10000 Kbps (Index 2, Canonical Default)
 *   - 12.5 Mbps -> 12500 Kbps (Index 3)
 *   - 15.0 Mbps -> 15000 Kbps (Index 4, Maximum Stable Ethernet Ceiling)
 */
static int ui_bitrate_options[] = {2500, 5000, 10000, 12500, 15000};
#define NUM_BITRATE_OPTIONS (int)(sizeof(ui_bitrate_options) / sizeof(ui_bitrate_options[0]))
static int ui_bitrate_idx = 2; // Default: 10 Mbps (Index 2)
static int ui_vsync = 1; // Default: VSync ON (1)

// Navigation item counts for Main Menu and Settings Submenu
#define MAIN_MENU_ITEM_COUNT 3
static int active_main_item = 0; // 0: Manage Hosts, 1: Connect/Pair, 2: Configure Settings

#define SETTINGS_ITEM_COUNT 11
static int active_settings_item = 0; // 0: FPS, 1: Bitrate, 2: Stream Res, 3: Scaling Engine, 4: Overscan X, 5: Overscan Y, 6: Mouse, 7: VSync, 8: Stats, 9: Verbose, 10: Back

static int frames_drawn_this_sec = 0;
static int ui_fps_actual = 0;
static u64 last_ui_time = 0;
static int show_stats = 0; // Default: Stats OFF (0)
static int ui_verbose = 0; // Default: Verbose Logging OFF (0)
static int ui_mouse_mode = 0; // Default: 0 = Game Mode (Relative), 1 = Desktop Mode (Absolute)

// Aspect ratio, stream resolution & per-mode overscan states
static int ui_display_is_4_3 = 0; // Automatically detected from PS3 display mode
static int ui_aspect_ratio = ASPECT_RATIO_16_9; // 0: 16:9, 1: 4:3
static int ui_stream_res_16_9_idx = 0; // 0: 720p (1280x720), 1: 1080p (1920x1080)
static int ui_stream_res_4_3_idx = 0;  // 0: 1024x768 (XGA), 1: 800x600 (SVGA)
static int ui_scaling_mode = SCALING_MODE_SHADER; // 0: Shader (Adaptive CAS/Box/1:1), 1: Legacy (Tiny3D Bilinear)
static int ui_overscan_16_9_x = 0; // Total horizontal overscan inset % for 16:9 mode (0..15)
static int ui_overscan_16_9_y = 0; // Total vertical overscan inset % for 16:9 mode (0..15)
static int ui_overscan_4_3_x  = 0; // Total horizontal overscan inset % for 4:3 mode (0..15)
static int ui_overscan_4_3_y  = 0; // Total vertical overscan inset % for 4:3 mode (0..15)
static char active_scaling_str[48] = "Shader (Adaptive)";

// OSK management state
static sys_mem_container_t osk_container;
static int osk_container_created = 0;
static volatile int osk_active = 0;
static u16 osk_title[64];
static u16 osk_initial[64];
static u16 osk_output[64];

void ui_set_state(int state) { ui_state = state; }
int ui_get_state() { return ui_state; }
int ui_is_running() { return ui_running; }
int ui_get_fps() { return ui_fps; }
int ui_get_bitrate() { return ui_bitrate_options[ui_bitrate_idx]; }
int ui_get_width() { return ui_width; }
int ui_get_height() { return ui_height; }
void ui_stop() { ui_running = 0; }
int ui_get_vsync() { return ui_vsync; }
int ui_get_show_stats() { return show_stats; }
int ui_get_verbose() { return ui_verbose; }
int ui_get_mouse_mode(void) { return ui_mouse_mode; }
int ui_get_upscaler_mode(void) { return (ui_scaling_mode == SCALING_MODE_SHADER) ? 1 : 0; }
void ui_set_upscaler_mode(int mode) { ui_scaling_mode = mode ? SCALING_MODE_SHADER : SCALING_MODE_LEGACY; }

int ui_get_aspect_ratio(void) { return ui_aspect_ratio; }

int ui_get_stream_res_idx(void) {
    return (ui_aspect_ratio == ASPECT_RATIO_16_9) ? ui_stream_res_16_9_idx : ui_stream_res_4_3_idx;
}

void ui_set_stream_res_idx(int idx) {
    if (ui_aspect_ratio == ASPECT_RATIO_16_9) {
        ui_stream_res_16_9_idx = (idx % 2 + 2) % 2;
    } else {
        ui_stream_res_4_3_idx = (idx % 2 + 2) % 2;
    }
}

int ui_get_stream_width(void) {
    if (ui_aspect_ratio == ASPECT_RATIO_16_9) {
        return (ui_stream_res_16_9_idx == 1) ? 1920 : 1280;
    } else {
        return (ui_stream_res_4_3_idx == 1) ? 800 : 1024;
    }
}

int ui_get_stream_height(void) {
    if (ui_aspect_ratio == ASPECT_RATIO_16_9) {
        return (ui_stream_res_16_9_idx == 1) ? 1080 : 720;
    } else {
        return (ui_stream_res_4_3_idx == 1) ? 600 : 768;
    }
}

const char* ui_get_stream_res_name(void) {
    if (ui_aspect_ratio == ASPECT_RATIO_16_9) {
        return (ui_stream_res_16_9_idx == 1) ? "1080p (1920x1080)" : "720p (1280x720)";
    } else {
        return (ui_stream_res_4_3_idx == 1) ? "800x600 (SVGA)" : "1024x768 (XGA)";
    }
}

int ui_get_scaling_mode(void) { return ui_scaling_mode; }
void ui_set_scaling_mode(int mode) { ui_scaling_mode = (mode != 0) ? SCALING_MODE_LEGACY : SCALING_MODE_SHADER; }

const char* ui_get_scaling_mode_name(void) {
    return (ui_scaling_mode == SCALING_MODE_LEGACY)
        ? "Legacy (Tiny3D Bilinear)"
        : "Shader (Adaptive CAS/Box)";
}

const char* ui_get_active_scaling_name(void) { return active_scaling_str; }
void ui_set_active_scaling_name(const char *name) {
    if (name) {
        strncpy(active_scaling_str, name, sizeof(active_scaling_str) - 1);
        active_scaling_str[sizeof(active_scaling_str) - 1] = '\0';
    }
}

static int clamp_overscan(int pct) {
    if (pct < OVERSCAN_MIN) return OVERSCAN_MIN;
    if (pct > OVERSCAN_MAX) return OVERSCAN_MAX;
    return pct;
}

/** Return horizontal overscan percentage (0..15) for the active display aspect mode. */
int ui_get_overscan_x(void) {
    return (ui_aspect_ratio == ASPECT_RATIO_16_9) ? ui_overscan_16_9_x : ui_overscan_4_3_x;
}

/** Return vertical overscan percentage (0..15) for the active display aspect mode. */
int ui_get_overscan_y(void) {
    return (ui_aspect_ratio == ASPECT_RATIO_16_9) ? ui_overscan_16_9_y : ui_overscan_4_3_y;
}

/** Set horizontal overscan percentage (clamped to OVERSCAN_MIN..OVERSCAN_MAX) for active display mode. */
void ui_set_overscan_x(int pct) {
    int v = clamp_overscan(pct);
    if (ui_aspect_ratio == ASPECT_RATIO_16_9) {
        ui_overscan_16_9_x = v;
    } else {
        ui_overscan_4_3_x = v;
    }
}

/** Set vertical overscan percentage (clamped to OVERSCAN_MIN..OVERSCAN_MAX) for active display mode. */
void ui_set_overscan_y(int pct) {
    int v = clamp_overscan(pct);
    if (ui_aspect_ratio == ASPECT_RATIO_16_9) {
        ui_overscan_16_9_y = v;
    } else {
        ui_overscan_4_3_y = v;
    }
}

/** Compute centered overscan-compensated safe rectangle in framebuffer pixels. */
void ui_get_safe_rect(int total_w, int total_h, int *out_x, int *out_y, int *out_w, int *out_h) {
    int ox = ui_get_overscan_x();
    int oy = ui_get_overscan_y();
    int sx = 0, sy = 0, sw = total_w, sh = total_h;

    if (ox > 0 && total_w > 64) {
        sw = ((total_w * (100 - ox) + 50) / 100) & ~1;
        if (sw < 64) sw = 64;
        if (sw > total_w) sw = total_w;
        sx = ((total_w - sw) / 2) & ~1;
    }
    if (oy > 0 && total_h > 64) {
        sh = ((total_h * (100 - oy) + 50) / 100) & ~1;
        if (sh < 64) sh = 64;
        if (sh > total_h) sh = total_h;
        sy = ((total_h - sh) / 2) & ~1;
    }

    if (out_x) *out_x = sx;
    if (out_y) *out_y = sy;
    if (out_w) *out_w = sw;
    if (out_h) *out_h = sh;
}

/** Recompute cached safe-area origin and 1280x720 virtual scaling factors for UI drawing. */
static void ui_update_safe_layout(void) {
    int sx = 0, sy = 0, sw = ui_width, sh = ui_height;
    ui_get_safe_rect(ui_width, ui_height, &sx, &sy, &sw, &sh);
    ui_safe_x = (float)sx;
    ui_safe_y = (float)sy;
    ui_safe_w = (float)sw;
    ui_safe_h = (float)sh;
    scale_x = ui_safe_w / 1280.0f;
    scale_y = ui_safe_h / 720.0f;
    scale_font = (scale_x < scale_y) ? scale_x : scale_y;
}

static char pairing_pin_str[16] = "";

void ui_set_pairing_pin(const char *pin) {
    if (pin) {
        strncpy(pairing_pin_str, pin, sizeof(pairing_pin_str) - 1);
        pairing_pin_str[sizeof(pairing_pin_str) - 1] = '\0';
    } else {
        pairing_pin_str[0] = '\0';
    }
}

const char* ui_get_pairing_pin(void) {
    return pairing_pin_str;
}

// App Selection State
static ps3_app_list_t current_app_list;
static int active_app_idx = 0;
static volatile int app_selection_confirmed = 0;

void ui_set_app_list(const ps3_app_list_t *list) {
    if (list) {
        memcpy(&current_app_list, list, sizeof(current_app_list));
    } else {
        memset(&current_app_list, 0, sizeof(current_app_list));
    }
    active_app_idx = 0;
    app_selection_confirmed = 0;
}

int ui_get_selected_app_id(void) {
    if (current_app_list.count > 0 && active_app_idx >= 0 && active_app_idx < current_app_list.count) {
        return current_app_list.apps[active_app_idx].id;
    }
    return -1;
}

const char* ui_get_selected_app_name(void) {
    if (current_app_list.count > 0 && active_app_idx >= 0 && active_app_idx < current_app_list.count) {
        return current_app_list.apps[active_app_idx].name;
    }
    return "";
}

int ui_is_app_selected(void) {
    return app_selection_confirmed;
}

void ui_reset_app_selection(void) {
    app_selection_confirmed = 0;
}

/** Trim leading and trailing ASCII whitespace in-place. */
static void trim_whitespace(char *s) {
    if (!s) return;
    char *start = s;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') start++;
    if (start != s) memmove(s, start, strlen(start) + 1);

    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
}

/** Case-insensitive ASCII string comparison independent of locale/POSIX headers. */
static int ascii_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

/** Synchronize cached target_ip_str and ip_octets with the currently active host. */
static void sync_active_host_ip(void) {
    if (host_count <= 0) {
        active_host_idx = 0;
        target_ip_str[0] = '\0';
        return;
    }
    if (active_host_idx < 0 || active_host_idx >= host_count) {
        active_host_idx = 0;
    }

    const char *addr = host_list[active_host_idx].address;
    snprintf(target_ip_str, sizeof(target_ip_str), "%.63s", addr);

    int o[4];
    if (sscanf(addr, "%d.%d.%d.%d", &o[0], &o[1], &o[2], &o[3]) == 4) {
        for (int i = 0; i < 4; i++) {
            if (o[i] >= 0 && o[i] <= 255) {
                ip_octets[i] = o[i];
            }
        }
    }
}

/** Refresh cached pairing-certificate badge status for all saved hosts. */
static void refresh_host_paired_flags(void) {
    for (int i = 0; i < host_count; i++) {
        host_list[i].paired = (uint8_t)hv_host_has_cert(host_list[i].address);
    }
}

/** Find host index by address (case-insensitive), or return -1 if absent. */
static int find_host_by_address(const char *address) {
    if (!address || address[0] == '\0') return -1;
    for (int i = 0; i < host_count; i++) {
        if (ascii_strcasecmp(host_list[i].address, address) == 0) {
            return i;
        }
    }
    return -1;
}

/** Format a compact display label for a host entry (e.g. "PC-Name (192.168.1.50)"). */
static void format_host_display(const ps3_host_entry_t *entry, char *out, size_t out_size) {
    if (!entry || !out || out_size == 0) return;
    if (entry->name[0] != '\0' && ascii_strcasecmp(entry->name, entry->address) != 0) {
        snprintf(out, out_size, "%s (%s)", entry->name, entry->address);
    } else {
        snprintf(out, out_size, "%s", entry->address);
    }
}

/** Add a new host entry (or select existing duplicate) and return its index, or -1 on error. */
static int add_host_entry(const char *raw_address, const char *raw_name) {
    char addr[HOST_ADDR_LEN];
    if (!raw_address) return -1;
    snprintf(addr, sizeof(addr), "%s", raw_address);
    trim_whitespace(addr);
    if (addr[0] == '\0') return -1;

    int existing = find_host_by_address(addr);
    if (existing >= 0) {
        if (raw_name && raw_name[0] != '\0') {
            snprintf(host_list[existing].name, sizeof(host_list[existing].name), "%s", raw_name);
            trim_whitespace(host_list[existing].name);
        }
        host_list[existing].paired = (uint8_t)hv_host_has_cert(host_list[existing].address);
        active_host_idx = existing;
        selected_host_idx = existing;
        sync_active_host_ip();
        return existing;
    }

    if (host_count >= MAX_HOSTS) {
        ui_push_log("Host list is full (max 16 hosts).");
        return -1;
    }

    int idx = host_count++;
    memset(&host_list[idx], 0, sizeof(host_list[idx]));
    snprintf(host_list[idx].address, sizeof(host_list[idx].address), "%s", addr);
    if (raw_name && raw_name[0] != '\0') {
        snprintf(host_list[idx].name, sizeof(host_list[idx].name), "%s", raw_name);
        trim_whitespace(host_list[idx].name);
    }
    host_list[idx].paired = (uint8_t)hv_host_has_cert(host_list[idx].address);

    active_host_idx = idx;
    selected_host_idx = idx;
    sync_active_host_ip();
    return idx;
}

/** Update an existing host's address, cleaning up stale credentials if the address changed. */
static int update_host_entry(int idx, const char *raw_address) {
    if (idx < 0 || idx >= host_count || !raw_address) return -1;

    char addr[HOST_ADDR_LEN];
    snprintf(addr, sizeof(addr), "%s", raw_address);
    trim_whitespace(addr);
    if (addr[0] == '\0') return -1;

    int dup = find_host_by_address(addr);
    if (dup >= 0 && dup != idx) {
        ui_push_log("Duplicate host address already exists in list.");
        return -1;
    }

    if (ascii_strcasecmp(host_list[idx].address, addr) != 0) {
        hv_delete_host_credentials(host_list[idx].address);
        snprintf(host_list[idx].address, sizeof(host_list[idx].address), "%s", addr);
        host_list[idx].name[0] = '\0';
        host_list[idx].paired = (uint8_t)hv_host_has_cert(host_list[idx].address);
    }
    sync_active_host_ip();
    return 0;
}

/** Delete a host entry and remove its isolated per-host keys and certificates. */
static void delete_host_entry(int idx) {
    if (idx < 0 || idx >= host_count) return;

    hv_delete_host_credentials(host_list[idx].address);

    for (int i = idx; i < host_count - 1; i++) {
        host_list[i] = host_list[i + 1];
    }
    host_count--;
    memset(&host_list[host_count], 0, sizeof(host_list[host_count]));

    if (host_count == 0) {
        active_host_idx = 0;
        selected_host_idx = 0;
    } else {
        if (active_host_idx == idx) {
            active_host_idx = (idx < host_count) ? idx : (host_count - 1);
        } else if (active_host_idx > idx) {
            active_host_idx--;
        }
        if (selected_host_idx >= host_count) {
            selected_host_idx = host_count - 1;
        }
    }

    sync_active_host_ip();
    ui_save_settings();
}

void ui_set_target_ip(const char *str) {
    if (!str || !*str) return;
    if (host_count == 0) {
        add_host_entry(str, NULL);
    } else {
        update_host_entry(active_host_idx, str);
    }
}

static void ui_set_host_label_dirty(void);

void ui_set_host_label(const char *address, const char *label) {
    if (!address || !label || label[0] == '\0') return;
    int idx = find_host_by_address(address);
    if (idx < 0) return;

    char clean_label[HOST_NAME_LEN];
    snprintf(clean_label, sizeof(clean_label), "%s", label);
    trim_whitespace(clean_label);
    if (clean_label[0] == '\0') return;

    int paired_now = hv_host_has_cert(host_list[idx].address);
    int changed = (strcmp(host_list[idx].name, clean_label) != 0);
    host_list[idx].paired = (uint8_t)paired_now;

    if (changed) {
        snprintf(host_list[idx].name, sizeof(host_list[idx].name), "%s", clean_label);
        ui_set_host_label_dirty();
    }
}

const char* ui_get_target_ip() {
    sync_active_host_ip();
    return target_ip_str;
}

/* Settings dirty tracking and deferred debounced save (prevents I/O stutter on rapid menu clicks) */
static volatile int ui_settings_dirty = 0;
static volatile u64 ui_settings_dirty_time = 0;
#define SETTINGS_DEBOUNCE_US 1500000ULL /* 1.5 seconds debounce */

static inline void mark_settings_dirty(void) {
    ui_settings_dirty_time = sysGetSystemTime();
    ui_settings_dirty = 1;
}

static void ui_set_host_label_dirty(void) {
    mark_settings_dirty();
}

void ui_flush_settings_if_dirty(void) {
    if (ui_settings_dirty) {
        ui_save_settings();
    }
}

void ui_save_settings(void) {
    ui_settings_dirty = 0;
    ui_settings_dirty_time = 0;
    
    static int dirs_created = 0;
    if (!dirs_created) {
        mkdir("/dev_hdd0/game/MNLT00001", 0700);
        mkdir(CONFIG_DIR, 0700);
        dirs_created = 1;
    }
    
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f) {
        f = fopen("config.ini", "w");
    }
    if (f) {
        sync_active_host_ip();
        fprintf(f, "# PS3-Moonlight Configuration File\n");
        fprintf(f, "host_count=%d\n", host_count);
        fprintf(f, "active_host=%d\n", active_host_idx);
        for (int i = 0; i < host_count; i++) {
            fprintf(f, "host_%d=%s\n", i, host_list[i].address);
            if (host_list[i].name[0] != '\0') {
                fprintf(f, "host_%d_name=%s\n", i, host_list[i].name);
            }
        }
        if (target_ip_str[0] != '\0') {
            fprintf(f, "host_ip=%s\n", target_ip_str);
        }
        fprintf(f, "fps=%d\n", ui_fps);
        fprintf(f, "bitrate_idx=%d\n", ui_bitrate_idx);
        fprintf(f, "mouse_mode=%d\n", ui_mouse_mode);
        fprintf(f, "vsync=%d\n", ui_vsync ? 1 : 0);
        fprintf(f, "stats=%d\n", show_stats ? 1 : 0);
        fprintf(f, "verbose=%d\n", ui_verbose ? 1 : 0);
        fprintf(f, "res_16_9=%d\n", ui_stream_res_16_9_idx);
        fprintf(f, "res_4_3=%d\n", ui_stream_res_4_3_idx);
        fprintf(f, "scaling_mode=%d\n", (ui_scaling_mode == SCALING_MODE_LEGACY) ? 1 : 0);
        fprintf(f, "overscan_16_9_x=%d\n", ui_overscan_16_9_x);
        fprintf(f, "overscan_16_9_y=%d\n", ui_overscan_16_9_y);
        fprintf(f, "overscan_4_3_x=%d\n", ui_overscan_4_3_x);
        fprintf(f, "overscan_4_3_y=%d\n", ui_overscan_4_3_y);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        NLOG("[CONFIG] Saved settings to disk (scaling_mode=%d [%s])",
             ui_scaling_mode, ui_get_scaling_mode_name());
    } else {
        NLOG("[CONFIG] ERROR: Failed to open %s or config.ini for writing!", CONFIG_PATH);
    }
}

void ui_load_settings(void) {
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) {
        f = fopen("config.ini", "r");
    }
    if (!f) {
        NLOG("[CONFIG] No config.ini found at %s or cwd, using defaults (scaling_mode=%d [%s])",
             CONFIG_PATH, ui_scaling_mode, ui_get_scaling_mode_name());
        return;
    }
    
    int explicit_scaling_mode_found = 0;
    int legacy_scaling_val = -1;
    int legacy_upscaler_val = -1;
    char loaded_addrs[MAX_HOSTS][HOST_ADDR_LEN];
    char loaded_names[MAX_HOSTS][HOST_NAME_LEN];
    char legacy_host_ip[HOST_ADDR_LEN] = {0};
    int loaded_active_host = 0;
    memset(loaded_addrs, 0, sizeof(loaded_addrs));
    memset(loaded_names, 0, sizeof(loaded_names));

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        trim_whitespace(p);
        if (*p == '#' || *p == ';' || *p == '\0') continue;

        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';

        char *key = p;
        char *v_start = eq + 1;
        trim_whitespace(key);
        trim_whitespace(v_start);
        if (key[0] == '\0' || v_start[0] == '\0') continue;

        int hidx = -1;
        int consumed = 0;
        if (sscanf(key, "host_%d_name%n", &hidx, &consumed) == 1 && key[consumed] == '\0') {
            if (hidx >= 0 && hidx < MAX_HOSTS) {
                snprintf(loaded_names[hidx], sizeof(loaded_names[hidx]), "%s", v_start);
            }
        } else if (sscanf(key, "host_%d%n", &hidx, &consumed) == 1 && key[consumed] == '\0') {
            if (hidx >= 0 && hidx < MAX_HOSTS) {
                snprintf(loaded_addrs[hidx], sizeof(loaded_addrs[hidx]), "%s", v_start);
            }
        } else if (strcmp(key, "active_host") == 0) {
            loaded_active_host = atoi(v_start);
        } else if (strcmp(key, "host_ip") == 0 || strcmp(key, "ip") == 0) {
            snprintf(legacy_host_ip, sizeof(legacy_host_ip), "%s", v_start);
        } else if (strcmp(key, "fps") == 0) {
            int v = atoi(v_start);
            if (v == 30 || v == 60) ui_fps = v;
        } else if (strcmp(key, "bitrate_idx") == 0) {
            int v = atoi(v_start);
            if (v >= 0 && v < NUM_BITRATE_OPTIONS) ui_bitrate_idx = v;
        } else if (strcmp(key, "mouse_mode") == 0) {
            int v = atoi(v_start);
            if (v == 0 || v == 1) ui_mouse_mode = v;
        } else if (strcmp(key, "vsync") == 0) {
            ui_vsync = (atoi(v_start) != 0);
        } else if (strcmp(key, "stats") == 0) {
            show_stats = (atoi(v_start) != 0);
        } else if (strcmp(key, "verbose") == 0) {
            ui_verbose = (atoi(v_start) != 0);
        } else if (strcmp(key, "res_16_9") == 0) {
            int v = atoi(v_start);
            ui_stream_res_16_9_idx = (v == 1) ? 1 : 0;
        } else if (strcmp(key, "res_4_3") == 0) {
            int v = atoi(v_start);
            ui_stream_res_4_3_idx = (v == 1) ? 1 : 0;
        } else if (strcmp(key, "scaling_mode") == 0) {
            int v = atoi(v_start);
            ui_scaling_mode = (v != 0) ? SCALING_MODE_LEGACY : SCALING_MODE_SHADER;
            explicit_scaling_mode_found = 1;
        } else if (strcmp(key, "overscan_16_9_x") == 0) {
            ui_overscan_16_9_x = clamp_overscan(atoi(v_start));
        } else if (strcmp(key, "overscan_16_9_y") == 0) {
            ui_overscan_16_9_y = clamp_overscan(atoi(v_start));
        } else if (strcmp(key, "overscan_4_3_x") == 0) {
            ui_overscan_4_3_x = clamp_overscan(atoi(v_start));
        } else if (strcmp(key, "overscan_4_3_y") == 0) {
            ui_overscan_4_3_y = clamp_overscan(atoi(v_start));
        } else if (strcmp(key, "scaling") == 0) {
            legacy_scaling_val = atoi(v_start);
        } else if (strcmp(key, "upscaler") == 0) {
            legacy_upscaler_val = atoi(v_start);
        }
    }
    fclose(f);

    host_count = 0;
    memset(host_list, 0, sizeof(host_list));
    int mapped_active = 0;
    for (int i = 0; i < MAX_HOSTS; i++) {
        if (loaded_addrs[i][0] != '\0') {
            int inserted = add_host_entry(loaded_addrs[i], loaded_names[i]);
            if (inserted >= 0 && i == loaded_active_host) {
                mapped_active = inserted;
            }
        }
    }
    if (host_count == 0 && legacy_host_ip[0] != '\0') {
        add_host_entry(legacy_host_ip, NULL);
        mapped_active = 0;
    }
    if (host_count > 0) {
        active_host_idx = (mapped_active >= 0 && mapped_active < host_count) ? mapped_active : 0;
        selected_host_idx = active_host_idx;
        refresh_host_paired_flags();
    }
    sync_active_host_ip();
    
    // Fallback logic for legacy keys ONLY IF modern "scaling_mode" was NOT explicitly in config:
    if (!explicit_scaling_mode_found) {
        if (legacy_scaling_val >= 0) {
            // Old 4-mode build: 0=CAS, 1=Box, 2=Direct (all shaders), 3=Legacy Tiny3D
            ui_scaling_mode = (legacy_scaling_val == 3) ? SCALING_MODE_LEGACY : SCALING_MODE_SHADER;
            NLOG("[CONFIG] Migrated legacy 'scaling=%d' -> scaling_mode=%d (%s)",
                 legacy_scaling_val, ui_scaling_mode, ui_get_scaling_mode_name());
        } else if (legacy_upscaler_val >= 0) {
            // Original PSL1GHT build: 0=Legacy Bilinear, 1=CAS PoC
            ui_scaling_mode = (legacy_upscaler_val != 0) ? SCALING_MODE_SHADER : SCALING_MODE_LEGACY;
            NLOG("[CONFIG] Migrated legacy 'upscaler=%d' -> scaling_mode=%d (%s)",
                 legacy_upscaler_val, ui_scaling_mode, ui_get_scaling_mode_name());
        }
    }
    
    NLOG("[CONFIG] Final active scaling_mode=%d (%s)", ui_scaling_mode, ui_get_scaling_mode_name());
}

static void ascii_to_utf16(u16 *dst, const char *src, int max_len) {
    int i = 0;
    while (src && src[i] && i < max_len - 1) {
        dst[i] = (u16)(unsigned char)src[i];
        i++;
    }
    dst[i] = 0;
}

static void utf16_to_ascii(char *dst, const u16 *src, int max_len) {
    int i = 0;
    while (src && src[i] && i < max_len - 1) {
        dst[i] = (char)(src[i] & 0xFF);
        i++;
    }
    dst[i] = 0;
}

enum {
    OSK_ACTION_ADD_HOST = 0,
    OSK_ACTION_EDIT_HOST = 1
};

static int osk_action = OSK_ACTION_ADD_HOST;
static int osk_target_host_idx = -1;

static void ui_osk_callback(u64 status, u64 param, void *usrdata) {
    (void)param;
    (void)usrdata;
    if (status == SYSUTIL_OSK_LOADED) {
        ui_push_log("OSK: Virtual keyboard opened");
    } else if (status == SYSUTIL_OSK_DONE) {
        oskCallbackReturnParam ret_param;
        memset(&ret_param, 0, sizeof(ret_param));
        ret_param.str = osk_output;
        ret_param.len = 64;
        oskUnloadAsync(&ret_param);
        
        if (ret_param.res == OSK_OK) {
            char entered_text[64];
            utf16_to_ascii(entered_text, osk_output, sizeof(entered_text));
            trim_whitespace(entered_text);

            if (entered_text[0] == '\0') {
                ui_push_log("Host address cannot be empty.");
            } else if (osk_action == OSK_ACTION_EDIT_HOST &&
                       osk_target_host_idx >= 0 && osk_target_host_idx < host_count) {
                if (update_host_entry(osk_target_host_idx, entered_text) == 0) {
                    ui_save_settings();
                    char log_msg[96];
                    snprintf(log_msg, sizeof(log_msg), "Host updated: %s", entered_text);
                    ui_push_log(log_msg);
                }
            } else {
                int idx = add_host_entry(entered_text, NULL);
                if (idx >= 0) {
                    ui_save_settings();
                    char log_msg[96];
                    snprintf(log_msg, sizeof(log_msg), "Host saved: %s", host_list[idx].address);
                    ui_push_log(log_msg);
                }
            }
        } else {
            ui_push_log("OSK: Finished");
        }
    } else if (status == SYSUTIL_OSK_INPUT_CANCELED) {
        oskCallbackReturnParam ret_param;
        memset(&ret_param, 0, sizeof(ret_param));
        oskUnloadAsync(&ret_param);
        ui_push_log("OSK: Virtual keyboard canceled");
    } else if (status == SYSUTIL_OSK_UNLOADED) {
        if (osk_container_created) {
            sysMemContainerDestroy(osk_container);
            osk_container_created = 0;
        }
        osk_active = 0;
        ui_push_log("OSK: Virtual keyboard closed");
    }
}

static void ui_open_osk_host(int action, int host_idx) {
    if (osk_active) return;
    if (action == OSK_ACTION_ADD_HOST && host_count >= MAX_HOSTS) {
        ui_push_log("Host list is full (max 16 hosts).");
        return;
    }
    if (action == OSK_ACTION_EDIT_HOST && (host_idx < 0 || host_idx >= host_count)) {
        return;
    }

    // Allocate 4MB memory container required by GameOS OSK service
    if (sysMemContainerCreate(&osk_container, 4 * 1024 * 1024) != 0) {
        ui_push_log("OSK Error: Memory container allocation failed");
        return;
    }
    osk_container_created = 1;
    osk_active = 1;
    osk_action = action;
    osk_target_host_idx = host_idx;
    
    oskParam param;
    memset(&param, 0, sizeof(oskParam));
    param.allowedPanels = OSK_PANEL_TYPE_DEFAULT | OSK_PANEL_TYPE_ALPHABET | 
                          OSK_PANEL_TYPE_NUMERAL | OSK_PANEL_TYPE_URL | OSK_PANEL_TYPE_LATIN;
    param.firstViewPanel = OSK_PANEL_TYPE_URL;
    param.controlPoint.x = 0.0f;
    param.controlPoint.y = 0.0f;
    param.prohibitFlags = 0;

    if (action == OSK_ACTION_EDIT_HOST) {
        ascii_to_utf16(osk_title, "Edit Sunshine Host IP / Hostname", 64);
        ascii_to_utf16(osk_initial, host_list[host_idx].address, 64);
    } else {
        ascii_to_utf16(osk_title, "Add Sunshine Host IP / Hostname", 64);
        ascii_to_utf16(osk_initial, "", 64);
    }

    oskInputFieldInfo input_info;
    memset(&input_info, 0, sizeof(oskInputFieldInfo));
    input_info.message = osk_title;
    input_info.startText = osk_initial;
    input_info.maxLength = 63;

    oskSetKeyLayoutOption(OSK_10KEY_PANEL | OSK_FULLKEY_PANEL);
    oskSetInitialInputDevice(OSK_DEVICE_PAD);

    if (oskLoadAsync(osk_container, &param, &input_info) != 0) {
        ui_push_log("OSK Error: oskLoadAsync failed");
        sysMemContainerDestroy(osk_container);
        osk_container_created = 0;
        osk_active = 0;
    }
}

void ui_open_osk(void) {
    if (host_count > 0) {
        ui_open_osk_host(OSK_ACTION_EDIT_HOST, active_host_idx);
    } else {
        ui_open_osk_host(OSK_ACTION_ADD_HOST, -1);
    }
}

// Native PS3 Message Dialog (Exit & Host Deletion Confirmation Pop-ups)
enum {
    MSG_ACTION_EXIT_XMB = 0,
    MSG_ACTION_DELETE_HOST = 1
};

static volatile int msg_dialog_active = 0;
static int msg_dialog_action = MSG_ACTION_EXIT_XMB;
static int msg_delete_host_idx = -1;
static char msg_dialog_text[192] = "";

static void ui_msg_dialog_callback(msgButton button, void *usrData) {
    (void)usrData;
    msgDialogClose(0.0f);
    msg_dialog_active = 0;
    if (msg_dialog_action == MSG_ACTION_DELETE_HOST) {
        if (button == MSG_DIALOG_BTN_YES &&
            msg_delete_host_idx >= 0 && msg_delete_host_idx < host_count) {
            char removed_addr[HOST_ADDR_LEN];
            snprintf(removed_addr, sizeof(removed_addr), "%s", host_list[msg_delete_host_idx].address);
            delete_host_entry(msg_delete_host_idx);
            char log_msg[128];
            snprintf(log_msg, sizeof(log_msg), "Deleted host & certs: %s", removed_addr);
            ui_push_log(log_msg);
        } else {
            ui_push_log("Host deletion canceled.");
        }
        msg_delete_host_idx = -1;
    } else {
        if (button == MSG_DIALOG_BTN_YES) {
            ui_push_log("Exit confirmed by user. Quitting to PS3 XMB...");
            ui_stop();
        } else {
            ui_push_log("Exit canceled.");
        }
    }
}

void ui_open_exit_dialog(void) {
    if (msg_dialog_active || osk_active) return;
    msg_dialog_active = 1;
    msg_dialog_action = MSG_ACTION_EXIT_XMB;
    msgDialogOpen2(MSG_DIALOG_NORMAL | MSG_DIALOG_BTN_TYPE_YESNO | MSG_DIALOG_DEFAULT_CURSOR_NO,
                   "Do you want to quit Moonlight and return to the PS3 XMB?",
                   ui_msg_dialog_callback, NULL, NULL);
}

static void ui_open_delete_host_dialog(int host_idx) {
    if (msg_dialog_active || osk_active) return;
    if (host_idx < 0 || host_idx >= host_count) return;

    char label[140];
    format_host_display(&host_list[host_idx], label, sizeof(label));
    snprintf(msg_dialog_text, sizeof(msg_dialog_text),
             "Delete host '%s' and its pairing certificates?", label);

    msg_dialog_active = 1;
    msg_dialog_action = MSG_ACTION_DELETE_HOST;
    msg_delete_host_idx = host_idx;
    msgDialogOpen2(MSG_DIALOG_NORMAL | MSG_DIALOG_BTN_TYPE_YESNO | MSG_DIALOG_DEFAULT_CURSOR_NO,
                   msg_dialog_text,
                   ui_msg_dialog_callback, NULL, NULL);
}

static void ui_loop(void *arg);

#define MAX_LOG_LINES 25
#define MAX_LOG_WIDTH 100

static char log_buffer[MAX_LOG_LINES][MAX_LOG_WIDTH];
static int log_count = 0;
static sys_mutex_t log_mutex;
static int log_mutex_initialized = 0;

// Simple 8x8 font bitmap (MSX style) - subset (32-127)
// This is a minimal fallback to avoid external dependencies
static const unsigned char font_8x8_basic[96][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // space
    {0x18,0x3c,0x3c,0x18,0x18,0x00,0x18,0x00}, // !
    {0x6c,0x6c,0x6c,0x00,0x00,0x00,0x00,0x00}, // "
    {0x6c,0x6c,0xfe,0x6c,0xfe,0x6c,0x6c,0x00}, // #
    {0x18,0x3e,0x60,0x3c,0x06,0x7c,0x18,0x00}, // $
    {0x00,0xc6,0xcc,0x18,0x30,0x66,0xc6,0x00}, // %
    {0x38,0x6c,0x38,0x76,0xdc,0xcc,0x76,0x00}, // &
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, // '
    {0x0c,0x18,0x30,0x30,0x30,0x18,0x0c,0x00}, // (
    {0x30,0x18,0x0c,0x0c,0x0c,0x18,0x30,0x00}, // )
    {0x00,0x66,0x3c,0xff,0x3c,0x66,0x00,0x00}, // *
    {0x00,0x18,0x18,0x7e,0x18,0x18,0x00,0x00}, // +
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, // ,
    {0x00,0x00,0x00,0xfe,0x00,0x00,0x00,0x00}, // -
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, // .
    {0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x00}, // /
    {0x3c,0x66,0x6e,0x7e,0x76,0x66,0x3c,0x00}, // 0
    {0x18,0x38,0x18,0x18,0x18,0x18,0x3c,0x00}, // 1
    {0x3c,0x66,0x06,0x0c,0x18,0x30,0x7e,0x00}, // 2
    {0x3c,0x66,0x06,0x1c,0x06,0x66,0x3c,0x00}, // 3
    {0x0c,0x1c,0x3c,0x6c,0xfe,0x0c,0x0c,0x00}, // 4
    {0x7e,0x60,0x7c,0x06,0x06,0x66,0x3c,0x00}, // 5
    {0x1c,0x30,0x60,0x7c,0x66,0x66,0x3c,0x00}, // 6
    {0x7e,0x06,0x0c,0x18,0x30,0x30,0x30,0x00}, // 7
    {0x3c,0x66,0x66,0x3c,0x66,0x66,0x3c,0x00}, // 8
    {0x3c,0x66,0x66,0x3e,0x06,0x0c,0x38,0x00}, // 9
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, // :
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, // ;
    {0x0c,0x18,0x30,0x60,0x30,0x18,0x0c,0x00}, // <
    {0x00,0x00,0x7e,0x00,0x7e,0x00,0x00,0x00}, // =
    {0x30,0x18,0x0c,0x06,0x0c,0x18,0x30,0x00}, // >
    {0x3c,0x66,0x06,0x0c,0x18,0x00,0x18,0x00}, // ?
    {0x3c,0x66,0x6e,0x6e,0x60,0x3e,0x00,0x00}, // @
    {0x18,0x3c,0x66,0x66,0x7e,0x66,0x66,0x00}, // A
    {0x7c,0x66,0x66,0x7c,0x66,0x66,0x7c,0x00}, // B
    {0x3c,0x66,0x60,0x60,0x60,0x66,0x3c,0x00}, // C
    {0x78,0x6c,0x66,0x66,0x66,0x6c,0x78,0x00}, // D
    {0x7e,0x60,0x60,0x7c,0x60,0x60,0x7e,0x00}, // E
    {0x7e,0x60,0x60,0x7c,0x60,0x60,0x60,0x00}, // F
    {0x3c,0x66,0x60,0x6e,0x66,0x66,0x3c,0x00}, // G
    {0x66,0x66,0x66,0x7e,0x66,0x66,0x66,0x00}, // H
    {0x3c,0x18,0x18,0x18,0x18,0x18,0x3c,0x00}, // I
    {0x1e,0x0c,0x0c,0x0c,0x0c,0x6c,0x38,0x00}, // J
    {0x66,0x6c,0x78,0x70,0x78,0x6c,0x66,0x00}, // K
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7e,0x00}, // L
    {0x63,0x77,0x7f,0x6b,0x63,0x63,0x63,0x00}, // M
    {0x66,0x66,0x76,0x7e,0x6e,0x66,0x66,0x00}, // N
    {0x3c,0x66,0x66,0x66,0x66,0x66,0x3c,0x00}, // O
    {0x7c,0x66,0x66,0x7c,0x60,0x60,0x60,0x00}, // P
    {0x3c,0x66,0x66,0x66,0x66,0x3c,0x0e,0x02}, // Q
    {0x7c,0x66,0x66,0x7c,0x78,0x6c,0x66,0x00}, // R
    {0x3c,0x66,0x30,0x18,0x0c,0x66,0x3c,0x00}, // S
    {0x7e,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, // T
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3c,0x00}, // U
    {0x66,0x66,0x66,0x66,0x66,0x3c,0x18,0x00}, // V
    {0x63,0x63,0x63,0x6b,0x7f,0x77,0x63,0x00}, // W
    {0x66,0x66,0x3c,0x18,0x3c,0x66,0x66,0x00}, // X
    {0x66,0x66,0x66,0x3c,0x18,0x18,0x18,0x00}, // Y
    {0x7e,0x06,0x0c,0x18,0x30,0x60,0x7e,0x00}, // Z
    {0x3c,0x30,0x30,0x30,0x30,0x30,0x3c,0x00}, // [
    {0x80,0x40,0x20,0x10,0x08,0x04,0x02,0x00}, // backslash
    {0x3c,0x0c,0x0c,0x0c,0x0c,0x0c,0x3c,0x00}, // ]
    {0x10,0x38,0x6c,0xc6,0x00,0x00,0x00,0x00}, // ^
    {0x00,0x00,0x00,0x00,0x00,0x00,0xff,0x00}, // _
    {0x30,0x18,0x0c,0x00,0x00,0x00,0x00,0x00}, // `
    {0x00,0x00,0x3c,0x06,0x3e,0x66,0x3e,0x00}, // a
    {0x60,0x60,0x7c,0x66,0x66,0x66,0x7c,0x00}, // b
    {0x00,0x00,0x3c,0x60,0x60,0x66,0x3c,0x00}, // c
    {0x06,0x06,0x3e,0x66,0x66,0x66,0x3e,0x00}, // d
    {0x00,0x00,0x3c,0x66,0x7e,0x60,0x3c,0x00}, // e
    {0x1c,0x30,0x7c,0x30,0x30,0x30,0x30,0x00}, // f
    {0x00,0x00,0x3e,0x66,0x66,0x3e,0x06,0x3c}, // g
    {0x60,0x60,0x7c,0x66,0x66,0x66,0x66,0x00}, // h
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3c,0x00}, // i
    {0x06,0x00,0x1e,0x06,0x06,0x66,0x3c,0x00}, // j
    {0x60,0x60,0x66,0x6c,0x78,0x6c,0x66,0x00}, // k
    {0x30,0x30,0x30,0x30,0x30,0x30,0x1c,0x00}, // l
    {0x00,0x00,0x66,0x7f,0x7f,0x6b,0x63,0x00}, // m
    {0x00,0x00,0x7c,0x66,0x66,0x66,0x66,0x00}, // n
    {0x00,0x00,0x3c,0x66,0x66,0x66,0x3c,0x00}, // o
    {0x00,0x00,0x7c,0x66,0x66,0x7c,0x60,0x60}, // p
    {0x00,0x00,0x3e,0x66,0x66,0x3e,0x06,0x06}, // q
    {0x00,0x00,0x7c,0x66,0x60,0x60,0x60,0x00}, // r
    {0x00,0x00,0x3e,0x60,0x3c,0x06,0x7c,0x00}, // s
    {0x30,0x30,0x7c,0x30,0x30,0x30,0x1c,0x00}, // t
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3e,0x00}, // u
    {0x00,0x00,0x66,0x66,0x66,0x3c,0x18,0x00}, // v
    {0x00,0x00,0x63,0x6b,0x7f,0x7f,0x36,0x00}, // w
    {0x00,0x00,0x66,0x3c,0x18,0x3c,0x66,0x00}, // x
    {0x00,0x00,0x66,0x66,0x66,0x3e,0x06,0x3c}, // y
    {0x00,0x00,0x7e,0x0c,0x18,0x30,0x7e,0x00}, // z
    {0x0c,0x18,0x18,0x70,0x18,0x18,0x0c,0x00}, // {
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, // |
    {0x30,0x18,0x18,0x0e,0x18,0x18,0x30,0x00}, // }
    {0x00,0x00,0x4c,0xb2,0x00,0x00,0x00,0x00}, // ~
};

static void * texture_mem = NULL;

void ui_init(int width, int height, int is_4_3) {
    ui_width = (width > 0) ? width : 1280;
    ui_height = (height > 0) ? height : 720;
    ui_display_is_4_3 = is_4_3;
    ui_aspect_ratio = is_4_3 ? ASPECT_RATIO_4_3 : ASPECT_RATIO_16_9;
    ui_update_safe_layout();

    sys_mutex_attr_t attr;
    sysMutexAttrInitialize(attr);
    if (sysMutexCreate(&log_mutex, &attr) == 0) {
        log_mutex_initialized = 1;
    }

    // Load persisted Host IP and stream settings from HDD
    ui_load_settings();
    // Enforce detected hardware display aspect ratio and refresh safe layout with loaded overscan
    ui_aspect_ratio = ui_display_is_4_3 ? ASPECT_RATIO_4_3 : ASPECT_RATIO_16_9;
    ui_update_safe_layout();
    char cfg_log[128];
    if (host_count > 0) {
        snprintf(cfg_log, sizeof(cfg_log), "Config: %d host(s), active [%.63s]", host_count, target_ip_str);
    } else {
        snprintf(cfg_log, sizeof(cfg_log), "Config: No hosts configured yet");
    }
    ui_push_log(cfg_log);

    // Register sysutil callback on slot 1 for OSK keyboard lifecycle
    sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT1, ui_osk_callback, NULL);

    if (sysThreadCreate(&ui_thread, ui_loop, 0, 500, 0x10000,
                        THREAD_JOINABLE, "UI Thread") == 0) {
        ui_thread_started = 1;
    } else {
        ui_running = 0;
    }
}

void ui_push_log(const char *msg) {
    if (!msg) return;
    if (log_mutex_initialized) sysMutexLock(log_mutex, 0);
    if (log_count < MAX_LOG_LINES) {
        strncpy(log_buffer[log_count], msg, MAX_LOG_WIDTH - 1);
        log_buffer[log_count][MAX_LOG_WIDTH - 1] = '\0';
        log_count++;
    } else {
        // Shift buffer
        for (int i = 0; i < MAX_LOG_LINES - 1; i++) {
            memcpy(log_buffer[i], log_buffer[i + 1], MAX_LOG_WIDTH);
        }
        strncpy(log_buffer[MAX_LOG_LINES - 1], msg, MAX_LOG_WIDTH - 1);
        log_buffer[MAX_LOG_LINES - 1][MAX_LOG_WIDTH - 1] = '\0';
    }
    if (log_mutex_initialized) sysMutexUnlock(log_mutex);
}

static void draw_background_gradient() {
    float x0 = ui_safe_x;
    float y0 = ui_safe_y;
    float x1 = ui_safe_x + ui_safe_w;
    float y_split = ui_safe_y + (ui_safe_h * 0.72f);

    // 1. Base Dark Gray Background (#303030 to #242424) inside overscan safe area
    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
    tiny3d_VertexPos(x0, y0, 65535);
    tiny3d_VertexFcolor(0.188f, 0.188f, 0.188f, 1.0f); // #303030
    tiny3d_VertexPos(x1, y0, 65535);
    tiny3d_VertexFcolor(0.188f, 0.188f, 0.188f, 1.0f);
    tiny3d_VertexPos(x0, y_split, 65535);
    tiny3d_VertexFcolor(0.141f, 0.141f, 0.141f, 1.0f); // #242424
    tiny3d_VertexPos(x1, y_split, 65535);
    tiny3d_VertexFcolor(0.141f, 0.141f, 0.141f, 1.0f);
    tiny3d_End();

    // 2. Titlebar Header Bar (#3F51B5 Material Indigo Blue)
    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
    tiny3d_VertexPos(x0, y0, 65535);
    tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f); // #3F51B5
    tiny3d_VertexPos(x1, y0, 65535);
    tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
    tiny3d_VertexPos(x0, UY(64), 65535);
    tiny3d_VertexFcolor(0.200f, 0.260f, 0.620f, 1.0f);
    tiny3d_VertexPos(x1, UY(64), 65535);
    tiny3d_VertexFcolor(0.200f, 0.260f, 0.620f, 1.0f);
    tiny3d_End();

    // 3. Titlebar Bottom Accent Line (#1A237E Deep Indigo)
    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
    tiny3d_VertexPos(x0, UY(64), 65535);
    tiny3d_VertexFcolor(0.102f, 0.137f, 0.494f, 1.0f);
    tiny3d_VertexPos(x1, UY(64), 65535);
    tiny3d_VertexFcolor(0.102f, 0.137f, 0.494f, 1.0f);
    tiny3d_VertexPos(x0, UY(67), 65535);
    tiny3d_VertexFcolor(0.102f, 0.137f, 0.494f, 1.0f);
    tiny3d_VertexPos(x1, UY(67), 65535);
    tiny3d_VertexFcolor(0.102f, 0.137f, 0.494f, 1.0f);
    tiny3d_End();
}

/** Draw a Material Dark selection card with a pink left accent bar for list menus. */
static void draw_list_selection_card(float x0, float x1, float row_y, float row_h) {
    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
    tiny3d_VertexPos(x0, row_y, 65535);
    tiny3d_VertexFcolor(0.16f, 0.16f, 0.16f, 0.95f);
    tiny3d_VertexPos(x1, row_y, 65535);
    tiny3d_VertexFcolor(0.16f, 0.16f, 0.16f, 0.95f);
    tiny3d_VertexPos(x0, row_y + row_h, 65535);
    tiny3d_VertexFcolor(0.16f, 0.16f, 0.16f, 0.95f);
    tiny3d_VertexPos(x1, row_y + row_h, 65535);
    tiny3d_VertexFcolor(0.16f, 0.16f, 0.16f, 0.95f);
    tiny3d_End();

    // Left Accent Line (#FF82B1)
    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
    tiny3d_VertexPos(x0, row_y, 65535);
    tiny3d_VertexFcolor(1.0f, 0.51f, 0.69f, 1.0f);
    tiny3d_VertexPos(x0 + SX(4), row_y, 65535);
    tiny3d_VertexFcolor(1.0f, 0.51f, 0.69f, 1.0f);
    tiny3d_VertexPos(x0, row_y + row_h, 65535);
    tiny3d_VertexFcolor(1.0f, 0.51f, 0.69f, 1.0f);
    tiny3d_VertexPos(x0 + SX(4), row_y + row_h, 65535);
    tiny3d_VertexFcolor(1.0f, 0.51f, 0.69f, 1.0f);
    tiny3d_End();
}

// FreeType font engine state
static FT_Library ft_library = NULL;
static FT_Face ft_face = NULL;
static int font_is_ttf = 0;

static void render_ps_button_glyph(u8 chr, u8 *bitmap, short *w, short *h, short *y_correction) {
    *w = 26;
    *h = 28;
    *y_correction = 2; // Aligned with baseline
    
    float cx = 13.0f;
    float cy = 14.0f;
    float r_outer = 11.5f;
    float r_inner = 9.5f;
    
    for (int y = 0; y < 28; y++) {
        for (int x = 0; x < 26; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float d = sqrtf(dx * dx + dy * dy);
            float alpha = 0.0f;
            
            if (chr == 1) {
                // Cross (✕) Button Badge
                if (d <= r_outer && d >= r_inner) {
                    float edge = (d > r_outer - 0.75f) ? (r_outer - d) / 0.75f : ((d < r_inner + 0.75f) ? (d - r_inner) / 0.75f : 1.0f);
                    if (edge > 0.0f) alpha = fmaxf(alpha, edge * 220.0f);
                }
                if (d < r_inner - 0.8f) {
                    float dist_d1 = fabsf(dx - dy) / 1.4142f;
                    float dist_d2 = fabsf(dx + dy) / 1.4142f;
                    float line_dist = fminf(dist_d1, dist_d2);
                    if (line_dist < 1.6f && d < 6.5f) {
                        float cross_alpha = (line_dist < 0.9f) ? 1.0f : (1.6f - line_dist) / 0.7f;
                        alpha = fmaxf(alpha, cross_alpha * 255.0f);
                    }
                }
            } else if (chr == 2) {
                // Circle (◯) Button Badge
                if (d <= r_outer && d >= r_inner) {
                    float edge = (d > r_outer - 0.75f) ? (r_outer - d) / 0.75f : ((d < r_inner + 0.75f) ? (d - r_inner) / 0.75f : 1.0f);
                    if (edge > 0.0f) alpha = fmaxf(alpha, edge * 220.0f);
                }
                float ir = 5.2f;
                float dist_ir = fabsf(d - ir);
                if (dist_ir < 1.6f) {
                    float ring_alpha = (dist_ir < 0.9f) ? 1.0f : (1.6f - dist_ir) / 0.7f;
                    alpha = fmaxf(alpha, ring_alpha * 255.0f);
                }
            } else if (chr == 3) {
                // Triangle (△) Button Badge
                if (d <= r_outer && d >= r_inner) {
                    float edge = (d > r_outer - 0.75f) ? (r_outer - d) / 0.75f : ((d < r_inner + 0.75f) ? (d - r_inner) / 0.75f : 1.0f);
                    if (edge > 0.0f) alpha = fmaxf(alpha, edge * 220.0f);
                }
                float ty = dy + 1.0f;
                float dist_bottom = fabsf(ty - 4.0f);
                float dist_left = fabsf(dx * 0.866f + ty * 0.5f + 1.5f);
                float dist_right = fabsf(-dx * 0.866f + ty * 0.5f + 1.5f);
                if (ty <= 4.2f && ty >= -5.5f && fabsf(dx) <= (ty + 5.5f) * 0.65f + 1.2f) {
                    float tri_dist = fminf(dist_bottom, fminf(dist_left, dist_right));
                    if (tri_dist < 1.5f) {
                        float tri_alpha = (tri_dist < 0.8f) ? 1.0f : (1.5f - tri_dist) / 0.7f;
                        alpha = fmaxf(alpha, tri_alpha * 255.0f);
                    }
                }
            } else if (chr == 4) {
                // Square (◻) Button Badge
                if (d <= r_outer && d >= r_inner) {
                    float edge = (d > r_outer - 0.75f) ? (r_outer - d) / 0.75f : ((d < r_inner + 0.75f) ? (d - r_inner) / 0.75f : 1.0f);
                    if (edge > 0.0f) alpha = fmaxf(alpha, edge * 220.0f);
                }
                float max_d = fmaxf(fabsf(dx), fabsf(dy));
                float sq_dist = fabsf(max_d - 4.8f);
                if (sq_dist < 1.5f && max_d <= 5.5f) {
                    float sq_alpha = (sq_dist < 0.8f) ? 1.0f : (1.5f - sq_dist) / 0.7f;
                    alpha = fmaxf(alpha, sq_alpha * 255.0f);
                }
            } else if (chr == 5) {
                // D-Pad Up/Down (↕) Icon
                if (fabsf(dx) <= 2.2f && fabsf(dy) <= 8.5f) {
                    alpha = 240.0f;
                }
                if (dy < -2.0f && dy >= -9.5f) {
                    float arrow_w = (dy + 9.5f) * 0.9f;
                    if (fabsf(dx) <= arrow_w + 0.8f) {
                        alpha = 255.0f;
                    }
                }
                if (dy > 2.0f && dy <= 9.5f) {
                    float arrow_w = (9.5f - dy) * 0.9f;
                    if (fabsf(dx) <= arrow_w + 0.8f) {
                        alpha = 255.0f;
                    }
                }
            } else if (chr == 6) {
                // Heart (♥) Symbol
                float d_left = sqrtf((dx + 4.0f) * (dx + 4.0f) + (dy + 2.5f) * (dy + 2.5f));
                float d_right = sqrtf((dx - 4.0f) * (dx - 4.0f) + (dy + 2.5f) * (dy + 2.5f));
                if (d_left <= 4.8f) {
                    float edge = (d_left > 4.0f) ? (4.8f - d_left) / 0.8f : 1.0f;
                    alpha = fmaxf(alpha, edge * 255.0f);
                }
                if (d_right <= 4.8f) {
                    float edge = (d_right > 4.0f) ? (4.8f - d_right) / 0.8f : 1.0f;
                    alpha = fmaxf(alpha, edge * 255.0f);
                }
                if (dy >= -2.5f && dy <= 8.5f) {
                    float max_w = (8.5f - dy) * 0.77f;
                    if (fabsf(dx) <= max_w + 0.8f) {
                        float edge = (fabsf(dx) > max_w) ? (max_w + 0.8f - fabsf(dx)) / 0.8f : 1.0f;
                        alpha = fmaxf(alpha, edge * 255.0f);
                    }
                }
            }
            
            if (alpha > 255.0f) alpha = 255.0f;
            bitmap[y * 32 + x] = (u8)alpha;
        }
    }
}

static void ttf_render_callback(u8 chr, u8 *bitmap, short *w, short *h, short *y_correction) {
    memset(bitmap, 0, 32 * 32);
    *w = 0;
    *h = 0;
    *y_correction = 0;
    
    // Check for Custom Glyph slots (1: Cross, 2: Circle, 3: Triangle, 4: Square, 5: D-Pad, 6: Heart)
    if (chr >= 1 && chr <= 6) {
        render_ps_button_glyph(chr, bitmap, w, h, y_correction);
        return;
    }
    
    if (!ft_face) return;
    
    // Custom spacing for space character
    if (chr == ' ') {
        *w = 10;
        *h = 1;
        *y_correction = 0;
        return;
    }
    
    FT_UInt glyph_index = FT_Get_Char_Index(ft_face, (FT_ULong)chr);
    if (glyph_index == 0) return;
    
    if (FT_Load_Glyph(ft_face, glyph_index, FT_LOAD_DEFAULT)) return;
    if (FT_Render_Glyph(ft_face->glyph, FT_RENDER_MODE_NORMAL)) return;
    
    FT_GlyphSlot slot = ft_face->glyph;
    int bw = slot->bitmap.width;
    int bh = slot->bitmap.rows;
    if (bw > 32) bw = 32;
    if (bh > 32) bh = 32;
    
    *w = (short)(slot->advance.x >> 6);
    if (*w <= 0) *w = (short)(bw + 2);
    *h = (short)bh;
    *y_correction = (short)(26 - slot->bitmap_top);
    if (*y_correction < 0) *y_correction = 0;
    
    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            u8 val = slot->bitmap.buffer[y * slot->bitmap.pitch + x];
            bitmap[y * 32 + x] = val;
        }
    }
}

static void ui_init_fonts() {
    ResetFont();
    font_is_ttf = 0;
    
    // PlayStation 3 internal system fonts (ordered by preference)
    static const char *font_candidates[] = {
        "/dev_flash/data/font/SCE-PS3-RD-R-LATIN.TTF",
        "/dev_flash/data/font/SCE-PS3-SR-R-LATIN.TTF",
        "/dev_flash/data/font/SCE-PS3-VR-R-LATIN.TTF",
        "/dev_flash/data/font/SCE-PS3-DH-R-CGB.TTF",
        NULL
    };
    
    if (FT_Init_FreeType(&ft_library) == 0) {
        for (int i = 0; font_candidates[i] != NULL; i++) {
            if (FT_New_Face(ft_library, font_candidates[i], 0, &ft_face) == 0) {
                FT_Set_Pixel_Sizes(ft_face, 0, 30);
                
                texture_mem = tiny3d_AllocTexture(1024 * 1024);
                if (texture_mem) {
                    AddFontFromTTF((u8 *)texture_mem, 1, 127, 32, 32, ttf_render_callback);
                    font_is_ttf = 1;
                    char log_buf[96];
                    snprintf(log_buf, sizeof(log_buf), "Font: Loaded FreeType TTF (%s)", font_candidates[i]);
                    ui_push_log(log_buf);
                    break;
                }
            }
        }
    }
    
    // Fallback to built-in bitmap font if TTF failed or files unavailable
    if (!font_is_ttf) {
        if (!texture_mem) {
            texture_mem = tiny3d_AllocTexture(64 * 1024);
        }
        if (texture_mem) {
            AddFontFromBitmapArray((u8 *)font_8x8_basic, (u8 *)texture_mem, 32, 127, 8, 8, 1, BIT7_FIRST_PIXEL);
            ui_push_log("Font: Loaded fallback 8x8 bitmap font");
        }
    }
    
    SetCurrentFont(0);
    SetFontSize(SF(16), SF(16));
    SetFontColor(0xffffffff, 0x00000000);
}

static void ui_loop(void *arg) {
    (void)arg;
    ps3_pad_state_t pad;
    
    tiny3d_Init(1024 * 1024); // 1MB vertex buffer
    ui_init_fonts();
    
    // Enable Alpha Test and Blending to eliminate solid black texture boxes around font glyphs
    tiny3d_AlphaTest(1, 0, TINY3D_ALPHA_FUNC_GREATER);
    tiny3d_BlendFunc(1, 
        TINY3D_BLEND_FUNC_SRC_RGB_SRC_ALPHA | TINY3D_BLEND_FUNC_SRC_ALPHA_SRC_ALPHA,
        TINY3D_BLEND_FUNC_DST_RGB_ONE_MINUS_SRC_ALPHA | TINY3D_BLEND_FUNC_DST_ALPHA_ONE_MINUS_SRC_ALPHA,
        TINY3D_BLEND_RGB_FUNC_ADD | TINY3D_BLEND_ALPHA_FUNC_ADD);
    
    while (ui_running) {
        // Pump sysutil event callbacks to service OSK and GameOS events
        sysUtilCheckCallback();
        ps3input_get_data(&pad);
        ui_update_safe_layout();

        // Always clear outer frame to pure black so overscan safe-area borders stay clean
        tiny3d_Clear(0x00000000, TINY3D_CLEAR_ALL);
        
        // Service deferred debounced configuration save (prevents I/O stutter on rapid menu clicks)
        if (ui_settings_dirty) {
            u64 now = sysGetSystemTime();
            if (now - ui_settings_dirty_time >= SETTINGS_DEBOUNCE_US) {
                ui_flush_settings_if_dirty();
            }
        }
        
        // Handle input for UI menu states when OSK dialog is not actively capturing input
        if (ui_state == UI_STATE_IP_ENTRY) {
            if (!osk_active && !msg_dialog_active) {
                // Vertical navigation across main menu rows
                if (pad.buttons_pressed & UP_FLAG) {
                    active_main_item = (active_main_item + MAIN_MENU_ITEM_COUNT - 1) % MAIN_MENU_ITEM_COUNT;
                }
                if (pad.buttons_pressed & DOWN_FLAG) {
                    active_main_item = (active_main_item + 1) % MAIN_MENU_ITEM_COUNT;
                }
                
                // Action handling per main menu item (Active Host header is display-only)
                if (active_main_item == 0) {
                    // Host Management Submenu
                    if ((pad.buttons_pressed & A_FLAG) || (pad.buttons_pressed & RIGHT_FLAG)) {
                        selected_host_idx = (host_count > 0) ? active_host_idx : 0;
                        refresh_host_paired_flags();
                        ui_state = UI_STATE_HOSTS;
                    }
                } else if (active_main_item == 1) {
                    // Connect / Pair action button
                    if (pad.buttons_pressed & A_FLAG) {
                        if (host_count == 0) {
                            ui_open_osk_host(OSK_ACTION_ADD_HOST, -1);
                        } else {
                            ui_flush_settings_if_dirty();
                            ui_state = UI_STATE_PAIRING;
                        }
                    }
                } else if (active_main_item == 2) {
                    // Settings Submenu: Enter stream configuration menu
                    if ((pad.buttons_pressed & A_FLAG) || (pad.buttons_pressed & RIGHT_FLAG)) {
                        ui_state = UI_STATE_SETTINGS;
                        active_settings_item = 0;
                    }
                }
                
                // START button initiates connection immediately when an active host is configured
                if (pad.buttons_pressed & PLAY_FLAG) {
                    if (host_count == 0) {
                        ui_push_log("Add a Sunshine host first.");
                        ui_open_osk_host(OSK_ACTION_ADD_HOST, -1);
                    } else {
                        ui_flush_settings_if_dirty();
                        ui_state = UI_STATE_PAIRING;
                    }
                }

                // Circle button opens native PS3 confirmation dialog to exit to XMB
                if (pad.buttons_pressed & B_FLAG) {
                    ui_flush_settings_if_dirty();
                    ui_open_exit_dialog();
                }
            }
        } else if (ui_state == UI_STATE_HOSTS) {
            if (!osk_active && !msg_dialog_active) {
                if (host_count > 0) {
                    if (pad.buttons_pressed & UP_FLAG) {
                        selected_host_idx = (selected_host_idx + host_count - 1) % host_count;
                    }
                    if (pad.buttons_pressed & DOWN_FLAG) {
                        selected_host_idx = (selected_host_idx + 1) % host_count;
                    }
                    if (pad.buttons_pressed & A_FLAG) {
                        active_host_idx = selected_host_idx;
                        sync_active_host_ip();
                        ui_save_settings();
                        ui_state = UI_STATE_IP_ENTRY;
                    } else if (pad.buttons_pressed & Y_FLAG) {
                        // Triangle edits highlighted host address via OSK
                        ui_open_osk_host(OSK_ACTION_EDIT_HOST, selected_host_idx);
                    } else if (pad.buttons_pressed & BACK_FLAG) {
                        // Select deletes highlighted host and its isolated certs after confirmation
                        ui_open_delete_host_dialog(selected_host_idx);
                    }
                } else if (pad.buttons_pressed & A_FLAG) {
                    ui_open_osk_host(OSK_ACTION_ADD_HOST, -1);
                }

                // Square adds a new host from anywhere in Manage Hosts
                if (pad.buttons_pressed & X_FLAG) {
                    ui_open_osk_host(OSK_ACTION_ADD_HOST, -1);
                }

                // Circle returns to Main Menu
                if (pad.buttons_pressed & B_FLAG) {
                    ui_flush_settings_if_dirty();
                    ui_state = UI_STATE_IP_ENTRY;
                }
            }
        } else if (ui_state == UI_STATE_SETTINGS) {
            // Vertical navigation across settings submenu rows
            if (pad.buttons_pressed & UP_FLAG) {
                active_settings_item = (active_settings_item + SETTINGS_ITEM_COUNT - 1) % SETTINGS_ITEM_COUNT;
            }
            if (pad.buttons_pressed & DOWN_FLAG) {
                active_settings_item = (active_settings_item + 1) % SETTINGS_ITEM_COUNT;
            }
            
            if (active_settings_item == 0) {
                // Target FPS toggle (30 <-> 60)
                if (pad.buttons_pressed & A_FLAG) {
                    ui_fps = (ui_fps == 30) ? 60 : 30;
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (ui_fps != 30) { ui_fps = 30; mark_settings_dirty(); }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (ui_fps != 60) { ui_fps = 60; mark_settings_dirty(); }
                }
            } else if (active_settings_item == 1) {
                // Target Bitrate selection
                if ((pad.buttons_pressed & A_FLAG) || (pad.buttons_pressed & RIGHT_FLAG)) {
                    ui_bitrate_idx = (ui_bitrate_idx + 1) % NUM_BITRATE_OPTIONS;
                    mark_settings_dirty();
                }
                if (pad.buttons_pressed & LEFT_FLAG) {
                    ui_bitrate_idx = (ui_bitrate_idx + NUM_BITRATE_OPTIONS - 1) % NUM_BITRATE_OPTIONS;
                    mark_settings_dirty();
                }
            } else if (active_settings_item == 2) {
                // Stream Resolution selection (strictly filtered to active display!)
                if (pad.buttons_pressed & A_FLAG) {
                    ui_set_stream_res_idx(ui_get_stream_res_idx() ^ 1);
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (ui_get_stream_res_idx() != 0) { ui_set_stream_res_idx(0); mark_settings_dirty(); }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (ui_get_stream_res_idx() != 1) { ui_set_stream_res_idx(1); mark_settings_dirty(); }
                }
            } else if (active_settings_item == 3) {
                // Scaling Engine (Shader Adaptive vs Legacy Bilinear)
                if (pad.buttons_pressed & A_FLAG) {
                    ui_scaling_mode = !ui_scaling_mode;
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (ui_scaling_mode != SCALING_MODE_SHADER) {
                        ui_scaling_mode = SCALING_MODE_SHADER;
                        mark_settings_dirty();
                    }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (ui_scaling_mode != SCALING_MODE_LEGACY) {
                        ui_scaling_mode = SCALING_MODE_LEGACY;
                        mark_settings_dirty();
                    }
                }
            } else if (active_settings_item == 4 || active_settings_item == 5) {
                // Overscan X (item 4) or Y (item 5) for active 16:9 / 4:3 display mode (0..15%)
                int is_y = (active_settings_item == 5);
                int cur = is_y ? ui_get_overscan_y() : ui_get_overscan_x();
                int next = cur;
                if (pad.buttons_pressed & A_FLAG) {
                    next = (cur + 1) % (OVERSCAN_MAX + 1);
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (cur > OVERSCAN_MIN) next = cur - 1;
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (cur < OVERSCAN_MAX) next = cur + 1;
                }
                if (next != cur) {
                    if (is_y) ui_set_overscan_y(next); else ui_set_overscan_x(next);
                    mark_settings_dirty();
                }
            } else if (active_settings_item == 6) {
                // Mouse Mode toggle (0: Game / Relative <-> 1: Desktop / Absolute)
                if (pad.buttons_pressed & A_FLAG) {
                    ui_mouse_mode = !ui_mouse_mode;
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (ui_mouse_mode != 0) { ui_mouse_mode = 0; mark_settings_dirty(); }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (ui_mouse_mode != 1) { ui_mouse_mode = 1; mark_settings_dirty(); }
                }
            } else if (active_settings_item == 7) {
                // VSync toggle
                if (pad.buttons_pressed & A_FLAG) {
                    ui_vsync = !ui_vsync;
                    gcmSetFlipMode(ui_vsync ? GCM_FLIP_VSYNC : GCM_FLIP_HSYNC);
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (ui_vsync != 0) {
                        ui_vsync = 0;
                        gcmSetFlipMode(GCM_FLIP_HSYNC);
                        mark_settings_dirty();
                    }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (ui_vsync != 1) {
                        ui_vsync = 1;
                        gcmSetFlipMode(GCM_FLIP_VSYNC);
                        mark_settings_dirty();
                    }
                }
            } else if (active_settings_item == 8) {
                // Stats overlay toggle
                if (pad.buttons_pressed & A_FLAG) {
                    show_stats = !show_stats;
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (show_stats != 0) { show_stats = 0; mark_settings_dirty(); }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (show_stats != 1) { show_stats = 1; mark_settings_dirty(); }
                }
            } else if (active_settings_item == 9) {
                // Verbose logging toggle
                if (pad.buttons_pressed & A_FLAG) {
                    ui_verbose = !ui_verbose;
                    mark_settings_dirty();
                } else if (pad.buttons_pressed & LEFT_FLAG) {
                    if (ui_verbose != 0) { ui_verbose = 0; mark_settings_dirty(); }
                } else if (pad.buttons_pressed & RIGHT_FLAG) {
                    if (ui_verbose != 1) { ui_verbose = 1; mark_settings_dirty(); }
                }
            } else if (active_settings_item == 10) {
                // Back to Main Menu
                if (pad.buttons_pressed & A_FLAG) {
                    ui_flush_settings_if_dirty();
                    ui_state = UI_STATE_IP_ENTRY;
                }
            }
            
            // Circle button returns to main menu from anywhere in settings
            if (pad.buttons_pressed & B_FLAG) {
                ui_flush_settings_if_dirty();
                ui_state = UI_STATE_IP_ENTRY;
            }
        } else if (ui_state == UI_STATE_PAIRING) {
            // Circle button to cancel pairing attempt
            if (pad.buttons_pressed & B_FLAG) {
                ui_state = UI_STATE_IP_ENTRY;
            }
        } else if (ui_state == UI_STATE_APPLIST) {
            if (current_app_list.count > 0) {
                if (pad.buttons_pressed & UP_FLAG) {
                    active_app_idx = (active_app_idx + current_app_list.count - 1) % current_app_list.count;
                }
                if (pad.buttons_pressed & DOWN_FLAG) {
                    active_app_idx = (active_app_idx + 1) % current_app_list.count;
                }
                if (pad.buttons_pressed & A_FLAG) {
                    app_selection_confirmed = 1;
                }
            }
            // Circle button returns to main menu
            if (pad.buttons_pressed & B_FLAG) {
                app_selection_confirmed = 0;
                ui_state = UI_STATE_IP_ENTRY;
            }
        }

        if (show_stats) {
            u64 now = sysGetSystemTime();
            if (last_ui_time == 0) last_ui_time = now;
            if (now - last_ui_time >= 1000000) {
                ui_fps_actual = frames_drawn_this_sec;
                frames_drawn_this_sec = 0;
                last_ui_time = now;
            }
            frames_drawn_this_sec++;
        }

        // 1. Draw UI / Video (Top 70%)
        tiny3d_UserViewportSurface(1, (float)ui_width, (float)ui_height);
        tiny3d_Project2D();
        
        // Ensure transparent alpha blending is active for all 2D text and menu overlays
        tiny3d_AlphaTest(1, 0, TINY3D_ALPHA_FUNC_GREATER);
        tiny3d_BlendFunc(1, 
            TINY3D_BLEND_FUNC_SRC_RGB_SRC_ALPHA | TINY3D_BLEND_FUNC_SRC_ALPHA_SRC_ALPHA,
            TINY3D_BLEND_FUNC_DST_RGB_ONE_MINUS_SRC_ALPHA | TINY3D_BLEND_FUNC_DST_ALPHA_ONE_MINUS_SRC_ALPHA,
            TINY3D_BLEND_RGB_FUNC_ADD | TINY3D_BLEND_ALPHA_FUNC_ADD);
        
        if (ui_state == UI_STATE_STREAMING) {
            ps3video_draw();
            
            // Draw Video Performance Stats HUD (Top Left) if enabled
            if (show_stats) {
                float sx = UX(30);
                float sy = UY(30);
                float line_h = SY(20);
                float hud_w = SX(390);
                float hud_h = 15.2f * line_h;

                // Semi-transparent dark HUD container background (#121212 with 85% alpha)
                tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                tiny3d_VertexPos(sx - SX(10), sy - SY(10), 65535);
                tiny3d_VertexFcolor(0.07f, 0.07f, 0.07f, 0.85f);
                tiny3d_VertexPos(sx + hud_w, sy - SY(10), 65535);
                tiny3d_VertexFcolor(0.07f, 0.07f, 0.07f, 0.85f);
                tiny3d_VertexPos(sx - SX(10), sy + hud_h, 65535);
                tiny3d_VertexFcolor(0.07f, 0.07f, 0.07f, 0.85f);
                tiny3d_VertexPos(sx + hud_w, sy + hud_h, 65535);
                tiny3d_VertexFcolor(0.07f, 0.07f, 0.07f, 0.85f);
                tiny3d_End();

                // Top Accent Line (#3F51B5)
                tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                tiny3d_VertexPos(sx - SX(10), sy - SY(10), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_VertexPos(sx + hud_w, sy - SY(10), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_VertexPos(sx - SX(10), sy - SY(8), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_VertexPos(sx + hud_w, sy - SY(8), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_End();

                SetCurrentFont(0);
                SetFontSize(SF(16), SF(16));
                SetFontColor(0x00ff00ff, 0); // Pure Matrix Green (RGBA: RR=0, GG=255, BB=0, AA=255)

                DrawFormatString(sx, sy + 0 * line_h, "Rendered FPS:  %d (Active Display)", ps3video_get_current_fps());
                DrawFormatString(sx, sy + 1 * line_h, "Decoded FPS:   %d (VDEC Output)", ps3video_get_decoded_fps());
                DrawFormatString(sx, sy + 2 * line_h, "Stream In:     %d FPS (Network)", ps3video_get_submitted_fps());
                DrawFormatString(sx, sy + 3 * line_h, "Dropped:       %d FPS (Buffer Overflow)", ps3video_get_dropped_fps());
                DrawFormatString(sx, sy + 4 * line_h, "Display VSync: %d Hz", ui_fps_actual);
                DrawFormatString(sx, sy + 5 * line_h, "Decode Latency:%d ms", ps3video_get_decode_latency());
                DrawFormatString(sx, sy + 6 * line_h, "Render Latency:%d ms", ps3video_get_render_latency());
                DrawFormatString(sx, sy + 7 * line_h, "Net Latency:   %d ms", ps3video_get_net_latency() / 2);
                DrawFormatString(sx, sy + 8 * line_h, "Total Latency: %d ms", (ps3video_get_net_latency() / 2) + ps3video_get_decode_latency() + ps3video_get_render_latency());
                DrawFormatString(sx, sy + 9 * line_h, "Stream: %dx%d (%s) -> Display: %dx%d", 
                                 ui_get_stream_width(), ui_get_stream_height(),
                                 (ui_aspect_ratio == ASPECT_RATIO_16_9) ? "16:9" : "4:3",
                                 ui_width, ui_height);
                DrawFormatString(sx, sy + 10 * line_h, "Scaling Engine:%s", ui_get_active_scaling_name());
                DrawFormatString(sx, sy + 11 * line_h, "Target FPS:    %d FPS", ui_get_fps());
                int cur_bitrate = ui_get_bitrate();
                if (cur_bitrate % 1000 == 0) {
                    DrawFormatString(sx, sy + 12 * line_h, "Bitrate:       %d Mbps", cur_bitrate / 1000);
                } else {
                    DrawFormatString(sx, sy + 12 * line_h, "Bitrate:       %.1f Mbps", (float)cur_bitrate / 1000.0f);
                }
                
                /* Real-time Hardware Telemetry Stream Link Activity Monitor */
                u32 total_frames = ps3video_get_total_decoded_frames();
                int pulse_phase = (int)((total_frames / 4) % 4);
                const char* spinner = "";
                switch (pulse_phase) {
                    case 0: spinner = "[ - ]"; break;
                    case 1: spinner = "[ \\ ]"; break;
                    case 2: spinner = "[ | ]"; break;
                    case 3: spinner = "[ / ]"; break;
                }
                DrawFormatString(sx, sy + 13 * line_h, "Stream Link:   ACTIVE %s", spinner);
            }
        } else {
            draw_background_gradient();
            
            if (ui_state == UI_STATE_IP_ENTRY) {
                // Title inside #3F51B5 header bar
                SetFontSize(SF(26), SF(26));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(40), UY(18), "Moonlight PS3");
                
                // Non-interactive Active Host status banner (#181818 card + #3F51B5 left accent)
                float card_x0 = UX(60);
                float card_x1 = ui_safe_x + ui_safe_w - SX(60);
                float card_y0 = UY(94);
                float card_y1 = UY(140);

                tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                tiny3d_VertexPos(card_x0, card_y0, 65535);
                tiny3d_VertexFcolor(0.095f, 0.095f, 0.095f, 0.92f);
                tiny3d_VertexPos(card_x1, card_y0, 65535);
                tiny3d_VertexFcolor(0.095f, 0.095f, 0.095f, 0.92f);
                tiny3d_VertexPos(card_x0, card_y1, 65535);
                tiny3d_VertexFcolor(0.095f, 0.095f, 0.095f, 0.92f);
                tiny3d_VertexPos(card_x1, card_y1, 65535);
                tiny3d_VertexFcolor(0.095f, 0.095f, 0.095f, 0.92f);
                tiny3d_End();

                tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                tiny3d_VertexPos(card_x0, card_y0, 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_VertexPos(card_x0 + SX(4), card_y0, 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_VertexPos(card_x0, card_y1, 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_VertexPos(card_x0 + SX(4), card_y1, 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                tiny3d_End();

                SetFontSize(SF(21), SF(21));
                SetFontColor(0xb0bec5ff, 0); // Cool slate gray (RGBA)
                float next_x = DrawString(UX(76), UY(107), "Active Host:");
                
                if (host_count == 0) {
                    SetFontColor(0x9e9e9eff, 0);
                    DrawString(next_x + SX(14), UY(107), "None (open Manage Hosts to add)");
                } else {
                    char host_label[140];
                    format_host_display(&host_list[active_host_idx], host_label, sizeof(host_label));
                    SetFontColor(0x80d8ffff, 0); // Crisp Material Cyan (RGBA)
                    if (host_count > 1) {
                        DrawFormatString(next_x + SX(14), UY(107), "%s  (%d/%d)",
                                         host_label, active_host_idx + 1, host_count);
                    } else {
                        DrawString(next_x + SX(14), UY(107), host_label);
                    }
                }

                // Row 0: Manage Hosts Sub-menu Link
                SetFontSize(SF(24), SF(24));
                SetFontColor((active_main_item == 0) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(60), UY(178), "[ MANAGE HOSTS (%d saved) ]", host_count);

                // Row 1: Connect / Pair Action Button
                SetFontSize(SF(24), SF(24));
                if (host_count == 0) {
                    SetFontColor((active_main_item == 1) ? 0xff82b1ff : 0x757575ff, 0);
                } else {
                    SetFontColor((active_main_item == 1) ? 0xff82b1ff : 0xffffffff, 0);
                }
                DrawString(UX(60), UY(236), "[ CONNECT / PAIR TO HOST ]");

                // Subtle horizontal divider separating host/connect actions from stream settings
                tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                tiny3d_VertexPos(card_x0, UY(296), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.45f);
                tiny3d_VertexPos(card_x1, UY(296), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.45f);
                tiny3d_VertexPos(card_x0, UY(298), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.45f);
                tiny3d_VertexPos(card_x1, UY(298), 65535);
                tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.45f);
                tiny3d_End();

                // Row 2: Settings Sub-menu Link
                SetFontSize(SF(24), SF(24));
                SetFontColor((active_main_item == 2) ? 0xff82b1ff : 0xffffffff, 0);
                DrawString(UX(60), UY(322), "[ CONFIGURE STREAM SETTINGS ]");
                
                // Active settings summary preview
                SetFontSize(SF(18), SF(18));
                SetFontColor(0x9e9e9eff, 0); // Neutral gray (RGBA)
                int kbps = ui_bitrate_options[ui_bitrate_idx];
                if (kbps % 1000 == 0) {
                    DrawFormatString(UX(60), UY(362), "Current: %d FPS | %d Mbps | %s | %s | %s",
                                     ui_fps, kbps / 1000,
                                     ui_display_is_4_3 ? "4:3 Display" : "16:9 Display",
                                     ui_get_stream_res_name(), ui_get_scaling_mode_name());
                } else {
                    DrawFormatString(UX(60), UY(362), "Current: %d FPS | %.1f Mbps | %s | %s | %s",
                                     ui_fps, (float)kbps / 1000.0f,
                                     ui_display_is_4_3 ? "4:3 Display" : "16:9 Display",
                                     ui_get_stream_res_name(), ui_get_scaling_mode_name());
                }

                // Clean controls legend
                SetFontSize(SF(18), SF(18));
                SetFontColor(0x9e9e9eff, 0);
                DrawString(UX(60), UY(458), "\x05 Navigate   |   \x01 Select   |   START Connect   |   \x02 Exit to XMB");
            } else if (ui_state == UI_STATE_HOSTS) {
                // Title inside #3F51B5 header bar
                SetFontSize(SF(26), SF(26));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(40), UY(18), "Moonlight PS3  -  Manage Hosts");

                // Subtitle & count
                SetFontSize(SF(22), SF(22));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(60), UY(90), "Saved Sunshine Hosts:");
                SetFontSize(SF(18), SF(18));
                SetFontColor(0xb0bec5ff, 0);
                DrawFormatString(UX(360), UY(92), "[ %d / %d ]",
                                 (host_count > 0) ? (selected_host_idx + 1) : 0, host_count);

                if (host_count > 0) {
                    #define MAX_VISIBLE_HOSTS 5
                    int start_idx = 0;
                    if (selected_host_idx >= MAX_VISIBLE_HOSTS) {
                        start_idx = selected_host_idx - MAX_VISIBLE_HOSTS + 1;
                    }
                    int visible_count = host_count - start_idx;
                    if (visible_count > MAX_VISIBLE_HOSTS) visible_count = MAX_VISIBLE_HOSTS;

                    for (int i = 0; i < visible_count; i++) {
                        int idx = start_idx + i;
                        float row_y = UY(130) + (i * SY(48));
                        char host_label[140];
                        format_host_display(&host_list[idx], host_label, sizeof(host_label));

                        if (idx == selected_host_idx) {
                            draw_list_selection_card(UX(55), UX(960), row_y, SY(40));
                            SetFontSize(SF(21), SF(21));
                            SetFontColor(0xff82b1ff, 0);
                            DrawFormatString(UX(70), row_y + SY(8), "[ > ]  %s", host_label);
                        } else {
                            SetFontSize(SF(20), SF(20));
                            SetFontColor(0xb0bec5ff, 0);
                            DrawFormatString(UX(70), row_y + SY(8), "       %s", host_label);
                        }

                        // Status badge (Active / Paired) on the right side of the card
                        SetFontSize(SF(17), SF(17));
                        if (idx == active_host_idx && host_list[idx].paired) {
                            SetFontColor(0x66bb6aff, 0);
                            DrawString(UX(745), row_y + SY(10), "[ACTIVE | PAIRED]");
                        } else if (idx == active_host_idx) {
                            SetFontColor(0xff82b1ff, 0);
                            DrawString(UX(745), row_y + SY(10), "[ACTIVE | NEW]");
                        } else if (host_list[idx].paired) {
                            SetFontColor(0x66bb6aff, 0);
                            DrawString(UX(745), row_y + SY(10), "[PAIRED]");
                        } else {
                            SetFontColor(0x9e9e9eff, 0);
                            DrawString(UX(745), row_y + SY(10), "[NEW]");
                        }
                    }
                } else {
                    SetFontSize(SF(22), SF(22));
                    SetFontColor(0xff82b1ff, 0);
                    DrawString(UX(60), UY(180), "No hosts configured yet.");
                    SetFontSize(SF(18), SF(18));
                    SetFontColor(0xb0bec5ff, 0);
                    DrawString(UX(60), UY(218), "Press \x04 (Square) or \x01 (Cross) to add your first PC.");
                }

                // Clean controls legend
                SetFontSize(SF(18), SF(18));
                SetFontColor(0x9e9e9eff, 0);
                DrawString(UX(60), UY(445), "\x01 Use   |   \x04 Add   |   \x03 Edit   |   SELECT Delete   |   \x02 Back");
            } else if (ui_state == UI_STATE_SETTINGS) {
                // Title inside #3F51B5 header bar
                SetFontSize(SF(26), SF(26));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(40), UY(18), "Moonlight PS3  -  Stream Settings");

                // Row 0: Target FPS
                SetFontSize(SF(19), SF(19));
                SetFontColor((active_settings_item == 0) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(86), "Target FPS:");
                SetFontColor((active_settings_item == 0) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(86), "[ %d FPS ]", ui_fps);

                // Row 1: Target Bitrate
                SetFontColor((active_settings_item == 1) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(114), "Target Bitrate:");
                SetFontColor((active_settings_item == 1) ? 0xff82b1ff : 0xffffffff, 0);
                int kbps = ui_bitrate_options[ui_bitrate_idx];
                if (kbps % 1000 == 0) {
                    DrawFormatString(UX(430), UY(114), "[ %d Mbps ]", kbps / 1000);
                } else {
                    DrawFormatString(UX(430), UY(114), "[ %.1f Mbps ]", (float)kbps / 1000.0f);
                }

                // Row 2: Stream Resolution (strictly filtered to active display!)
                SetFontColor((active_settings_item == 2) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawFormatString(UX(60), UY(142), "Stream Res (%s):", ui_display_is_4_3 ? "4:3 Display" : "16:9 Display");
                SetFontColor((active_settings_item == 2) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(142), "[ %s ]", ui_get_stream_res_name());

                // Row 3: Scaling Engine
                SetFontColor((active_settings_item == 3) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(170), "Scaling Engine:");
                SetFontColor((active_settings_item == 3) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(170), "[ %s ]", ui_get_scaling_mode_name());

                // Row 4: Overscan X (Horizontal, active display aspect mode only)
                SetFontColor((active_settings_item == 4) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawFormatString(UX(60), UY(198), "Overscan X (%s):", ui_display_is_4_3 ? "4:3" : "16:9");
                SetFontColor((active_settings_item == 4) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(198), "[ %d%% ]", ui_get_overscan_x());

                // Row 5: Overscan Y (Vertical, active display aspect mode only)
                SetFontColor((active_settings_item == 5) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawFormatString(UX(60), UY(226), "Overscan Y (%s):", ui_display_is_4_3 ? "4:3" : "16:9");
                SetFontColor((active_settings_item == 5) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(226), "[ %d%% ]", ui_get_overscan_y());

                // Row 6: Mouse Mode
                SetFontColor((active_settings_item == 6) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(254), "Mouse Mode:");
                SetFontColor((active_settings_item == 6) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(254), "[ %s ]", (ui_mouse_mode == 0) ? "GAME (Relative / 3D)" : "DESKTOP (Absolute / 1:1)");

                // Row 7: VSync Mode
                SetFontColor((active_settings_item == 7) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(282), "VSync Mode:");
                SetFontColor((active_settings_item == 7) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(282), "[ %s ]", ui_vsync ? "ON (Smooth 60Hz)" : "OFF (Low Latency)");

                // Row 8: Stats Overlay
                SetFontColor((active_settings_item == 8) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(310), "Stats Overlay:");
                SetFontColor((active_settings_item == 8) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(310), "[ %s ]", show_stats ? "ON" : "OFF");

                // Row 9: Verbose Logging
                SetFontColor((active_settings_item == 9) ? 0xff82b1ff : 0xb0bec5ff, 0);
                DrawString(UX(60), UY(338), "Verbose Logging:");
                SetFontColor((active_settings_item == 9) ? 0xff82b1ff : 0xffffffff, 0);
                DrawFormatString(UX(430), UY(338), "[ %s ]", ui_verbose ? "ON" : "OFF");

                // Row 10: Back to Main Menu Button
                SetFontSize(SF(21), SF(21));
                SetFontColor((active_settings_item == 10) ? 0xff82b1ff : 0xffffffff, 0);
                DrawString(UX(60), UY(374), "[ BACK TO MAIN MENU ]");

                // Clean controls legend
                SetFontSize(SF(18), SF(18));
                SetFontColor(0x9e9e9eff, 0);
                DrawString(UX(60), UY(456), "\x05 Navigate   |   \x01 Select / Change   |   \x02 Back");
            } else if (ui_state == UI_STATE_PAIRING) {
                // Title inside #3F51B5 header bar
                SetFontSize(SF(26), SF(26));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(40), UY(18), "Moonlight PS3  -  Device Pairing");

                if (pairing_pin_str[0] != '\0') {
                    // Heading
                    SetFontSize(SF(24), SF(24));
                    SetFontColor(0xffffffff, 0);
                    DrawString(UX(60), UY(110), "Sunshine Pairing Required");

                    // Subheading instructions
                    SetFontSize(SF(18), SF(18));
                    SetFontColor(0xb0bec5ff, 0);
                    DrawString(UX(60), UY(150), "Open Sunshine Web UI (PIN Tab) and enter this PIN:");

                    // PIN Badge Card Container (#1E1E1E background with #3F51B5 top accent line)
                    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                    tiny3d_VertexPos(UX(60), UY(190), 65535);
                    tiny3d_VertexFcolor(0.12f, 0.12f, 0.12f, 0.95f);
                    tiny3d_VertexPos(UX(400), UY(190), 65535);
                    tiny3d_VertexFcolor(0.12f, 0.12f, 0.12f, 0.95f);
                    tiny3d_VertexPos(UX(60), UY(275), 65535);
                    tiny3d_VertexFcolor(0.12f, 0.12f, 0.12f, 0.95f);
                    tiny3d_VertexPos(UX(400), UY(275), 65535);
                    tiny3d_VertexFcolor(0.12f, 0.12f, 0.12f, 0.95f);
                    tiny3d_End();

                    // Top Accent Line (#3F51B5)
                    tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
                    tiny3d_VertexPos(UX(60), UY(190), 65535);
                    tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                    tiny3d_VertexPos(UX(400), UY(190), 65535);
                    tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                    tiny3d_VertexPos(UX(60), UY(193), 65535);
                    tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                    tiny3d_VertexPos(UX(400), UY(193), 65535);
                    tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 1.0f);
                    tiny3d_End();

                    // PIN Text in large bold highlight
                    SetFontSize(SF(34), SF(34));
                    SetFontColor(0xff82b1ff, 0); // Rose / Pink highlight
                    DrawFormatString(UX(85), UY(218), "PIN:  %s", pairing_pin_str);

                    // Waiting status
                    SetFontSize(SF(18), SF(18));
                    SetFontColor(0x9e9e9eff, 0);
                    DrawString(UX(60), UY(305), "Waiting for confirmation from host...");
                } else {
                    SetFontSize(SF(24), SF(24));
                    SetFontColor(0xff82b1ff, 0);
                    DrawString(UX(60), UY(180), "Connecting to Sunshine Host...");

                    SetFontSize(SF(18), SF(18));
                    SetFontColor(0xb0bec5ff, 0);
                    DrawString(UX(60), UY(220), "Initializing handshake session...");
                }

                // Bottom cancel button legend
                SetFontSize(SF(18), SF(18));
                SetFontColor(0x9e9e9eff, 0);
                DrawString(UX(60), UY(445), "\x02 Cancel Pairing");
            } else if (ui_state == UI_STATE_APPLIST) {
                // Title inside #3F51B5 header bar
                SetFontSize(SF(26), SF(26));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(40), UY(18), "Moonlight PS3  -  Host Applications");

                // Subtitle
                SetFontSize(SF(22), SF(22));
                SetFontColor(0xffffffff, 0);
                DrawString(UX(60), UY(95), "Select Game or Application to Stream:");

                if (current_app_list.count > 0) {
                    SetFontSize(SF(18), SF(18));
                    SetFontColor(0xb0bec5ff, 0);
                    DrawFormatString(UX(480), UY(95), "[ %d / %d ]", active_app_idx + 1, current_app_list.count);

                    // Render visible applications list
                    #define MAX_VISIBLE_APPS 6
                    int start_idx = 0;
                    if (active_app_idx >= MAX_VISIBLE_APPS) {
                        start_idx = active_app_idx - MAX_VISIBLE_APPS + 1;
                    }
                    int visible_count = current_app_list.count - start_idx;
                    if (visible_count > MAX_VISIBLE_APPS) visible_count = MAX_VISIBLE_APPS;

                    for (int i = 0; i < visible_count; i++) {
                        int idx = start_idx + i;
                        float row_y = UY(135) + (i * SY(48));

                        if (idx == active_app_idx) {
                            draw_list_selection_card(UX(55), UX(850), row_y, SY(40));

                            SetFontSize(SF(22), SF(22));
                            SetFontColor(0xff82b1ff, 0); // Pink highlight
                            DrawFormatString(UX(70), row_y + SY(8), "[ > ]  %s", current_app_list.apps[idx].name);
                        } else {
                            SetFontSize(SF(20), SF(20));
                            SetFontColor(0xb0bec5ff, 0);
                            DrawFormatString(UX(70), row_y + SY(8), "       %s", current_app_list.apps[idx].name);
                        }
                    }
                } else {
                    SetFontSize(SF(22), SF(22));
                    SetFontColor(0xff82b1ff, 0);
                    DrawString(UX(60), UY(180), "No applications found on host.");
                }

                // Clean controls legend
                SetFontSize(SF(18), SF(18));
                SetFontColor(0x9e9e9eff, 0);
                DrawString(UX(60), UY(445), "\x05 Navigate   |   \x01 Launch Game   |   \x02 Cancel");
            } else if (ui_state == UI_STATE_ERROR) {
                SetFontSize(SF(26), SF(26));
                SetFontColor(0xff5252ff, 0);
                DrawString(UX(60), UY(200), "ERROR: Target unreachable or Pairing failed.");
                DrawString(UX(60), UY(260), "Press \x01 to return.");
                if (pad.buttons_pressed & A_FLAG) ui_state = UI_STATE_IP_ENTRY;
            }
        }

        // 2. Draw TTY Logs (Bottom 28%) - Only in Menus
        if (ui_state != UI_STATE_STREAMING) {
            char visible_logs[8][MAX_LOG_WIDTH];
            int visible_log_count = 0;

            if (log_mutex_initialized) sysMutexLock(log_mutex, 0);
            int start_line = (log_count > 8) ? (log_count - 8) : 0;
            for (int i = start_line; i < log_count; i++) {
                memcpy(visible_logs[visible_log_count++], log_buffer[i], MAX_LOG_WIDTH);
            }
            if (log_mutex_initialized) sysMutexUnlock(log_mutex);

            float log_x0 = ui_safe_x;
            float log_x1 = ui_safe_x + ui_safe_w;
            float log_y0 = ui_safe_y + (ui_safe_h * 0.72f);
            float log_y1 = ui_safe_y + ui_safe_h;

            // Log container background (#1E1E1E) inside overscan safe area
            tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
            tiny3d_VertexPos(log_x0, log_y0, 65535);
            tiny3d_VertexFcolor(0.118f, 0.118f, 0.118f, 0.95f);
            tiny3d_VertexPos(log_x1, log_y0, 65535);
            tiny3d_VertexFcolor(0.118f, 0.118f, 0.118f, 0.95f);
            tiny3d_VertexPos(log_x0, log_y1, 65535);
            tiny3d_VertexFcolor(0.090f, 0.090f, 0.090f, 0.95f);
            tiny3d_VertexPos(log_x1, log_y1, 65535);
            tiny3d_VertexFcolor(0.090f, 0.090f, 0.090f, 0.95f);
            tiny3d_End();

            // Log header accent line (#3F51B5)
            tiny3d_SetPolygon(TINY3D_TRIANGLE_STRIP);
            tiny3d_VertexPos(log_x0, log_y0, 65535);
            tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.8f);
            tiny3d_VertexPos(log_x1, log_y0, 65535);
            tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.8f);
            tiny3d_VertexPos(log_x0, log_y0 + SY(2), 65535);
            tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.8f);
            tiny3d_VertexPos(log_x1, log_y0 + SY(2), 65535);
            tiny3d_VertexFcolor(0.247f, 0.318f, 0.710f, 0.8f);
            tiny3d_End();

            SetFontSize(SF(16), SF(16));
            SetFontColor(0x80d8ffff, 0); // Light Material Cyan/Blue for log readability
            for (int i = 0; i < visible_log_count; i++) {
                DrawString(UX(20), (ui_safe_y + (ui_safe_h * 0.73f)) + (i * SY(19)), visible_logs[i]);
            }
        }

        tiny3d_Flip();
        // tiny3d_Flip() waits for VBlank, so usleep is unnecessary and causes frame drops.
    }
    sysThreadExit(0);
}

void ui_shutdown() {
    ui_flush_settings_if_dirty();
    ui_stop();
    if (msg_dialog_active) {
        msgDialogAbort();
        msg_dialog_active = 0;
    }
    if (osk_active) {
        oskAbort();
    }
    sysUtilUnregisterCallback(SYSUTIL_EVENT_SLOT1);
    if (osk_container_created) {
        sysMemContainerDestroy(osk_container);
        osk_container_created = 0;
    }
    if (ui_thread_started) {
        u64 retval;
        sysThreadJoin(ui_thread, &retval);
        ui_thread_started = 0;
    }
    if (ft_face) {
        FT_Done_Face(ft_face);
        ft_face = NULL;
    }
    if (ft_library) {
        FT_Done_FreeType(ft_library);
        ft_library = NULL;
    }
    if (log_mutex_initialized) {
        sysMutexDestroy(log_mutex);
        log_mutex_initialized = 0;
    }
}

