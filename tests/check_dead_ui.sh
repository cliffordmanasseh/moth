#!/bin/sh
# Grep gate: the PERFORM, DECKS/setlist, HELP and old CLIPS launcher pages are
# gone.  No screen file, symbol, flag, pad or UI command may come back.
set -eu
R=$(cd "$(dirname "$0")/.." && pwd)
cd "$R"

fail=0

for f in apps/composer/ui_perform.c apps/composer/ui_perform.h \
         apps/composer/ui_song.c apps/composer/ui_song.h \
         apps/composer/ui_set.c apps/composer/ui_set.h \
         apps/composer/ui_clips.c apps/composer/ui_clips.h \
         apps/composer/ui_help.c apps/composer/ui_help.h \
         apps/composer/ui_help_data.h \
         tools/gen_ux_help.py; do
    if [ -e "$f" ]; then
        echo "dead-ui: $f still exists"
        fail=1
    fi
done

if grep -rnE '\b(PERFORM|DECKS)\b|ui_(song|set|clips|help)\b|g_u1_(perform|clips)_overlay|UI_COL_DEST_(PERFORM|HELP)|UI_CMD_(PLAY_SONG|SET_CUE|SONG_JUMP)' \
    apps/composer --include='*.c' --include='*.h'; then
    echo "dead-ui: retired screen reference in apps/composer"
    fail=1
fi

# The SELECT and OCT+ pads were removed: their
# slots, state and multi-select backend must not come back.
if grep -rnE 'UI_COL_DEST_(SELECT|OCT_UP|OCT_DOWN)|select_held|step_sel_mask|composer_step_selection_|CMD_STEP_NUDGE' \
    apps/composer rt tests --include='*.c' --include='*.h'; then
    echo "dead-ui: retired SELECT/OCT+ reference"
    fail=1
fi

# The one SESSION mode and the record/FX pads must exist; CLIPS and PATTERNS
# are pages of SESSION now, not separate modes.
grep -q 'UI_MODE_SESSION' apps/composer/control/mapping.h || { echo "dead-ui: UI_MODE_SESSION missing"; fail=1; }
if grep -qE 'UI_MODE_(CLIPS|PATTERNS)' apps/composer/control/mapping.h; then
    echo "dead-ui: old CLIPS/PATTERNS modes came back"
    fail=1
fi
grep -q 'UI_MODE_SONG' apps/composer/control/mapping.h || { echo "dead-ui: UI_MODE_SONG missing"; fail=1; }
grep -q '"SESSION"' apps/composer/control/mapping.c || { echo "dead-ui: SESSION pad missing"; fail=1; }
grep -q 'UI_COL_DEST_REC' apps/composer/control/mapping.c || { echo "dead-ui: REC pad missing"; fail=1; }
grep -q 'UI_COL_DEST_OV_FX' apps/composer/control/mapping.c || { echo "dead-ui: FX pad missing"; fail=1; }


# The performance fill is retired: no command, no
# fill-flagged pattern, no FILL/!FILL condition, no GEN RESEED or quick fill.
if grep -rnE 'CMD_PLAY_FILL|UI_CMD_PLAY_FILL|UI_PAT_FIELD_FILL|play_set_fill|GEN_FILL_RESEED|GEN_ACT_(RESEED|STEP_FILL)|gen_board_step_fill|gen_board_fill_action|SEQ_COND_FILL|PROJ_COND_(NOT_)?FILL|step_fill_mask|fill_saved' \
    apps model seq rt --include='*.c' --include='*.h'; then
    echo "dead-ui: retired performance-fill reference"
    fail=1
fi

# The current layout moved the section pads to column 19 (MOD 19/R3, FILTER 19/R2)
# and REC to 18/R0.  No doc, help or status string may point at an old pad.
if grep -rnE '18/7|18 ?R7|column 18,? row 7|col(umn)? 18 R7|19/4' \
    apps tests tools --include='*.c' --include='*.h' \
    --include='*.md' --include='*.py' --include='*.sh' \
    --exclude-dir=build --exclude-dir=reports --exclude=check_dead_ui.sh; then
    echo "dead-ui: stale pad reference (old MOD 18/7 or old REC 19/4)"
    fail=1
fi

# The full-screen REC count-in view and the "COMING" placeholder are gone:
# a count-in keeps the active page and shows in the header context.
for f in ui/bt/bt_sample_seq.c ui/bt/bt_sample_seq.h; do
    if [ -e "$f" ]; then
        echo "dead-ui: $f still exists"
        fail=1
    fi
done
if grep -rnE 'bt_render_seq_record|bt_seq_record_view_t|bt_sample_seq|composer_rec_screen_owns_ui|COMPOSER_HAS_REC_SCREEN|bt_render_coming|bt_coming_view_t|coming_milestone|coming_sub' \
    apps ui tests tools Makefile --include='*.c' --include='*.h' --include='*.mk' --include='Makefile'; then
    echo "dead-ui: retired REC count-in / COMING screen reference"
    fail=1
fi
grep -q 'bt_count_in_mark((unsigned)g_u1.rec_count_in_remaining)' apps/composer/core/app_screen.c || { echo "dead-ui: count-in header mark missing"; fail=1; }

[ "$fail" -eq 0 ] && echo "dead-ui: clean (no PERFORM/DECKS/old CLIPS/HELP references)"
exit "$fail"
