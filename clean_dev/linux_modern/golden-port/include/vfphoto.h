#ifndef VFPHOTO_H
#define VFPHOTO_H

#include <stddef.h>
#include <stdint.h>

struct vf_photo { uint32_t *pixels; unsigned width, height; };
int vf_photo_load(struct vf_photo *photo, int fd, char *error, size_t size);
void vf_photo_free(struct vf_photo *photo);

#endif
