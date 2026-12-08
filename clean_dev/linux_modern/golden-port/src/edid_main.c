#define _POSIX_C_SOURCE 200809L
#include "vfddc.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    unsigned char bytes[VF_EDID_MAX_SIZE + 1];
    struct vf_edid_info info;
    size_t used = 0;
    int fd, result;
    if (argc != 2 || !strcmp(argv[1], "--help")) {
        fprintf(argc == 2 ? stdout : stderr, "Usage: %s EDID_FILE\nValidates a local 128/256-byte EDID; never opens hardware.\n", argv[0]);
        return argc == 2 ? 0 : 2;
    }
    fd = open(argv[1], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) { perror("EDID open"); return 1; }
    while (used < sizeof(bytes)) {
        ssize_t count = read(fd, bytes + used, sizeof(bytes) - used);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) { perror("EDID read"); close(fd); return 1; }
        if (!count) break;
        used += (size_t)count;
    }
    close(fd);
    result = vf_edid_validate(bytes, (unsigned int)used, &info);
    if (result) { fprintf(stderr, "Invalid or unsupported EDID: %s\n", strerror(-result)); return 1; }
    printf("{\"valid\":true,\"bytes\":%zu,\"version\":%u,\"revision\":%u,"
           "\"blocks\":%u,\"cta_extensions\":%u,\"audio_descriptors\":%u,"
           "\"video_descriptors\":%u,\"hdmi_vendor_block\":%s,"
           "\"preferred_width\":%u,\"preferred_height\":%u,"
           "\"preferred_clock_khz\":%u,\"preferred_interlaced\":%s,"
           "\"hardware_support_verified\":false}\n", used, info.version, info.revision,
           info.blocks, info.cta_extensions, info.audio_descriptors, info.video_descriptors,
           info.hdmi_vendor_block ? "true" : "false", info.preferred_width,
           info.preferred_height, info.preferred_clock_khz, info.preferred_interlaced ? "true" : "false");
    return 0;
}
