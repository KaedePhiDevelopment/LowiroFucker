#include <jni.h>
#include <dlfcn.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <android/log.h>

#include "dobby.h"

#define TAG "LowiroFucker"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)

// -- Configuration (set from Java) ------------------------------------------
static volatile uint32_t g_buffer_length = 1024;
static volatile int32_t  g_num_buffers   = 4;



// -- Hook state -------------------------------------------------------------
static volatile int g_hooks_installed = 0;
static volatile int g_installing      = 0;

// Our own dlopen() copy of libfmod (module namespace). The game uses a
// different copy in the app namespace, so we only use this one for symbol
// offsets and must never hook it.
static uintptr_t g_own_base = 0;

// Call counters
static volatile int32_t g_cnt_setDSP = 0;
static volatile int32_t g_cnt_init   = 0;
static volatile int32_t g_cnt_setFmt = 0;

// Dobby origin trampolines
static void *g_orig_setDSP = NULL;
static void *g_orig_init   = NULL;
static void *g_orig_setFmt = NULL;

// -- FMOD hook functions ----------------------------------------------------

// FMOD::System::setDSPBufferSize(unsigned int, int)
typedef int32_t (*fn_setDSP)(void *, uint32_t, int32_t);
static int32_t hk_setDSP(void *sys, uint32_t bufLen, int32_t numBufs) {
    g_cnt_setDSP++;
    uint32_t ob = bufLen; int32_t on = numBufs;
    bufLen = g_buffer_length; numBufs = g_num_buffers;
    int32_t ret = ((fn_setDSP)g_orig_setDSP)(sys, bufLen, numBufs);
    LOGI("[FMOD-NATIVE] setDSPBufferSize #%d: %u/%d -> %u/%d ret=%d",
         g_cnt_setDSP, ob, on, bufLen, numBufs, ret);
    return ret;
}

// setOutput/getOutput state; must be declared before hk_init which uses it.
typedef int32_t (*fn_setOutput)(void *, int32_t);
typedef int32_t (*fn_getOutput)(void *, int32_t *);
typedef int32_t (*fn_getDSP)(void *, uint32_t *, int32_t *);
static void *g_orig_setOutput = NULL;
static fn_getOutput g_fn_getOutput = NULL;
static fn_getDSP g_fn_getDSP = NULL;

// FMOD::System::init(int maxchannels, unsigned int flags, void *extradriverdata)
typedef int32_t (*fn_init)(void *, int32_t, uint32_t, void *);
static int32_t hk_init(void *sys, int32_t ch, uint32_t flags, void *extra) {
    g_cnt_init++;
    int32_t cur = -1;
    if (g_fn_getOutput) g_fn_getOutput(sys, &cur);
    LOGW("[FMOD-NATIVE] System::init #%d entry_output=%d", g_cnt_init, cur);
    // Use the configured value directly; no clamp/probe in native code.
    uint32_t len = g_buffer_length;
    int32_t pre = -999;
    if (g_orig_setDSP) pre = ((fn_setDSP)g_orig_setDSP)(sys, len, g_num_buffers);
    uint32_t gl = 0; int32_t gn = 0; int32_t gr = -1;
    if (g_fn_getDSP) gr = g_fn_getDSP(sys, &gl, &gn);
    int32_t ret = ((fn_init)g_orig_init)(sys, ch, flags, extra);
    int32_t after = -1;
    if (g_fn_getOutput) g_fn_getOutput(sys, &after);
    LOGW("[FMOD-NATIVE] System::init #%d pre=%d ret=%d ch=%d set=%u/%d getDSP=%u/%d getDSP_ret=%d entry_output=%d after_output=%d",
         g_cnt_init, pre, ret, ch, len, g_num_buffers, gl, gn, gr, cur, after);
    return ret;
}

// FMOD::System::setSoftwareFormat(int samplerate, FMOD_SPEAKERMODE, int numrawspeakers)
typedef int32_t (*fn_setFmt)(void *, int32_t, int32_t, int32_t);
static int32_t hk_setFmt(void *sys, int32_t rate, int32_t mode, int32_t spk) {
    g_cnt_setFmt++;
    LOGI("[FMOD-NATIVE] setSoftwareFormat #%d rate=%d mode=%d speakers=%d",
         g_cnt_setFmt, rate, mode, spk);
    return ((fn_setFmt)g_orig_setFmt)(sys, rate, mode, spk);
}

// FMOD::System::setOutput(FMOD_OUTPUTTYPE) / getOutput(FMOD_OUTPUTTYPE*)
static int32_t hk_setOutput(void *sys, int32_t type) {
    int32_t r = ((fn_setOutput)g_orig_setOutput)(sys, type);
    int32_t actual = -1;
    if (g_fn_getOutput) g_fn_getOutput(sys, &actual);
    LOGW("[FMOD-NATIVE] setOutput provider=%d ret=%d actual=%d", type, r, actual);
    return r;
}

// -- Hook installation ------------------------------------------------------

// Collect the load bases of every mapped copy of a library path. Each copy has
// one executable segment mapped at file offset 0 (r--p) whose start is the base.
static int collect_lib_bases(const char *path, uintptr_t *bases, int max) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (!strstr(line, path)) continue;
        unsigned long start = 0, off = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%*lx %7s %lx", &start, perms, &off) != 3) continue;
        if (off != 0 || !strchr(perms, 'r')) continue;
        int dup = 0;
        for (int i = 0; i < n; i++) if (bases[i] == (uintptr_t)start) dup = 1;
        if (!dup && n < max) bases[n++] = (uintptr_t)start;
    }
    fclose(fp);
    return n;
}

static int hook_at_copy(uintptr_t base, uintptr_t off, const char *label,
                        void *repl, void **orig) {
    void *fn = (void *)(base + off);
    if (DobbyHook(fn, (dobby_dummy_func_t)repl, (dobby_dummy_func_t *)orig) == 0) {
        LOGI("[FMOD-NATIVE] %s hooked game copy base=%p fn=%p", label, (void *)base, fn);
        return 1;
    }
    LOGW("[FMOD-NATIVE] DobbyHook(%s) failed at %p", label, fn);
    return 0;
}

static int try_install_fmod_hooks(void *handle) {
    if (g_hooks_installed) return 1;

    void *fn = dlsym(handle, "_ZN4FMOD6System16setDSPBufferSizeEji");
    if (!fn) return 0;
    Dl_info info;
    if (!dladdr(fn, &info) || !info.dli_fbase || !info.dli_fname) return 0;
    uintptr_t handle_base = (uintptr_t)info.dli_fbase;
    const char *path = info.dli_fname;

    uintptr_t bases[16];
    int n = collect_lib_bases(path, bases, 16);
    LOGI("[FMOD-NATIVE] libfmod copies: handle=%p own=%p count=%d",
         (void *)handle_base, (void *)g_own_base, n);

    void *go = dlsym(handle, "_ZN4FMOD6System9getOutputEP15FMOD_OUTPUTTYPE");
    if (go) g_fn_getOutput = (fn_getOutput)go;
    void *gd = dlsym(handle, "_ZN4FMOD6System16getDSPBufferSizeEPjPi");
    if (gd) g_fn_getDSP = (fn_getDSP)gd;
    LOGI("[FMOD-NATIVE] getOutput=%p getDSP=%p", go, gd);

    struct {
        const char *sym;
        const char *label;
        void *repl;
        void **orig;
    } funcs[] = {
        {"_ZN4FMOD6System16setDSPBufferSizeEji", "setDSPBufferSize",
         (void *)hk_setDSP, &g_orig_setDSP},
        {"_ZN4FMOD6System4initEijPv", "System::init",
         (void *)hk_init, &g_orig_init},
        {"_ZN4FMOD6System17setSoftwareFormatEi16FMOD_SPEAKERMODEi",
         "setSoftwareFormat", (void *)hk_setFmt, &g_orig_setFmt},
        {"_ZN4FMOD6System9setOutputE15FMOD_OUTPUTTYPE",
         "setOutput", (void *)hk_setOutput, &g_orig_setOutput},
    };

    int hooked = 0;
    for (unsigned f = 0; f < sizeof(funcs) / sizeof(funcs[0]); f++) {
        void *sym = dlsym(handle, funcs[f].sym);
        if (!sym) continue;
        uintptr_t off = (uintptr_t)sym - handle_base;
        for (int i = 0; i < n; i++) {
            if (bases[i] == g_own_base) continue; // our private dlopen copy
            if (hook_at_copy(bases[i], off, funcs[f].label, funcs[f].repl, funcs[f].orig))
                hooked = 1;
        }
    }

    g_hooks_installed = hooked ? 1 : 0;
    if (g_hooks_installed) {
        // getOutput/getDSP must also point at the game copy (B), not our copy (A).
        uintptr_t gb = 0;
        for (int i = 0; i < n; i++) {
            if (bases[i] != g_own_base) { gb = bases[i]; break; }
        }
        if (gb) {
            if (go) g_fn_getOutput = (fn_getOutput)(gb + ((uintptr_t)go - handle_base));
            if (gd) g_fn_getDSP = (fn_getDSP)(gb + ((uintptr_t)gd - handle_base));
            LOGI("[FMOD-NATIVE] game copy getOutput=%p getDSP=%p",
                 g_fn_getOutput, g_fn_getDSP);
        }
        LOGI("[FMOD-NATIVE] FMOD hooks installed on game copy! bufLen=%u numBufs=%d orig_setDSP=%p orig_init=%p",
             g_buffer_length, g_num_buffers, g_orig_setDSP, g_orig_init);
    }
    return g_hooks_installed;
}

// -- JNI exports ------------------------------------------------------------

static char *find_loaded_library(const char *lib_name) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return NULL;
    char line[512]; char *result = NULL;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, lib_name)) {
            char *p = strstr(line, "/");
            if (p) {
                char *e = strchr(p, '\n'); if (e) *e = '\0';
                e = strchr(p, ' '); if (e) *e = '\0';
                result = strdup(p); break;
            }
        }
    }
    fclose(fp);
    return result;
}

JNIEXPORT jint JNICALL
Java_com_nsct_lowirofucker_NativeHook_nativeInstallHook(
        JNIEnv *env, jclass clazz, jstring lib_name, jint buf_len, jint num_bufs) {

    g_buffer_length = (uint32_t)buf_len;
    g_num_buffers   = (int32_t)num_bufs;

    if (g_hooks_installed) {
        LOGI("[FMOD-NATIVE] Already hooked, config: bufLen=%u numBufs=%d",
             g_buffer_length, g_num_buffers);
        return 0;
    }
    if (__atomic_test_and_set((int *)&g_installing, __ATOMIC_ACQ_REL)) {
        return -3; // another thread is installing
    }

    const char *name = (*env)->GetStringUTFChars(env, lib_name, NULL);

    // Record the game's copies before dlopen(); dlopen() from the module
    // namespace may create an additional private copy that we must not hook.
    char *fp = find_loaded_library(name);
    uintptr_t before[16];
    int nb = fp ? collect_lib_bases(fp, before, 16) : 0;

    void *handle = dlopen(name, RTLD_NOW);
    if (!handle && fp) handle = dlopen(fp, RTLD_NOW);
    free(fp);
    (*env)->ReleaseStringUTFChars(env, lib_name, name);

    if (!handle) {
        LOGW("[FMOD-NATIVE] dlopen failed");
        __atomic_clear((int *)&g_installing, __ATOMIC_RELEASE);
        return -1;
    }

    // If the handle points at a copy that did not exist before, it is ours.
    void *sym = dlsym(handle, "_ZN4FMOD6System16setDSPBufferSizeEji");
    Dl_info hi;
    if (sym && dladdr(sym, &hi) && hi.dli_fbase) {
        uintptr_t hb = (uintptr_t)hi.dli_fbase;
        int existed = 0;
        for (int i = 0; i < nb; i++) if (before[i] == hb) existed = 1;
        if (!existed && g_own_base == 0) {
            g_own_base = hb;
            LOGI("[FMOD-NATIVE] own libfmod copy base=%p (will not hook)", (void *)hb);
        }
    }

    try_install_fmod_hooks(handle);
    __atomic_clear((int *)&g_installing, __ATOMIC_RELEASE);
    return g_hooks_installed ? 0 : -2;
}

JNIEXPORT void JNICALL
Java_com_nsct_lowirofucker_NativeHook_nativeUpdateConfig(
        JNIEnv *env, jclass clazz, jint buf_len, jint num_bufs) {
    g_buffer_length = (uint32_t)buf_len;
    g_num_buffers   = (int32_t)num_bufs;
    LOGI("[FMOD-NATIVE] Config: bufLen=%u numBufs=%d", g_buffer_length, g_num_buffers);
}

JNIEXPORT jboolean JNICALL
Java_com_nsct_lowirofucker_NativeHook_nativeIsHookInstalled(JNIEnv *env, jclass c) {
    return g_hooks_installed ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_nsct_lowirofucker_NativeHook_nativeGetHookCallCount(JNIEnv *env, jclass c) {
    return (jint)(g_cnt_setDSP + g_cnt_init + g_cnt_setFmt);
}


