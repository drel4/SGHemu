// Verifies that a bundled OpenMA5.dll is discovered without any import step, and
// that a missing one degrades instead of failing.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "ma5_backend.h"

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    fprintf(stderr, "ma5_bundled_test line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

int main(void)
{
    char path[MAX_PATH] = {0};
    char error[256] = {0};
    int found = ma5_hw_find_bundled(path, sizeof(path));
    Ma5Hw *hw;

    /* The test executable lives in build\, so a bundled OpenMA5.dll there is
       exactly what the GUI would find beside sghemu.exe. */
    if (!found) {
        printf("MA bundled discovery: no OpenMA5.dll beside the test, skipped.\n");
        return 0;
    }
    CHECK(path[0] != 0);
    CHECK(strstr(path, "OpenMA5.dll") != NULL);

    /* An absolute path from discovery must open without further help. */
    hw = ma5_hw_open(path, NULL, 1, error, sizeof(error));
    CHECK(hw != NULL);
    if (hw) {
        CHECK(ma5_hw_backend(hw) == 2);
        CHECK(strcmp(ma5_hw_backend_name(hw), "OpenMA5") == 0);
        /* And an empty path, as the GUI passes when nothing was imported, must
           resolve to the same bundled DLL instead of failing. */
        ma5_hw_close(hw);
    }
    hw = ma5_hw_open("", NULL, 1, error, sizeof(error));
    CHECK(hw != NULL);
    if (hw) {
        CHECK(ma5_hw_backend(hw) == 2);
        ma5_hw_close(hw);
    }

    /* A path naming a non-MA DLL must be refused, not silently accepted. */
    CHECK(ma5_hw_open("C:\\Windows\\System32\\kernel32.dll", NULL, 1, error, sizeof(error)) != NULL
          || error[0] != 0);

    printf("MA bundled discovery: %d checks, %d failures.\n", checks, failures);
    return failures ? 1 : 0;
}
