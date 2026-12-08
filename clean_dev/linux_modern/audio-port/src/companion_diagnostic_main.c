#define _GNU_SOURCE
/* Compile a separate executable from the exact production ownership entrypoint.
 * Its only mode maps to the isolated diagnostic callback. The normal daemon's
 * source, IPC server, fresh_epoch policy and binary remain unchanged. */
#include "vfcompanion_diagnostic.h"
#define main vfco_owner_entrypoint
#define vfco_server_run vfco_diagnostic_run
#include "companion_daemon.c"
#undef vfco_server_run
#undef main

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--selftest"))
        return vf_audio_probe_main(argc, argv);
    if (argc != 2 || (strcmp(argv[1], "--spo-preview") && strcmp(argv[1], "--audit"))) {
        fprintf(stderr, "usage: vf-companion-audio-diag --audit|--spo-preview|--selftest\n"
                "explicit diagnostic; PCM <=128/250ms; companion result UNKNOWN; epoch unresolved\n");
        return 2;
    }
    char *owned[] = {argv[0], !strcmp(argv[1], "--audit") ? "--audit" : "--foreground", NULL};
    return vfco_owner_entrypoint(2, owned);
}
