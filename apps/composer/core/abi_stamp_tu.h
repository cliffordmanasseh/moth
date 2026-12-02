#ifndef COMPOSER_ABI_STAMP_TU_H
#define COMPOSER_ABI_STAMP_TU_H

/* Force-included into every app translation unit by apps/composer/Makefile
 * (-include), so even the objects whose own headers do not define a shared
 * struct carry a stamp.  tools/check_abi.py --expect <n> then proves that
 * every object in the link was compiled by the current rules: an object left
 * over from an older tree has no stamp and the count no longer matches
 * $(words $(APP_SRC)).
 *
 * The value is intentionally constant; the per-header stamps in ui_mode.h and
 * gen_board_page.h carry the layout words.
 */
#include "abi_stamp.h"

COMPOSER_ABI_STAMP(composer_abi_tu, 0x0C0DB007u);

#endif /* COMPOSER_ABI_STAMP_TU_H */
