/* project_load_finish must quiesce audio before resetting FX. */
#include <stdio.h>
#include <string.h>

int main(void)
{
    FILE *f = fopen("apps/composer/core/app_sd.c", "rb");
    static char src[1 << 20];
    size_t n;
    char *fn, *q, *s, *restore;
    int ok;

    if (!f) {
        printf("FAIL: app_sd.c not readable\n");
        return 1;
    }
    n = fread(src, 1, sizeof src - 1, f);
    fclose(f);
    src[n] = '\0';
    fn = strstr(src, "UI_SIZE static void project_load_finish(void)");
    if (!fn) {
        printf("FAIL: project_load_finish not found\n");
        return 1;
    }
    q = strstr(fn, "audio_quiesce_for_fx_reset();");
    s = strstr(fn, "fx_setup();");
    restore = strstr(fn, "g_engine_hold = was_hold;");
    ok = q && s && restore && q < s && s < restore;
    printf("test_load_order: %s\n", ok ? "1 checks, 0 failures"
                                      : "FAIL: audio is not quiesced before fx_setup");
    return ok ? 0 : 1;
}
