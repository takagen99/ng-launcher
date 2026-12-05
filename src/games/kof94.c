/* STUDIO: the KOF94 module (src/widescreen.c has the registry). Under investigation (docs/KOF94-NOTES.md):
 * no program patches yet, so KOF94 plays in 4:3 unless --wide-experimental widens it unpatched. */
#include "widescreen.h"
#include <strings.h>

static bool kof94_match(const char *set) { return !strcasecmp(set, "kof94"); }

const WideModule wide_kof94 = {
    .name = "kof94",
    .match = kof94_match,
    .patch = NULL,
    .extend = NULL,
    .frame = NULL,
    .shadow_palette = -1,
};
