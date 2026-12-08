#ifndef _COMPAT_ASM_FB_H
#define _COMPAT_ASM_FB_H
/* mainline 7.2 removed <asm/fb.h>/fb_pgprotect; shim it to a write-combined fb mmap */
#include <linux/mm.h>
#include <linux/fs.h>
static inline void fb_pgprotect(struct file *file, struct vm_area_struct *vma,
				unsigned long off)
{
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
}
#endif
