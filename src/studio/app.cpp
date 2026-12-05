/* KOF Studio: entry point. Command line actions (cli.c), otherwise the editor window. */
#include "studio.h"
#include "platform.h"
#include <stdio.h>
#include <string.h>
extern "C" int studio_cli(int argc, char **argv);
int studio_gui(int argc, char **argv);
extern "C" bool ngl_wide_experimental;   /* widescreen.c: widen games without a working module, unpatched */

int main(int argc, char **argv)
{
    plat_init();
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--wide-experimental")) ngl_wide_experimental = true;
    int r = studio_cli(argc, argv);
    if (r >= 0) return r;
    return studio_gui(argc, argv);
}
