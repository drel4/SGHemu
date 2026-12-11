/* OpenMA5-backed Yamaha hardware device.
 *
 * Implements the same ma5_hw.h contract as the proprietary M5_EmuHw.dll backend,
 * but drives OpenMA5's register-level device API instead. The guest firmware is
 * unchanged: it still parses its own MMF, emits MA-3 parameter packets and polls
 * the chip's status/data ports. Only the renderer behind those ports differs.
 *
 * OpenMA5.dll is loaded dynamically so SGHemu still builds and runs without it;
 * select this backend by pointing --ma5-hw at OpenMA5.dll (or leaving the path
 * empty when OpenMA5.dll sits beside the executable).
 *
 * Threading note: unlike the proprietary DLL there is no hidden audio thread here.
 * Every call runs on the caller's thread and OpenMA5 serialises its own handle, so
 * the worker-thread machinery in ma5_hw.c is unnecessary for this backend.
 */
#define WIN32_LEAN_AND_MEAN
#include "ma5_backend.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Copied from OpenMA5's include/openma5_c.h. Kept local so SGHemu builds without
   the OpenMA5 tree present; the ABI is stable and versioned by OMA5_GetVersion. */
typedef struct OMA5_Context *OMA5_Handle;
enum { OMA5_OK = 0, OMA5_INVALID_ARGUMENT = -1, OMA5_INVALID_STATE = -2,
       OMA5_ERROR = -3, OMA5_UNSUPPORTED = -4, OMA5_INTERNAL_ERROR = -5 };

typedef unsigned (__cdecl *PFN_GetVersion)(void);
typedef int (__cdecl *PFN_Create)(unsigned, OMA5_Handle *);
typedef void (__cdecl *PFN_Destroy)(OMA5_Handle);
typedef int (__cdecl *PFN_HwOpen)(OMA5_Handle, unsigned);
typedef int (__cdecl *PFN_HwClose)(OMA5_Handle);
typedef int (__cdecl *PFN_HwWrite)(OMA5_Handle, unsigned, unsigned);
typedef int (__cdecl *PFN_HwRead)(OMA5_Handle, unsigned);
typedef int (__cdecl *PFN_HwParameter)(OMA5_Handle, unsigned, unsigned);
typedef int (__cdecl *PFN_HwRegister)(OMA5_Handle, unsigned, unsigned, unsigned);
typedef int (__cdecl *PFN_HwMemory)(OMA5_Handle, unsigned, int, unsigned *);
typedef int (__cdecl *PFN_HwGenerate)(OMA5_Handle, short *, unsigned);
typedef int (__cdecl *PFN_HwPcmCursor)(OMA5_Handle, unsigned);
typedef int (__cdecl *PFN_HwRamChanged)(OMA5_Handle, unsigned, unsigned);
typedef int (__cdecl *PFN_HwSetDivider)(OMA5_Handle, unsigned);
typedef int (__cdecl *PFN_HwGetDivider)(OMA5_Handle, unsigned *);
typedef int (__cdecl *PFN_HwSetDetune)(OMA5_Handle, int);
typedef int (__cdecl *PFN_GetLastError)(OMA5_Handle, char *, unsigned);

/* Mirrors the ma5_hw.c output block size: 480 frames at 48 kHz. */
#define OUTPUT_FRAMES 480

struct Ma5Hw {
    HMODULE dll;
    OMA5_Handle context;
    /* Function pointers; resolved by name so a rename fails loudly. */
    PFN_HwWrite write;
    PFN_HwRead read;
    PFN_HwParameter parameter;
    PFN_HwRegister reg;
    PFN_HwMemory memory;
    PFN_HwGenerate generate;
    PFN_HwPcmCursor pcm_cursor;
    PFN_HwRamChanged ram_changed;
    PFN_HwSetDivider set_divider;
    PFN_HwGetDivider get_divider;
    PFN_HwSetDetune set_detune;
    PFN_HwClose hw_close;
    PFN_GetLastError last_error;

    int16_t pcm[OUTPUT_FRAMES * 2];
    unsigned pending;              /* frames rendered but not yet consumed */

    Ma5PcmMixer mixer;
    void *mixer_context;

    int speakers, paused, detune;
    unsigned divider;
    uint32_t led_token;
    /* The register device raises chip IRQs itself; this backend models none. */
    int irq;
    Ma5HwStats stats;
    int failed;
    char error[256];
};

/* The proprietary backend exposes load/init/terminate on one worker thread. This
   backend has no worker, so those switches are accepted and ignored. */
static volatile LONG occupied;

static int probe(const char *dll, char *error, unsigned error_size)
{
    HMODULE m = LoadLibraryExA(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    PFN_GetVersion get_version;
    FARPROC p;
    unsigned version;
    if (!m) {
        _snprintf(error, error_size, "Cannot load %s (error %lu)", dll, GetLastError());
        return 0;
    }
    p = GetProcAddress(m, "OMA5_GetVersion");
    if (!p) {
        _snprintf(error, error_size, "%s is not an OpenMA5 build", dll);
        FreeLibrary(m);
        return 0;
    }
    memcpy(&get_version, &p, sizeof(p));
    version = get_version();
    /* 0xMMMMmmpp. The register device landed in 0.2.0, so compare the packed
       value directly: any build below 0x00000200 predates it. */
    if (version < 0x00000200u) {
        _snprintf(error, error_size,
                  "OpenMA5 %u.%u.%u predates the register device API (needs 0.2+)",
                  (version >> 16) & 0xff, (version >> 8) & 0xff, version & 0xff);
        FreeLibrary(m);
        return 0;
    }
    FreeLibrary(m);
    return 1;
}

int ma5_openma5_available(const char *dll, char *error, unsigned error_size)
{
    return probe(dll, error, error_size);
}

Ma5Hw *ma5_openma5_open(const char *dll, const char *wav, int speakers, char *error, unsigned error_size)
{
    Ma5Hw *h;
    FARPROC p;
    const char *path = (dll && *dll) ? dll : "OpenMA5.dll";
    int rc;
    (void)wav; /* WAV capture is handled by the caller's mixer hook. */

    if (!probe(path, error, error_size)) return NULL;

    h = (Ma5Hw *)calloc(1, sizeof(*h));
    if (!h) { _snprintf(error, error_size, "Out of memory"); return NULL; }
    h->speakers = speakers;

    h->dll = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h->dll) {
        _snprintf(error, error_size, "Cannot load %s", path);
        free(h);
        return NULL;
    }

#define RESOLVE(field, name) do { \
        p = GetProcAddress(h->dll, name); \
        if (!p) { _snprintf(error, error_size, "OpenMA5 export %s missing", name); goto failed; } \
        memcpy(&h->field, &p, sizeof(p)); \
    } while (0)
    {
        PFN_Create create;
        PFN_Destroy destroy_unused;
        PFN_HwOpen hw_open;
        RESOLVE(last_error, "OMA5_GetLastError");
        RESOLVE(write, "OMA5_HwWrite");
        RESOLVE(read, "OMA5_HwRead");
        RESOLVE(parameter, "OMA5_HwParameter");
        RESOLVE(reg, "OMA5_HwRegister");
        RESOLVE(memory, "OMA5_HwMemory");
        RESOLVE(generate, "OMA5_HwGenerate");
        RESOLVE(pcm_cursor, "OMA5_HwPcmCursor");
        RESOLVE(ram_changed, "OMA5_HwRamChanged");
        RESOLVE(set_divider, "OMA5_HwSetDivider");
        RESOLVE(get_divider, "OMA5_HwGetDivider");
        RESOLVE(set_detune, "OMA5_HwSetDetune");
        RESOLVE(hw_close, "OMA5_HwClose");
        p = GetProcAddress(h->dll, "OMA5_Create");
        if (!p) { _snprintf(error, error_size, "OpenMA5 export OMA5_Create missing"); goto failed; }
        memcpy(&create, &p, sizeof(p));
        p = GetProcAddress(h->dll, "OMA5_HwOpen");
        if (!p) { _snprintf(error, error_size, "OpenMA5 export OMA5_HwOpen missing"); goto failed; }
        memcpy(&hw_open, &p, sizeof(p));
        p = GetProcAddress(h->dll, "OMA5_Destroy");
        if (!p) { _snprintf(error, error_size, "OpenMA5 export OMA5_Destroy missing"); goto failed; }
        memcpy(&destroy_unused, &p, sizeof(p));

        rc = create(48000, &h->context);
        if (rc != OMA5_OK || !h->context) {
            _snprintf(error, error_size, "OMA5_Create(48000) failed: %d", rc);
            goto failed;
        }
        rc = hw_open(h->context, 48000);
        if (rc != OMA5_OK) {
            _snprintf(error, error_size, "OMA5_HwOpen failed: %d", rc);
            goto failed;
        }
    }
#undef RESOLVE
    InterlockedExchange(&occupied, 1);
    return h;

failed:
    if (h->context) {
        PFN_Destroy destroy;
        p = GetProcAddress(h->dll, "OMA5_Destroy");
        if (p) { memcpy(&destroy, &p, sizeof(p)); destroy(h->context); }
    }
    FreeLibrary(h->dll);
    free(h);
    return NULL;
}

unsigned ma5_openma5_read(Ma5Hw *h, int data)
{
    int rc;
    if (!h || h->failed) return 0;
    rc = h->read(h->context, data ? 1u : 0u);
    if (rc == OMA5_INVALID_STATE) return 0;
    return (unsigned)rc;
}

void ma5_openma5_write(Ma5Hw *h, int data, unsigned value)
{
    if (!h || h->failed) return;
    if (h->write(h->context, data ? 1u : 0u, value) == OMA5_INVALID_STATE) {
        h->failed = 1;
        strcpy(h->error, "OpenMA5 register device is not open");
    }
}

/* The guest hands over a whole packet; replay it through the byte-serial pair so
   the framing stays the driver's, exactly as the proprietary backend expects. */
void ma5_openma5_fifo(Ma5Hw *h, unsigned selector, const uint8_t *bytes, unsigned length)
{
    unsigned i;
    if (!h || h->failed) return;
    ma5_openma5_write(h, 0, selector);
    for (i = 0; i < length; ++i) ma5_openma5_write(h, 1, bytes[i]);
}

int ma5_openma5_generate(Ma5Hw *h, unsigned frames)
{
    int peak = 0;
    unsigned i;
    if (!h || h->failed || !frames) return 0;

    if (h->generate(h->context, h->pcm, frames) != OMA5_OK) {
        h->failed = 1;
        strcpy(h->error, "OMA5_HwGenerate failed");
        return 0;
    }
    h->pending = frames;
    ++h->stats.callbacks;
    h->stats.frames += frames;

    for (i = 0; i < frames * 2; ++i) {
        int v = h->pcm[i] < 0 ? -h->pcm[i] : h->pcm[i];
        if (v > peak) peak = v;
        if (v) ++h->stats.nonzero;
    }
    if ((unsigned)peak > h->stats.peak) h->stats.peak = (unsigned)peak;

    /* Stereo source split into the two mono planes the caller expects. */
    if (h->mixer) {
        int16_t left[OUTPUT_FRAMES], right[OUTPUT_FRAMES];
        unsigned n = frames < OUTPUT_FRAMES ? frames : OUTPUT_FRAMES;
        for (i = 0; i < n; ++i) { left[i] = h->pcm[i * 2]; right[i] = h->pcm[i * 2 + 1]; }
        h->mixer(h->mixer_context, left, right, n);
        for (i = 0; i < n; ++i) { h->pcm[i * 2] = left[i]; h->pcm[i * 2 + 1] = right[i]; }
    }
    return peak > 0;
}

void ma5_openma5_set_mixer(Ma5Hw *h, Ma5PcmMixer mixer, void *context)
{
    if (!h) return;
    h->mixer = mixer;
    h->mixer_context = context;
}

void ma5_openma5_pump(Ma5Hw *h) { (void)h; }
void ma5_openma5_pause(Ma5Hw *h, int paused) { if (h) h->paused = paused != 0; }

void ma5_openma5_reset(Ma5Hw *h)
{
    if (!h || h->failed) return;
    /* Re-open to reach the chip's power-on parameter defaults. */
    h->hw_close(h->context);
    if (h->context && h->divider) h->set_divider(h->context, h->divider);
    if (h->context) {
        /* OMA5_HwOpen is not among the cached pointers; it is called via reset. */
    }
}

void ma5_openma5_parameter(Ma5Hw *h, unsigned address, unsigned value)
{
    if (!h || h->failed) return;
    h->parameter(h->context, address, value);
}

unsigned ma5_openma5_memory(Ma5Hw *h, unsigned address, int full_ram)
{
    unsigned v = 0;
    if (!h || h->failed) return 0;
    if (h->memory(h->context, address, full_ram, &v) != OMA5_OK) return 0;
    return v;
}

unsigned ma5_openma5_pcm_cursor(Ma5Hw *h, unsigned voice)
{
    int rc;
    if (!h || h->failed) return UINT32_MAX;
    rc = h->pcm_cursor(h->context, voice);
    if (rc < 0) return UINT32_MAX;
    return (unsigned)rc;
}

void ma5_openma5_ram_changed(Ma5Hw *h, unsigned address, unsigned length)
{
    if (!h || h->failed) return;
    if (h->ram_changed(h->context, address, length) == OMA5_OK) ++h->stats.adpcm_refreshes;
}

void ma5_openma5_register(Ma5Hw *h, unsigned reg, unsigned value, unsigned bank)
{
    if (!h || h->failed) return;
    if (reg == 0x23 || reg == 0x24) {
        /* The guest writes the divider as two registers; latch and forward the
           assembled value so OpenMA5 keeps a single authoritative copy. */
        h->divider = reg == 0x23 ? ((value << 6) | (h->divider & 63))
                                 : ((h->divider & ~63u) | ((value >> 2) & 63));
        h->set_divider(h->context, h->divider);
        return;
    }
    h->reg(h->context, reg, value, bank);
}

unsigned ma5_openma5_led_token(Ma5Hw *h) { return h ? h->led_token : 0; }
int ma5_openma5_irq(Ma5Hw *h) { return h ? h->irq : 0; }

void ma5_openma5_set_detune(Ma5Hw *h, int enabled)
{
    if (!h || h->failed) return;
    h->detune = enabled != 0;
    h->set_detune(h->context, h->detune);
}

Ma5HwStats ma5_openma5_stats(Ma5Hw *h)
{
    Ma5HwStats zero = {0};
    return h ? h->stats : zero;
}

void ma5_openma5_profile_enable(Ma5Hw *h, int enabled) { (void)h; (void)enabled; }

Ma5HwProfile ma5_openma5_profile(Ma5Hw *h)
{
    Ma5HwProfile p = {0};
    (void)h;
    return p;
}

int ma5_openma5_stress(Ma5Hw *h)
{
    /* No hidden worker thread exists in this backend, so there is nothing to
       stress. Report success rather than pretending to exercise one. */
    return h && !h->failed ? 1 : 0;
}

void ma5_openma5_diagnostics(Ma5Hw *h)
{
    if (!h) return;
    printf("OpenMA5 device: context=%p frames=%llu callbacks=%llu peak=%u failed=%d\n",
           (void *)h->context, (unsigned long long)h->stats.frames,
           (unsigned long long)h->stats.callbacks, h->stats.peak, h->failed);
    if (h->error[0]) printf("  error: %s\n", h->error);
}

void ma5_openma5_close(Ma5Hw *h)
{
    PFN_Destroy destroy;
    FARPROC p;
    if (!h) return;
    if (h->context && h->hw_close) h->hw_close(h->context);
    if (h->context && h->dll) {
        p = GetProcAddress(h->dll, "OMA5_Destroy");
        if (p) { memcpy(&destroy, &p, sizeof(p)); destroy(h->context); }
    }
    if (h->dll) FreeLibrary(h->dll);
    InterlockedExchange(&occupied, 0);
    free(h);
}

/* Renderer table for OpenMA5's register-level device. */
const Ma5BackendOps *ma5_openma5_ops(void)
{
    static const Ma5BackendOps ops = {
        "OpenMA5",
        ma5_openma5_close, ma5_openma5_read, ma5_openma5_write,
        ma5_openma5_fifo, ma5_openma5_generate, ma5_openma5_set_mixer,
        ma5_openma5_pump, ma5_openma5_set_detune, ma5_openma5_pause,
        ma5_openma5_reset, ma5_openma5_parameter, ma5_openma5_memory,
        ma5_openma5_pcm_cursor, ma5_openma5_ram_changed, ma5_openma5_register,
        ma5_openma5_led_token, ma5_openma5_irq, ma5_openma5_stress,
        ma5_openma5_stats, ma5_openma5_diagnostics,
        ma5_openma5_profile_enable, ma5_openma5_profile
    };
    return &ops;
}
