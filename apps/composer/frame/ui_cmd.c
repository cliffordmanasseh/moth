#include "ui_cmd.h"

/* Control/UI state: SDRAM, never SRAM .bss (project memory rule). */
#if defined(__arm__)
#define UI_CMD_SDRAM __attribute__((section(".sdram_bss"), aligned(8)))
#else
#define UI_CMD_SDRAM
#endif

static ui_cmd_fn s_fn UI_CMD_SDRAM;
static void *s_user UI_CMD_SDRAM;
static int s_busy UI_CMD_SDRAM;

void ui_cmd_set_sink(ui_cmd_fn fn, void *user)
{
    s_fn = fn;
    s_user = user;
}

static int ui_cmd_send(int op, int a, int b, int c, float value)
{
    int rc;

    if (!s_fn || op < 0 || op >= UI_CMD_COUNT) {
        s_busy = 30;
        return -1;
    }
    rc = s_fn(s_user, op, a, b, c, value);
    if (rc < 0) s_busy = 30;
    else s_busy = 0;
    return rc;
}

int ui_cmd_busy_tick(void)
{
    if (s_busy <= 0) return 0;
    s_busy--;
    return 1;
}

int ui_cmd_session(int op, int track, int a, int b)
{
    return ui_cmd_send(UI_CMD_SESSION, op, track, a, (float)b);
}

int ui_cmd_mute_group(uint16_t mask, int mode)
{
    return ui_cmd_send(UI_CMD_MUTE_GROUP, (int)(mask & 0xFFFFu), mode, 0,
                       0.0f);
}
