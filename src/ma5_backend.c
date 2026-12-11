/* Backend selection for the Yamaha MA device.
 *
 * Two renderers can drive the MA-3/MA-5 register interface:
 *
 *   legacy    the proprietary M5_EmuHw.dll hardware emulator, reached by pinning
 *             a specific DLL build and reading inside it;
 *   OpenMA5   OpenMA5's register-level device, which models the chip's parameter
 *             RAM and packet framing and synthesises with its own engine.
 *
 * The guest firmware is identical either way: it parses its own MMF and streams
 * MA-3 packets to the ports. Only the renderer changes, so the backend is fixed at
 * open time and every entry point forwards through its table.
 *
 * Selection: if the path names an OpenMA5 build (it exports OMA5_GetVersion) the
 * OpenMA5 backend is used; any other loadable DLL is treated as the proprietary
 * one. A path that does not load is an error, never a silent fallback, so a typo
 * cannot change the audio behind the user's back. An empty path prefers
 * OpenMA5.dll beside the executable, which needs no import step.
 */
#define WIN32_LEAN_AND_MEAN
#include "ma5_backend.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef enum { MA5_BACKEND_NONE = 0, MA5_BACKEND_LEGACY = 1, MA5_BACKEND_OPENMA5 = 2 } Ma5BackendId;

static Ma5Hw *active_handle;
static Ma5BackendId active_backend;
static const Ma5BackendOps *active_ops;

static Ma5BackendId classify(const char *dll)
{
    HMODULE m;
    FARPROC p;
    if (!dll || !*dll) return MA5_BACKEND_NONE;
    m = LoadLibraryExA(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) return MA5_BACKEND_NONE;
    p = GetProcAddress(m, "OMA5_GetVersion");
    FreeLibrary(m);
    return p ? MA5_BACKEND_OPENMA5 : MA5_BACKEND_LEGACY;
}

Ma5Hw *ma5_hw_open(const char *dll, const char *wav, int speakers, char *error, unsigned error_size)
{
    Ma5BackendId backend;
    Ma5Hw *hw = NULL;
    char detail[256];

    if (!error) { error = detail; error_size = sizeof(detail); }
    if (!error_size) error_size = sizeof(detail);

    backend = classify(dll);
    if (backend == MA5_BACKEND_NONE) {
        if (dll && *dll) {
            _snprintf(error, error_size, "Cannot open MA DLL: %s", dll);
            return NULL;
        }
        backend = classify("OpenMA5.dll");
        if (backend == MA5_BACKEND_NONE) {
            _snprintf(error, error_size,
                      "No OpenMA5.dll beside the executable; import a Yamaha hardware DLL");
            return NULL;
        }
        dll = "OpenMA5.dll";
    }

    if (backend == MA5_BACKEND_OPENMA5) {
        hw = ma5_openma5_open(dll, wav, speakers, error, error_size);
        active_ops = ma5_openma5_ops();
    } else {
        hw = ma5_legacy_open(dll, wav, speakers, error, error_size);
        active_ops = ma5_legacy_ops();
    }
    if (hw) { active_handle = hw; active_backend = backend; }
    return hw;
}

int ma5_hw_backend(Ma5Hw *hw) { return (hw && hw == active_handle) ? (int)active_backend : (int)MA5_BACKEND_NONE; }

const char *ma5_hw_backend_name(Ma5Hw *hw)
{
    switch (ma5_hw_backend(hw)) {
    case MA5_BACKEND_OPENMA5: return "OpenMA5";
    case MA5_BACKEND_LEGACY: return "Yamaha M5_EmuHw";
    default: return "none";
    }
}

int ma5_hw_find_bundled(char *path, unsigned capacity)
{
    char module[MAX_PATH], candidate[MAX_PATH];
    HMODULE self = NULL;
    DWORD n;
    char *slash;
    if (!path || capacity < 2) return 0;
    /* Resolve against the executable's own directory, not the host CWD: a test
       or shortcut keeps the same working directory but is started from anywhere. */
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(const void *)&ma5_hw_find_bundled, &self))
        return 0;
    n = GetModuleFileNameA(self, module, sizeof(module));
    if (!n || n >= sizeof(module)) return 0;
    slash = strrchr(module, '\\');
    if (!slash) return 0;
    slash[1] = 0;
    if (_snprintf(candidate, sizeof(candidate), "%sOpenMA5.dll", module) < 0) return 0;
    if (classify(candidate) != MA5_BACKEND_OPENMA5) return 0;
    if ((unsigned)_snprintf(path, capacity, "%s", candidate) < 0) return 0;
    return 1;
}

/* Forwarding entry points. Every backend must provide each of these. */
#define OPS(hw) ((hw) == active_handle ? active_ops : NULL)

unsigned ma5_hw_read(Ma5Hw *hw, int data)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->read(hw, data) : 0; }

void ma5_hw_write(Ma5Hw *hw, int data, unsigned value)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->write(hw, data, value); }

void ma5_hw_fifo(Ma5Hw *hw, unsigned selector, const uint8_t *bytes, unsigned length)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->fifo(hw, selector, bytes, length); }

int ma5_hw_generate(Ma5Hw *hw, unsigned frames)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->generate(hw, frames) : 0; }

void ma5_hw_set_mixer(Ma5Hw *hw, Ma5PcmMixer mixer, void *context)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->set_mixer(hw, mixer, context); }

void ma5_hw_pump(Ma5Hw *hw)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->pump(hw); }

void ma5_hw_set_detune(Ma5Hw *hw, int enabled)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->set_detune(hw, enabled); }

void ma5_hw_pause(Ma5Hw *hw, int paused)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->pause(hw, paused); }

void ma5_hw_reset(Ma5Hw *hw)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->reset(hw); }

void ma5_hw_parameter(Ma5Hw *hw, unsigned address, unsigned value)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->parameter(hw, address, value); }

unsigned ma5_hw_memory(Ma5Hw *hw, unsigned address, int full_ram)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->memory(hw, address, full_ram) : 0; }

unsigned ma5_hw_pcm_cursor(Ma5Hw *hw, unsigned voice)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->pcm_cursor(hw, voice) : UINT32_MAX; }

void ma5_hw_ram_changed(Ma5Hw *hw, unsigned address, unsigned length)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->ram_changed(hw, address, length); }

void ma5_hw_register(Ma5Hw *hw, unsigned reg, unsigned value, unsigned bank)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->reg(hw, reg, value, bank); }

unsigned ma5_hw_led_token(Ma5Hw *hw)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->led_token(hw) : 0; }

int ma5_hw_irq(Ma5Hw *hw)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->irq(hw) : 0; }

int ma5_hw_stress(Ma5Hw *hw)
{ const Ma5BackendOps *o = OPS(hw); return o ? o->stress(hw) : 0; }

Ma5HwStats ma5_hw_stats(Ma5Hw *hw)
{
    Ma5HwStats zero = {0};
    const Ma5BackendOps *o = OPS(hw);
    return o ? o->stats(hw) : zero;
}

void ma5_hw_diagnostics(Ma5Hw *hw)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->diagnostics(hw); }

void ma5_hw_profile_enable(Ma5Hw *hw, int enabled)
{ const Ma5BackendOps *o = OPS(hw); if (o) o->profile_enable(hw, enabled); }

Ma5HwProfile ma5_hw_profile(Ma5Hw *hw)
{
    Ma5HwProfile p = {0};
    const Ma5BackendOps *o = OPS(hw);
    return o ? o->profile(hw) : p;
}

void ma5_hw_close(Ma5Hw *hw)
{
    const Ma5BackendOps *o = OPS(hw);
    if (!o) return;
    o->close(hw);
    active_handle = NULL;
    active_ops = NULL;
    active_backend = MA5_BACKEND_NONE;
}
