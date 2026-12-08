/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: JPEG textures (libjpeg-turbo).
 *
 * Most Luanti content is PNG, but some games ship photographs as JPEG: the ground of Extra
 * Ordinance is thirteen 1024 px ones, 4 MB each once decoded, and without a JPEG decoder its
 * world was black under a list of errors. The projector shows a few hundred pixels across and has
 * 76 MiB, so a picture is reduced while it is decoded (libjpeg's DCT scaling: 1/2, 1/4 or 1/8)
 * until its longer side fits LA_JPEG_SIDE, the size luxcdb's cap256 gives PNG textures, and the
 * decoder writes 32-bit pixels straight into the image: a 1024 px texture costs 256 KiB. */
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <new>
#include <jpeglib.h>
#include "IImageLoader.h"
#include "IReadFile.h"
#include "CImage.h"
#include "coreutil.h"
#include "os.h"

#define LA_JPEG_SIDE 256

namespace video
{
namespace
{
struct la_jpeg_error
{
	struct jpeg_error_mgr pub;
	jmp_buf jump;
	char message[JMSG_LENGTH_MAX];
};

void la_jpeg_fail(j_common_ptr cinfo)
{
	la_jpeg_error *e = (la_jpeg_error *)cinfo->err;

	(*cinfo->err->format_message)(cinfo, e->message);
	longjmp(e->jump, 1);
}

void la_jpeg_warning(j_common_ptr) {}	/* corrupt-data warnings: the picture is still shown */

class CLaJPGLoader : public IImageLoader
{
public:
	bool isALoadableFileExtension(const io::path &filename) const override
	{
		return core::hasFileExtension(filename, "jpg", "jpeg");
	}

	bool isALoadableFileFormat(io::IReadFile *file) const override
	{
		unsigned char magic[3];

		return file && file->seek(0) && file->read(magic, 3) == 3 && !memcmp(magic, "\xFF\xD8\xFF", 3);
	}

	IImage *loadImage(io::IReadFile *file) const override
	{
		struct jpeg_decompress_struct cinfo;
		la_jpeg_error err;
		IImage *volatile image = nullptr;
		u8 *volatile input = nullptr;
		size_t size;

		if (!file || !file->seek(0) || !(size = file->getSize()))
			return nullptr;
		input = new (std::nothrow) u8[size];
		if (!input || file->read(input, size) != size) {
			delete[] input;
			return nullptr;
		}
		cinfo.err = jpeg_std_error(&err.pub);
		err.pub.error_exit = la_jpeg_fail;
		err.pub.output_message = la_jpeg_warning;
		if (setjmp(err.jump)) {
			char line[JMSG_LENGTH_MAX + 300];

			snprintf(line, sizeof(line), "JPEG %s: %s", file->getFileName().c_str(), err.message);
			os::Printer::log(line, ELL_ERROR);
			jpeg_destroy_decompress(&cinfo);
			if (image)
				image->drop();
			delete[] input;
			return nullptr;
		}
		jpeg_create_decompress(&cinfo);
		jpeg_mem_src(&cinfo, input, size);
		jpeg_read_header(&cinfo, TRUE);
		if (!checkImageDimensions(cinfo.image_width, cinfo.image_height)) {
			snprintf(err.message, sizeof(err.message), "unreasonable size %ux%u", cinfo.image_width,
					cinfo.image_height);
			longjmp(err.jump, 1);
		}
		cinfo.out_color_space = JCS_EXT_BGRA;	/* B, G, R, 255 in memory: ECF_A8R8G8B8 */
		cinfo.do_fancy_upsampling = FALSE;
		cinfo.scale_num = 1;
		cinfo.scale_denom = 1;
		while (cinfo.scale_denom < 8 && (cinfo.image_width > cinfo.image_height ? cinfo.image_width :
				cinfo.image_height) > LA_JPEG_SIDE * cinfo.scale_denom)
			cinfo.scale_denom *= 2;
		jpeg_start_decompress(&cinfo);
		image = new CImage(ECF_A8R8G8B8, core::dimension2d<u32>(cinfo.output_width, cinfo.output_height));
		while (cinfo.output_scanline < cinfo.output_height) {
			JSAMPROW row = (u8 *)image->getData() + (size_t)cinfo.output_scanline * image->getPitch();

			jpeg_read_scanlines(&cinfo, &row, 1);
		}
		jpeg_finish_decompress(&cinfo);
		jpeg_destroy_decompress(&cinfo);
		delete[] input;
		return image;
	}
};
} // namespace

IImageLoader *createImageLoaderJPG()
{
	return new CLaJPGLoader();
}
} // namespace video
