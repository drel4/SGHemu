#ifndef SGH_MA5_BACKEND_H
#define SGH_MA5_BACKEND_H
/* Internal plumbing between the public ma5_hw.h surface and the concrete
 * renderers (proprietary Yamaha DLL, OpenMA5). Not part of the public API. */
#include "ma5_hw.h"

typedef struct {
    const char *name;
    void (*close)(Ma5Hw *);
    unsigned (*read)(Ma5Hw *, int);
    void (*write)(Ma5Hw *, int, unsigned);
    void (*fifo)(Ma5Hw *, unsigned, const uint8_t *, unsigned);
    int (*generate)(Ma5Hw *, unsigned);
    void (*set_mixer)(Ma5Hw *, Ma5PcmMixer, void *);
    void (*pump)(Ma5Hw *);
    void (*set_detune)(Ma5Hw *, int);
    void (*pause)(Ma5Hw *, int);
    void (*reset)(Ma5Hw *);
    void (*parameter)(Ma5Hw *, unsigned, unsigned);
    unsigned (*memory)(Ma5Hw *, unsigned, int);
    unsigned (*pcm_cursor)(Ma5Hw *, unsigned);
    void (*ram_changed)(Ma5Hw *, unsigned, unsigned);
    void (*reg)(Ma5Hw *, unsigned, unsigned, unsigned);
    unsigned (*led_token)(Ma5Hw *);
    int (*irq)(Ma5Hw *);
    int (*stress)(Ma5Hw *);
    Ma5HwStats (*stats)(Ma5Hw *);
    void (*diagnostics)(Ma5Hw *);
    void (*profile_enable)(Ma5Hw *, int);
    Ma5HwProfile (*profile)(Ma5Hw *);
} Ma5BackendOps;

/* Each renderer fills its table and exposes one open() entry point. */
const Ma5BackendOps *ma5_legacy_ops(void);
const Ma5BackendOps *ma5_openma5_ops(void);
Ma5Hw *ma5_legacy_open(const char *dll, const char *wav, int speakers, char *error, unsigned error_size);
Ma5Hw *ma5_openma5_open(const char *dll, const char *wav, int speakers, char *error, unsigned error_size);

/* Which renderer is driving a live handle, for diagnostics and the CLI. */
int ma5_hw_backend(Ma5Hw *hw);
const char *ma5_hw_backend_name(Ma5Hw *hw);

/* Locate a usable OpenMA5.dll next to the executable and write its full path into
   `path`. Returns 1 when one is present and exports the register device, 0
   otherwise. Used so the GUI can offer audio without an explicit import. */
int ma5_hw_find_bundled(char *path, unsigned capacity);
#endif
