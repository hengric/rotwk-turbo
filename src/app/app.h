#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include "../turbo/version.h"

#include "res.h"

#define DXVK_VERSION L"2.7.1"
#define GAME_STAMP 0x460DA09Eu
#define TURBO_VERNUM ((TURBO_VER_MAJOR << 16) | (TURBO_VER_MINOR << 8) | TURBO_VER_PATCH)
#define VERNUM_ENABLED_KEY 0x010000
#define VERNUM_HOME 0x010700
#define VK_13 ((1u << 22) | (3u << 12))

#define X_ENUM(id, ru, en) id,
#include "texts.h"
typedef enum { TEXTS(X_ENUM) T_COUNT } TextId;
extern int g_lang;
const WCHAR *T(int id);

typedef struct {
    char *p;
    int n, cap;
} Buf;
void *mem_alloc(size_t n);
void mem_free(void *p);
void buf_add(Buf *b, const void *s, int n);
void buf_str(Buf *b, const char *s);
void buf_free(Buf *b);
int a_len(const char *s);
int a_ieq(const char *a, const char *b, int n);
const char *a_find(const char *hay, int n, const char *needle);
int a_atoi(const char *s);
double a_atof(const char *s);
int w_fmt(WCHAR *out, int cap, const WCHAR *fmt, ...);
void w_cat(WCHAR *out, int cap, const WCHAR *s);
void w_num1(WCHAR *out, double v);
void path_join(WCHAR *out, const WCHAR *dir, const WCHAR *name);
BYTE *file_read(const WCHAR *path, DWORD *size);
DWORD file_write(const WCHAR *path, const void *data, DWORD size);
int file_exists(const WCHAR *path);
int dir_exists(const WCHAR *path);
int file_equals(const WCHAR *path, const void *data, DWORD size);
const BYTE *res_get(int id, DWORD *size);
int kit_files_present(void);
void err_text(DWORD e, WCHAR *out, int cap);

typedef struct {
    WCHAR name[128];
    DWORD vendor, device, type, api;
} VkGpu;
typedef struct {
    volatile LONG done;
    int result;
    DWORD loader;
    int n;
    VkGpu gpu[8];
    WCHAR err[64];
} VkInfo;
typedef struct {
    WCHAR name[128];
    DWORD vendor, device;
} HwGpu;
int find_game_dir(WCHAR *out);
int dir_normalize(const WCHAR *in, WCHAR *out);
DWORD pe_stamp(const WCHAR *path);
int dll_info(const WCHAR *path, WCHAR *ver, DWORD *vernum, int *same, WCHAR *date);
int plugin_info(const WCHAR *dir, WCHAR *ver, DWORD *vernum, int *same, WCHAR *date);
int game_running(const WCHAR *dir);
int dir_writable(const WCHAR *dir);
int is_elevated(void);
const char *wine_version(void);
DWORD windows_build(void);
int ucrt_present(void);
void wine_override(const WCHAR *dll, int on);
int vk_check_main(void);
void vk_run(VkInfo *vi);
int hw_gpus(HwGpu *out, int max);
int gpupref_get(const WCHAR *dir);
DWORD gpupref_set(const WCHAR *dir, int pref);
void cfg_get(const WCHAR *name, WCHAR *out, int cap);
void cfg_set(const WCHAR *name, const WCHAR *val);

int home_dir(WCHAR *out);
DWORD home_make(void);
int bfme_launcher_present(void);
int guard_main(const WCHAR *dir);
int guard_running(void);
int guard_registered(void);
DWORD guard_enable(const WCHAR *dir, int on);
void guard_stop(void);

#define FPS_MAX 4096
typedef struct {
    int have;
    FILETIME when;
    WCHAR ver[24];
    int enabled;
    int renderer;
    int n;
    float fps[FPS_MAX];
    BYTE sel[FPS_MAX];
    int matches, sel_n;
    double avg, worst_min, worst5;
    int f50_csv;
    int f50_have;
    double f50_fps, f50_med, f50_p5, f50_p1, f50_min;
    double f50_lt30, f50_lt25, f50_lt20;
    int f50_worst1s;
    double f50_secs;
    const float *f50;
    int f50_n;
} FpsLog;
void fpslog_read(const WCHAR *dir, FpsLog *fl);

#define ERR_RUNNING 0x20000001u
#define ERR_NOGAME 0x20000002u
#define ERR_NOTINST 0x20000003u
#define ERR_UCRT 0x20000004u
#define NSET_INI 24
extern int g_reported;
extern const char *const SETTING_KEYS[NSET_INI];
DWORD op_install(const WCHAR *dir, int dxvk);
DWORD op_uninstall(const WCHAR *dir);
DWORD op_dxvk(const WCHAR *dir, int on);
DWORD op_set(const WCHAR *dir, const char *key, int val);
DWORD op_defaults(const WCHAR *dir);
DWORD op_hud(const WCHAR *dir, int on);
int ini_value(const WCHAR *dir, const char *key, int def);
int ini_present(const WCHAR *dir);
int ini_legacy_off(const WCHAR *dir);
int d3d9_state(const WCHAR *dir);
int conf_hud(const WCHAR *dir);
void app_log(const WCHAR *fmt, ...);
