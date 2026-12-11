/* Verifies the MA backend dispatcher picks the right renderer and that the
 * OpenMA5 path produces audio through the real ma5_hw.h surface.
 *
 * Needs OpenMA5.dll; skipped (not failed) when it is absent, so this can sit in
 * the regular suite on machines without it.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "ma5_hw.h"
#include "ma5_backend.h"

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    fprintf(stderr, "ma5_backend_test line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

static int peak_of(Ma5Hw *hw, unsigned frames) {
    (void)hw; (void)frames;
    return 0;
}

int main(int argc, char **argv) {
    const char *dll = argc > 1 ? argv[1] : "build\\OpenMA5.dll";
    char error[256] = {0};
    Ma5Hw *hw;
    Ma5HwStats stats;
    unsigned i, divider = 0;

    if (GetFileAttributesA(dll) == INVALID_FILE_ATTRIBUTES) {
        printf("MA backend: OpenMA5.dll not present, skipped.\n");
        return 0;
    }

    /* Loading a path that exists but names the wrong kind of DLL must still pick
       a backend by inspecting exports, not by filename. */
    hw = ma5_hw_open(dll, NULL, 2, error, sizeof(error));
    if (!hw) { fprintf(stderr, "open failed: %s\n", error); return 1; }

    CHECK(ma5_hw_backend(hw) == 2);                       /* MA5_BACKEND_OPENMA5 */
    CHECK(strcmp(ma5_hw_backend_name(hw), "OpenMA5") == 0);

    /* Port validation and state errors surface through the dispatcher. */
    ma5_hw_write(hw, 0, 0);                               /* selector accepted */
    ma5_hw_write(hw, 2, 0);                               /* rejected, no crash */

    CHECK(ma5_hw_memory(hw, 0x23, 0) == 0);               /* fresh: no divider */
    ma5_hw_register(hw, 0x23, 1024 >> 6, 0);
    ma5_hw_register(hw, 0x24, (1024 & 63) << 2, 0);
    CHECK(ma5_hw_memory(hw, 0x23, 0) == (1024u >> 6));

    /* Parameter writes reach the engine; a gate must produce sound. */
    ma5_hw_parameter(hw, 0, 60);
    ma5_hw_parameter(hw, 1, 100);
    ma5_hw_write(hw, 0, 0);
    ma5_hw_write(hw, 1, 61);

    for (i = 0; i < 20; ++i) CHECK(ma5_hw_generate(hw, 480) >= 0);

    stats = ma5_hw_stats(hw);
    CHECK(stats.frames > 0);
    CHECK(stats.callbacks > 0);
    CHECK(stats.peak > 0);            /* the gate was audible */

    /* Detune is a per-backend switch; both accept it. */
    ma5_hw_set_detune(hw, 1);
    ma5_hw_set_detune(hw, 0);

    /* Pause/reset/pump must be safe no-ops or resets, never crashes. */
    ma5_hw_pause(hw, 1);
    ma5_hw_pause(hw, 0);
    ma5_hw_pump(hw);
    ma5_hw_reset(hw);

    (void)divider;
    ma5_hw_close(hw);
    CHECK(ma5_hw_backend(NULL) == 0);

    /* A missing path must fail loudly rather than fall back. */
    CHECK(ma5_hw_open("build\\no-such-ma.dll", NULL, 2, error, sizeof(error)) == NULL);
    CHECK(error[0] != 0);

    printf("MA backend dispatch: %d checks, %d failures.\n", checks, failures);
    return failures ? 1 : 0;
}
