// dlssg-open native: libnvidia-ml.so.1 shim.
// NVIDIA's NGX core (libnvidia-ngx.so) and the DLSS runtimes dlopen("libnvidia-ml.so.1") and ask it for the GPU
// architecture. With this file's folder first in LD_LIBRARY_PATH they get this shim. It depends on the real library by
// absolute path, so every other NVML symbol resolves there unchanged. Only nvmlDeviceGetArchitecture is answered here.
//
// DLSSG_OPEN_GPU_ARCH=AD100 (or GB200, or an NVML architecture number) is the architecture reported for a GPU older
// than it. Unset: the real answer.
// DLSSG_OPEN_GPU_ARCH_CALLERS restricts the override to callers whose file name starts with one of these; every
// other caller sees the real architecture. Default "libnvidia-ngx.so,libnvidia-ngx-dlssg.so": NGX's core and the
// frame generation runtime. DLSS Super Resolution's runtime then keeps the kernels built for the real GPU.
// "all" applies it to every caller.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef REAL_NVML_LINK_NAME
#define REAL_NVML_LINK_NAME "libdlssg_real_nvml.so"
#endif

typedef struct nvmlDevice_st* nvmlDevice_t;
typedef int nvmlReturn_t;
typedef unsigned int nvmlDeviceArchitecture_t;
#define NVML_ERROR_FUNCTION_NOT_FOUND 13
#define NVML_ARCH_ADA 8
#define NVML_ARCH_BLACKWELL 10

static void logf_(const char* fmt, ...) {
    static FILE* f;
    static int tried;
    if (!tried) {
        tried = 1;
        const char* p = getenv("DLSSG_OPEN_LOG_PATH");
        if (p && *p) f = fopen(p, "a");
        else if (getenv("DLSSG_OPEN_LOG")) f = stderr;
    }
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("dlssg-open nvml: ", f), vfprintf(f, fmt, ap), fputc('\n', f), fflush(f);
    va_end(ap);
}

static unsigned parse_uint_dec(const char* s) {
    unsigned v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (unsigned)(*s - '0');
        s++;
    }
    return v;
}

static unsigned arch_override(void) {
    static int parsed;
    static unsigned arch;
    if (!parsed) {
        parsed = 1;
        const char* v = getenv("DLSSG_OPEN_GPU_ARCH");
        if (v && *v) {
            if (!strcasecmp(v, "AD100") || !strcasecmp(v, "ADA")) arch = NVML_ARCH_ADA;
            else if (!strcasecmp(v, "GB200") || !strcasecmp(v, "BLACKWELL")) arch = NVML_ARCH_BLACKWELL;
            else arch = parse_uint_dec(v);
        }
    }
    return arch;
}

static int parse_hex_ul(const char** pp, unsigned long* out) {
    const char* p = *pp;
    unsigned long v = 0;
    int digits = 0;
    while (*p) {
        unsigned d;
        if (*p >= '0' && *p <= '9') d = (unsigned)(*p - '0');
        else if (*p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else if (*p >= 'A' && *p <= 'F') d = (unsigned)(*p - 'A' + 10);
        else break;
        v = (v << 4) | d;
        digits++;
        p++;
    }
    if (!digits) return 0;
    *out = v;
    *pp = p;
    return 1;
}

static int parse_maps_line_range_path(const char* line, unsigned long* lo, unsigned long* hi, const char** path_out) {
    const char* p = line;
    if (!parse_hex_ul(&p, lo)) return 0;
    if (*p != '-') return 0;
    p++;
    if (!parse_hex_ul(&p, hi)) return 0;
    // skip perms, offset, dev, inode (4 whitespace-separated fields)
    for (int i = 0; i < 4; i++) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n') return 0;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (!*p || *p == '\n') return 0;
    *path_out = p;
    return 1;
}

// file name (no folder) of the mapped object that holds addr, from /proc/self/maps: NGX loads its runtimes through
// /proc/self/fd paths, so dladdr's name is not the file's
static void caller_name(void* addr, char* out, size_t n) {
    out[0] = 0;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return;
    char line[4352];
    while (fgets(line, sizeof line, f)) {
        unsigned long lo = 0, hi = 0;
        const char* p = NULL;
        if (!parse_maps_line_range_path(line, &lo, &hi, &p)) continue;
        if ((unsigned long)addr < lo || (unsigned long)addr >= hi) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s", p);
        path[strcspn(path, "\n")] = 0;
        const char* base = strrchr(path, '/');
        snprintf(out, n, "%s", base ? base + 1 : path);
        break;
    }
    fclose(f);
}

static int applies_to(void* ret) {
    const char* callers = getenv("DLSSG_OPEN_GPU_ARCH_CALLERS");
    char name[256];
    caller_name(ret, name, sizeof name);
    if (!callers || !*callers) callers = "libnvidia-ngx.so,libnvidia-ngx-dlssg.so";
    if (!strcmp(callers, "all")) {
        logf_("nvmlDeviceGetArchitecture caller: %s (override applies to all callers)", name[0] ? name : "(unknown)");
        return 1;
    }
    int match = 0;
    char list[1024];
    snprintf(list, sizeof list, "%s", callers);
    for (char* save = NULL, *t = strtok_r(list, ",", &save); t && !match; t = strtok_r(NULL, ",", &save))
        match = name[0] && !strncmp(name, t, strlen(t));
    logf_("nvmlDeviceGetArchitecture caller: %s%s", name[0] ? name : "(unknown)", match ? " -> spoofed" : " -> real architecture");
    return match;
}

__attribute__((visibility("default"))) nvmlReturn_t nvmlDeviceGetArchitecture(nvmlDevice_t device, nvmlDeviceArchitecture_t* arch);

static void resolve_real_nvml(char* out, size_t n) {
    const char* env_real = getenv("DLSSG_OPEN_REAL_NVML");
    if (env_real && *env_real) {
        snprintf(out, n, "%s", env_real);
        return;
    }
    Dl_info info;
    memset(&info, 0, sizeof info);
    char candidate[PATH_MAX];
    if (dladdr((const void*)&nvmlDeviceGetArchitecture, &info) && info.dli_fname && info.dli_fname[0]) {
        const char* slash = strrchr(info.dli_fname, '/');
        if (slash) {
            size_t dirlen = (size_t)(slash - info.dli_fname);
            snprintf(candidate, sizeof candidate, "%.*s/%s", (int)dirlen, info.dli_fname, REAL_NVML_LINK_NAME);
        } else {
            snprintf(candidate, sizeof candidate, "%s", REAL_NVML_LINK_NAME);
        }
    } else {
        snprintf(candidate, sizeof candidate, "%s", REAL_NVML_LINK_NAME);
    }
    char resolved[PATH_MAX];
    if (realpath(candidate, resolved)) {
        snprintf(out, n, "%s", resolved);
    } else {
        snprintf(out, n, "%s", candidate);
    }
}

__attribute__((visibility("default"))) nvmlReturn_t nvmlDeviceGetArchitecture(nvmlDevice_t device, nvmlDeviceArchitecture_t* arch) {
    static nvmlReturn_t (*real)(nvmlDevice_t, nvmlDeviceArchitecture_t*);
    static char real_path[PATH_MAX];
    if (!real) {
        resolve_real_nvml(real_path, sizeof real_path);
        void* h = dlopen(real_path, RTLD_LAZY | RTLD_LOCAL);
        if (h) *(void**)&real = dlsym(h, "nvmlDeviceGetArchitecture");   /* (POSIX's own form for a function from dlsym) */
        if (!real) return logf_("no nvmlDeviceGetArchitecture in %s", real_path), NVML_ERROR_FUNCTION_NOT_FOUND;
    }
    nvmlReturn_t r = real(device, arch);
    unsigned want = arch_override();
    if (r == 0 && arch && want && *arch < want && applies_to(__builtin_return_address(0))) {
        logf_("architecture %u reported as %u", *arch, want);
        *arch = want;
    }
    return r;
}
