/* luxspd: gdx2d.c (with stb_image) is compiled with malloc/free/realloc/calloc renamed to
 * these (ls_gl.c), so pixel memory is refcounted and shared with textures. */
#include <stddef.h>
void *ls_pix_malloc(size_t n);
void *ls_pix_calloc(size_t n, size_t m);
void *ls_pix_realloc(void *p, size_t n);
void ls_pix_free(void *p);
#include <stdint.h>
int32_t ls_pix_scale(void *p);
void ls_pix_set_scale(void *p, int32_t scale);
