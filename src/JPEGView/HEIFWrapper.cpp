#include "stdafx.h"

#include "HEIFWrapper.h"
#include "MaxImageDef.h"
#include "ICCProfileTransform.h"
#include "BasicProcessing.h"

// ICC profile created from the nclx color profile (color primaries and transfer characteristics, e.g. Display P3)
// of an image without ICC profile, empty if the image has no nclx profile or is sRGB
static std::vector<unsigned char> GetCICPProfile(heif::ImageHandle& handle, const heif::Image& image) {
	int nPrimaries = -1, nTransfer = -1, nMatrix = -1, nFullRange = -1;
	bool bNclxBox = false;
	heif_color_profile_nclx* nclx = NULL;
	heif_error error = heif_image_handle_get_nclx_color_profile(handle.get_raw_image_handle(), &nclx);
	if (error.code == heif_error_Ok && nclx != NULL) {
		nPrimaries = nclx->color_primaries;
		nTransfer = nclx->transfer_characteristics;
		nMatrix = nclx->matrix_coefficients;
		nFullRange = nclx->full_range_flag ? 1 : 0;
		bNclxBox = true;
	}
	if (nclx != NULL) {
		heif_nclx_color_profile_free(nclx);
	}
	if (nPrimaries < 0) {
		// nclx profile stored in the bitstream instead of a colr box
		try {
			heif::ColorProfile_nclx imageNclx = image.get_nclx_color_profile();
			nPrimaries = imageNclx.get_color_primaries();
			nTransfer = imageNclx.get_transfer_characteristics();
			nMatrix = imageNclx.get_matrix_coefficients();
			nFullRange = imageNclx.is_full_range() ? 1 : 0;
		} catch (...) {}
	}
	if (nPrimaries < 0) {
		return std::vector<unsigned char>();
	}
	// sRGB too (no profile): what the values are recognized as is shown in the About dialog
	if (!ICCProfileTransform::IsUnspecifiedCICP(nPrimaries, nTransfer)) {
		ICCProfileTransform::SetColorSource(bNclxBox ? ICCProfileTransform::COLOR_SOURCE_NCLX : ICCProfileTransform::COLOR_SOURCE_BITSTREAM_CICP,
			CString(), ICCProfileTransform::DescribeCICP(nPrimaries, nTransfer, nMatrix, nFullRange));
	}
	return ICCProfileTransform::CreateProfileFromCICP(nPrimaries, nTransfer);
}

void * HeifReader::ReadImage(int &width,
					   int &height,
					   int &nchannels,
					   int &frame_count,
					   void* &exif_chunk,
					   bool &outOfMemory,
					   int frame_index,
					   const void *buffer,
					   int sizebytes,
					   void** ppBGRA16,
					   int* pBitDepth)
{
	if (ppBGRA16 != NULL) {
		*ppBGRA16 = NULL;
	}
	outOfMemory = false;
	width = height = 0;
	nchannels = 4;

	unsigned char* pPixelData = NULL;
	exif_chunk = NULL;

	heif::Context context;
	context.read_from_memory_without_copy(buffer, sizebytes);
	frame_count = context.get_number_of_top_level_images();
	heif_item_id item_id = context.get_list_of_top_level_image_IDs().at(frame_index);
	heif::ImageHandle handle = context.get_image_handle(item_id);
	// height = handle.get_height();
	// width = handle.get_width();
	// PreciseDisplayColors=true: images with more than 8 bits per channel are decoded with their bit depth, for the 16 bit
	// copy of the pixels if they stay in their color space (no transform, see below)
	bool b16 = ppBGRA16 != NULL && handle.get_luma_bits_per_pixel() > 8 && ICCProfileTransform::KeepPrecisePixels();
	if (pBitDepth != NULL) {
		*pBitDepth = handle.get_luma_bits_per_pixel();
	}
	heif::Image image = handle.decode_image(heif_colorspace_RGB, b16 ? heif_chroma_interleaved_RRGGBBAA_LE : heif_chroma_interleaved_RGBA);
	int stride;
	uint8_t* data = image.get_plane(heif_channel_interleaved, &stride);
	width = image.get_width(heif_channel_interleaved);
	height = image.get_height(heif_channel_interleaved);

	if (width > MAX_IMAGE_DIMENSION || height > MAX_IMAGE_DIMENSION)
		return NULL;
	if (abs((double)width * height) > MAX_IMAGE_PIXELS) {
		outOfMemory = true;
		return NULL;
	}
	if (width < 1 || height < 1 || width * nchannels * (b16 ? 2 : 1) > stride)
		return NULL;

	size_t size = (size_t)width * nchannels * height;
	pPixelData = new(std::nothrow) unsigned char[size];
	if (pPixelData == NULL) {
		outOfMemory = true;
		return NULL;
	}
	std::vector<uint8_t> iccp = image.get_raw_color_profile();
	if (iccp.empty()) {
		iccp = GetCICPProfile(handle, image);
	}
	void* transform = ICCProfileTransform::CreateTransform(iccp.data(), iccp.size(), ICCProfileTransform::FORMAT_RGBA);
	std::vector<uint8_t> rgba8; // b16 with transform: the pixels rounded to 8 bit RGBA for the transform
	if (b16) {
		// values with nBits bits: to 16 bit B, G, R, A (if no transform) and rounded to 8 bit (BGRA, or RGBA for the transform)
		int nBits = image.get_bits_per_pixel_range(heif_channel_interleaved);
		const uint32_t nMax = (nBits > 8 && nBits <= 16) ? ((1u << nBits) - 1) : 65535;
		uint8_t* pBGRA16 = (transform == NULL) ? new(std::nothrow) uint8_t[(size_t)width * height * 8] : NULL;
		if (pBGRA16 == NULL && transform == NULL) {
			ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_OUT_OF_MEMORY_LOADING); // 8 bit pixels only
		}
		if (transform != NULL) {
			rgba8.resize((size_t)width * height * 4);
		}
		uint8_t* pTarget8 = (transform == NULL) ? pPixelData : rgba8.data();
		const bool bSwap = transform == NULL; // RGBA -> BGRA
		const uint8_t* pSource = data;
		const int nWidth = width, nStride = stride;
		CBasicProcessing::ProcessInParallel(width, height, [=](int nFirstLine, int nEndLine) {
			for (int y = nFirstLine; y < nEndLine; y++) {
				const uint16_t* s = (const uint16_t*)(pSource + (size_t)y * nStride);
				uint8_t* d8 = pTarget8 + (size_t)y * nWidth * 4;
				uint16_t* d16 = (pBGRA16 == NULL) ? NULL : (uint16_t*)pBGRA16 + (size_t)y * nWidth * 4;
				for (int x = 0; x < nWidth; x++, s += 4, d8 += 4) {
					for (int c = 0; c < 4; c++) {
						int t = (bSwap && c != 3) ? 2 - c : c;
						uint32_t v = (s[c] > nMax) ? nMax : s[c];
						d8[t] = (uint8_t)((v * 255 + nMax / 2) / nMax);
						if (d16 != NULL) {
							d16[t] = (uint16_t)((v * 65535ull + nMax / 2) / nMax);
						}
					}
					if (d16 != NULL) {
						d16 += 4;
					}
				}
			}
		});
		if (pBGRA16 != NULL) {
			*ppBGRA16 = pBGRA16;
		}
		if (transform != NULL) {
			data = rgba8.data();
			stride = width * 4;
		}
	}
	size_t i, j;
	if (b16 && transform == NULL) {
		// BGRA written above
	} else if (!ICCProfileTransform::DoTransform(transform, data, pPixelData, width, height, stride=stride)) {
		unsigned int* o = (unsigned int*)pPixelData;
		for (i = 0; i < height; i++) {
			unsigned int* p = (unsigned int*)(data + i * stride);
			for (j = 0; j < width; j++) {
				// RGBA -> BGRA conversion
				*o = _rotr(_byteswap_ulong(*p), 8);
				p++;
				o++;
			}
		}
	}
	ICCProfileTransform::DeleteTransform(transform);

	std::vector<heif_item_id> exif_blocks = handle.get_list_of_metadata_block_IDs("Exif");

	if (!exif_blocks.empty()) {
		std::vector<uint8_t> exif = handle.get_metadata(exif_blocks[0]);
		// 65538 magic number comes from investigations by qbnu
		// see https://github.com/sylikc/jpegview/pull/213#pullrequestreview-1494451359 for more details
		/*
		* These libraries all have their own ideas about where to start the Exif data from.
		* JPEG Exif blocks are in the format
		  FF E1 SS SS 45 78 69 66 00 00 [data]

		  The SS SS is a big-endian unsigned short representing the size of everything after FF E1.

		  libjxl gives 00 00 00 00 [data]
		  libheif gives 00 00 00 00 45 78 69 66 00 00 [data]
		  libavif, libwebp and libpng give [data], so they have different limits for size.

		  If you want I can change it to 65536 + an offset and add notes explaining why.
		*/
		if (exif.size() > 8 && exif.size() < 65538) {
			exif_chunk = malloc(exif.size());
			if (exif_chunk != NULL) {
				memcpy(exif_chunk, exif.data(), exif.size());
				*((unsigned short*)exif_chunk) = _byteswap_ushort(0xFFE1);
				*((unsigned short*)exif_chunk + 1) = _byteswap_ushort(exif.size() - 2);
			}
		}
	}

	return (void*)pPixelData;
}
