#include "stdafx.h"

#include "PNGWrapper.h"

#include "png.h"
#include "MaxImageDef.h"
#include "ICCProfileTransform.h"
#include "SettingsProvider.h"
#include "NLS.h"
#include "BasicProcessing.h"

#include <stdexcept>
#include <math.h>

// Color profile of a PNG image from its color chunks, in the order of priority of the PNG specification (3rd edition):
// cICP, iCCP, sRGB, cHRM/gAMA. Empty if the image is sRGB or has no usable color information. Except for iCCP, the
// chunks are only used with ImageColorProfile=true. libpng itself does not change the pixels for these chunks.
// Sets the color source with what the chunk is recognized as and its values (the iCCP chunk: see CaptureProfile()).
static std::vector<unsigned char> GetPNGColorProfile(png_structp png_ptr, png_infop info_ptr) {
	std::vector<unsigned char> profile;
	bool bUseChunks = CSettingsProvider::This().UseImageColorProfiles();

	// cICP (coding independent code points, ITU-T H.273): RGB only (matrix coefficients 0), full range
	CString sUnusedCICP; // cICP chunk that is not used: shown as color source if no other chunk is used
	png_byte nPrimaries = 0, nTransfer = 0, nMatrix = 0, nFullRange = 0;
	if (bUseChunks && png_get_cICP(png_ptr, info_ptr, &nPrimaries, &nTransfer, &nMatrix, &nFullRange) != 0) {
		bool bSRGB = false;
		if (nMatrix == 0 && nFullRange == 1) {
			profile = ICCProfileTransform::CreateProfileFromCICP(nPrimaries, nTransfer, &bSRGB);
		}
		bool bUsed = !profile.empty() || bSRGB;
		CString sDetails = ICCProfileTransform::DescribeCICP(nPrimaries, nTransfer, nMatrix, nFullRange, bUsed);
		if (bUsed) {
			ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_CICP, CString(), sDetails);
			return profile;
		}
		// not supported (e.g. HDR transfer functions PQ and HLG): the other chunks are used
		sUnusedCICP = sDetails;
	}

	// iCCP: embedded ICC profile
	png_charp name = NULL;
	int compression_type = 0;
	png_bytep pICC = NULL;
	png_uint_32 nICCSize = 0;
	if (png_get_iCCP(png_ptr, info_ptr, &name, &compression_type, &pICC, &nICCSize) == PNG_INFO_iCCP && pICC != NULL && nICCSize > 0) {
		profile.assign(pICC, pICC + nICCSize);
		return profile;
	}

	// sRGB chunk: sRGB, no profile
	int nIntent = 0;
	if (bUseChunks && png_get_sRGB(png_ptr, info_ptr, &nIntent) != 0) {
		ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_PNG_SRGB, CString(),
			CString(_T("sRGB, ")) + ICCProfileTransform::DescribeRenderingIntent(nIntent));
		return profile;
	}

	// No usable color chunk: sRGB, the color source is the unused cICP chunk if there is one
	auto noUsableChunk = [&](const CString& sGamaChrmDetails) {
		if (!sUnusedCICP.IsEmpty()) {
			ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_CICP, CString(), sUnusedCICP);
		} else if (!sGamaChrmDetails.IsEmpty()) {
			ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_GAMA_CHRM, CString(), sGamaChrmDetails);
		}
		return std::vector<unsigned char>();
	};
	bool bGAMA = png_get_valid(png_ptr, info_ptr, PNG_INFO_gAMA) != 0;
	bool bCHRM = png_get_valid(png_ptr, info_ptr, PNG_INFO_cHRM) != 0;
	if (!bUseChunks || (!bGAMA && !bCHRM)) {
		return noUsableChunk(CString());
	}
	CString sInvalid = CNLS::GetString(_T("invalid values, treated as sRGB"));

	// gAMA: encoding exponent * 100000, the decoding exponent (the gamma of the profile) is the inverse.
	// Without gAMA the sRGB tone curve is used (dGamma = 0).
	double dGamma = 0.0;
	png_fixed_point nFileGamma = 0;
	if (bGAMA && png_get_gAMA_fixed(png_ptr, info_ptr, &nFileGamma) != 0 && nFileGamma > 0) {
		dGamma = 100000.0 / nFileGamma;
		if (dGamma < 0.2 || dGamma > 5.0) {
			return noUsableChunk(sInvalid); // implausible value
		}
	}

	// cHRM: white point and primaries (CIE xy * 100000), sRGB if not present
	double dWhiteX = 0.3127, dWhiteY = 0.3290, dRedX = 0.64, dRedY = 0.33, dGreenX = 0.30, dGreenY = 0.60, dBlueX = 0.15, dBlueY = 0.06;
	bool bSRGBChromaticities = true;
	png_fixed_point wx, wy, rx, ry, gx, gy, bx, by;
	bool bChromaticities = bCHRM && png_get_cHRM_fixed(png_ptr, info_ptr, &wx, &wy, &rx, &ry, &gx, &gy, &bx, &by) != 0;
	if (bChromaticities) {
		const double dXY[8] = { wx / 100000.0, wy / 100000.0, rx / 100000.0, ry / 100000.0, gx / 100000.0, gy / 100000.0, bx / 100000.0, by / 100000.0 };
		const double dSRGB[8] = { dWhiteX, dWhiteY, dRedX, dRedY, dGreenX, dGreenY, dBlueX, dBlueY };
		for (int i = 0; i < 8; i++) {
			if (dXY[i] <= 0.0 || dXY[i] >= 1.0) {
				return noUsableChunk(sInvalid); // invalid
			}
			if (fabs(dXY[i] - dSRGB[i]) > 0.01) {
				bSRGBChromaticities = false;
			}
		}
		dWhiteX = dXY[0]; dWhiteY = dXY[1]; dRedX = dXY[2]; dRedY = dXY[3]; dGreenX = dXY[4]; dGreenY = dXY[5]; dBlueX = dXY[6]; dBlueY = dXY[7];
	}

	// The values for the color source, e.g. "gamma 1.80, sRGB chromaticities"
	CString sValues;
	if (dGamma > 0.0) {
		sValues.Format(CNLS::GetString(_T("gamma %.2f")), dGamma);
	}
	if (bChromaticities) {
		if (!sValues.IsEmpty()) sValues += _T(", ");
		sValues += CNLS::GetString(bSRGBChromaticities ? _T("sRGB chromaticities") : _T("other chromaticities"));
	}

	// Many programs write gAMA 1/2.2 (45455), with the sRGB chromaticities or without cHRM, for sRGB images. They are
	// treated as sRGB like browsers do (the pure gamma 2.2 curve differs from the sRGB curve only in the shadows).
	bool bSRGBGamma = dGamma == 0.0 || fabs(dGamma - 2.2) < 0.02;
	if (bSRGBChromaticities && bSRGBGamma) {
		ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_GAMA_CHRM, CString(),
			sValues.IsEmpty() ? CString(_T("sRGB")) : _T("sRGB, ") + sValues);
		return profile;
	}
	if (bSRGBChromaticities) {
		// gamma only: the sRGB primaries and white point
		dWhiteX = 0.3127; dWhiteY = 0.3290; dRedX = 0.64; dRedY = 0.33; dGreenX = 0.30; dGreenY = 0.60; dBlueX = 0.15; dBlueY = 0.06;
	}
	wchar_t sDescription[96];
	if (dGamma > 0.0) {
		swprintf_s(sDescription, L"PNG gAMA/cHRM (gamma %.2f)", dGamma);
	} else {
		swprintf_s(sDescription, L"PNG cHRM (sRGB tone curve)");
	}
	profile = ICCProfileTransform::CreateProfileFromChromaticities(dWhiteX, dWhiteY, dRedX, dRedY, dGreenX, dGreenY, dBlueX, dBlueY,
		dGamma, sDescription);
	if (!profile.empty()) {
		ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_GAMA_CHRM, CString(), sValues);
	}
	return profile;
}

// Uncomment to build without APNG support
//#undef PNG_APNG_SUPPORTED

/*
 * Modified from "load4apng.c"
 * Original: https://sourceforge.net/projects/apng/files/libpng/examples/
 *
 * loads APNG from memory one frame at a time (32bpp), restarts when done
 * including frames composition.
 *
 * needs apng-patched libpng.
 *
 * Copyright (c) 2012-2014 Max Stepin
 * maxst at users.sourceforge.net
 *
 * zlib license
 * ------------
 *
 * This software is provided 'as-is', without any express or implied
 * warranty.  In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 *
 */

struct PngReader::png_cache {
	png_structp png_ptr;
	png_infop info_ptr;
	png_uint_32 w0;
	png_uint_32 h0;
	png_uint_32 x0;
	png_uint_32 y0;
	unsigned short delay_num;
	unsigned short delay_den;
	unsigned char dop;
	unsigned char bop;
	unsigned int first;
	png_bytepp rows_image;
	png_bytepp rows_frame;
	unsigned char* p_image;
	unsigned char* p_frame;
	unsigned char* p_temp;
	size_t size;
	unsigned int width;
	unsigned int height;
	unsigned int channels;
	unsigned int frame_index;
	png_uint_32 frame_count;
	void* buffer;
	size_t buffer_size;
	size_t buffer_offset;
	void* transform;
	bool b16; // still image read with 16 bits: p_frame holds 16 bit B, G, R, A, allocated with new uint8[] (see BeginReading())
	int bit_depth; // bits per channel in the file (before the transformations, see BeginReading())
};

PngReader::png_cache PngReader::cache = { 0 };

#ifdef PNG_APNG_SUPPORTED
void BlendOver(unsigned char** rows_dst, unsigned char** rows_src, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	unsigned int  i, j;
	int u, v, al;

	for (j = 0; j < h; j++)
	{
		unsigned char* sp = rows_src[j];
		unsigned char* dp = rows_dst[j + y] + x * 4;

		for (i = 0; i < w; i++, sp += 4, dp += 4)
		{
			if (sp[3] == 255)
				memcpy(dp, sp, 4);
			else if (sp[3] != 0)
			{
				if (dp[3] != 0)
				{
					u = sp[3] * 255;
					v = (255 - sp[3]) * dp[3];
					al = u + v;
					dp[0] = (sp[0] * u + dp[0] * v) / al;
					dp[1] = (sp[1] * u + dp[1] * v) / al;
					dp[2] = (sp[2] * u + dp[2] * v) / al;
					dp[3] = al / 255;
				}
				else
					memcpy(dp, sp, 4);
			}
		}
	}
}
#endif

void* PngReader::ReadNextFrame(void** exif_chunk, png_uint_32* exif_size, void** ppBGRA16)
{
	unsigned int j;
	if (exif_chunk != NULL && exif_size != NULL) {
		png_get_eXIf_1(cache.png_ptr, cache.info_ptr, exif_size, (png_bytep*)exif_chunk);
	}
#ifdef PNG_APNG_SUPPORTED
	if (png_get_valid(cache.png_ptr, cache.info_ptr, PNG_INFO_acTL))
	{
		png_read_frame_head(cache.png_ptr, cache.info_ptr);
		png_get_next_frame_fcTL(cache.png_ptr, cache.info_ptr, &cache.w0, &cache.h0, &cache.x0, &cache.y0, &cache.delay_num, &cache.delay_den, &cache.dop, &cache.bop);
	}
	if (cache.frame_index == cache.first)
	{
		cache.bop = PNG_fcTL_BLEND_OP_SOURCE;
		if (cache.dop == PNG_fcTL_DISPOSE_OP_PREVIOUS)
			cache.dop = PNG_fcTL_DISPOSE_OP_BACKGROUND;
	}
#endif
	png_read_image(cache.png_ptr, cache.rows_frame);

	if (cache.p_image == NULL) {
		// Not animated: the frame buffer has no row padding (4 channels, 8 bit), hand it over without copying
		void* pixels = cache.p_frame;
		cache.p_frame = NULL;
		cache.frame_index++;
		cache.frame_index %= cache.frame_count;
		if (cache.b16 && pixels != NULL) {
			// 16 bit B, G, R, A (no transform, the pixels stay in their color space): rounded to 8 bit, the 16 bit pixels are
			// handed over for the 16 bit copy of the pixels
			unsigned char* pixels8 = new(std::nothrow) unsigned char[(size_t)cache.width * cache.height * 4];
			if (pixels8 != NULL) {
				CBasicProcessing::ConvertBGRA16To8Bit(cache.width, cache.height, pixels, pixels8);
			}
			if (pixels8 != NULL && ppBGRA16 != NULL) {
				*ppBGRA16 = pixels;
			} else {
				delete[] (unsigned char*)pixels;
			}
			return pixels8;
		}
		if (cache.transform != NULL && pixels != NULL) {
			ICCProfileTransform::DoTransform(cache.transform, pixels, pixels, cache.width, cache.height);
		}
		return pixels;
	}

#ifdef PNG_APNG_SUPPORTED
	if (cache.dop == PNG_fcTL_DISPOSE_OP_PREVIOUS)
		memcpy(cache.p_temp, cache.p_image, cache.size);

	if (cache.bop == PNG_fcTL_BLEND_OP_OVER)
		BlendOver(cache.rows_image, cache.rows_frame, cache.x0, cache.y0, cache.w0, cache.h0);
	else
#endif
		for (j = 0; j < cache.h0; j++)
			memcpy(cache.rows_image[j + cache.y0] + cache.x0 * 4, cache.rows_frame[j], cache.w0 * 4);

	void* pixels = malloc((size_t)cache.width * cache.height * cache.channels);
	if (pixels == NULL)
		return NULL;
	for (j = 0; j < cache.height; j++)
		memcpy((char*)pixels + (size_t)j * cache.width * cache.channels, cache.rows_image[j], cache.width * cache.channels);

#ifdef PNG_APNG_SUPPORTED
	if (cache.dop == PNG_fcTL_DISPOSE_OP_PREVIOUS)
		memcpy(cache.p_image, cache.p_temp, cache.size);
	else
		if (cache.dop == PNG_fcTL_DISPOSE_OP_BACKGROUND)
			for (j = 0; j < cache.h0; j++)
				memset(cache.rows_image[j + cache.y0] + cache.x0 * 4, 0, cache.w0 * 4);
#endif
	cache.frame_index++;
	cache.frame_index %= cache.frame_count;

    if (cache.transform != NULL && pixels != NULL) {
        ICCProfileTransform::DoTransform(cache.transform, pixels, pixels, cache.width, cache.height);
    }

	return pixels;
}

bool PngReader::BeginReading(void* buffer, size_t sizebytes, bool& outOfMemory)
{
	unsigned int    width, height, channels, rowbytes, j;
	size_t          size; // 64 bit: images can have more than 4 GiB of pixel data
	png_bytepp      rows_image;
	png_bytepp      rows_frame;
	unsigned char*  p_image = NULL;
	unsigned char*  p_frame = NULL;
	unsigned char*  p_temp = NULL;


	png_structp png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop   info_ptr = png_create_info_struct(png_ptr);

	if (png_ptr && info_ptr)
	{
		// don't cache ptrs until image is valid or else causes a double-free later when destroying object in DeleteCacheInternal()

		if (setjmp(png_jmpbuf(png_ptr)))
		{
			PngReader::DeleteCache();
            throw std::runtime_error("Image contains errors.");
		}
		// skip png signature since we already checked it
		png_set_sig_bytes(png_ptr, 8);
		// custom read function so we can read from memory
		png_rw_ptr read_data_fn = [](png_structp png_ptr, png_bytep outbuffer, png_size_t sizebytes)
		{
			png_voidp io_ptr = png_get_io_ptr(png_ptr);
			if (io_ptr == NULL)
				png_error(png_ptr, "png_get_io_ptr returned NULL");
			else if (cache.buffer_offset + sizebytes > cache.buffer_size)
				png_error(png_ptr, "Attempted to read out of bounds");
			else
			{
				memcpy(outbuffer, (char*)io_ptr + cache.buffer_offset, sizebytes);
				cache.buffer_offset += sizebytes;
			}
		};
		png_set_read_fn(png_ptr, (char*)buffer, read_data_fn);
		png_read_info(png_ptr, info_ptr);

        // color information (cICP, iCCP, sRGB, cHRM/gAMA chunks): converted to sRGB or kept with the image
        // (see ICCProfileTransform::CreateTransform()), libpng creates a BGRA layout (png_set_bgr)
        std::vector<unsigned char> colorProfile = GetPNGColorProfile(png_ptr, info_ptr);
        if (!colorProfile.empty()) {
            cache.transform = ICCProfileTransform::CreateTransform(colorProfile.data(), (unsigned int)colorProfile.size(), ICCProfileTransform::FORMAT_BGRA);
        }

		// PreciseDisplayColors=true: still images with 16 bits per channel whose pixels stay in their color space are read
		// with 16 bits, for the 16 bit copy of the pixels (see ReadNextFrame())
		int bit_depth = png_get_bit_depth(png_ptr, info_ptr);
		bool b16 = bit_depth == 16 && cache.transform == NULL && ICCProfileTransform::KeepPrecisePixels();
#ifdef PNG_APNG_SUPPORTED
		if (png_get_valid(png_ptr, info_ptr, PNG_INFO_acTL))
			b16 = false;
#endif

		png_set_expand(png_ptr);
		if (b16) {
			png_set_swap(png_ptr); // 16 bit values little endian
		} else {
			png_set_scale_16(png_ptr); // 16 bit to 8 bit rounded (png_set_strip_16() takes the high byte, too dark by up to 1)
		}
		png_set_gray_to_rgb(png_ptr);
		png_set_add_alpha(png_ptr, b16 ? 0xffff : 0xff, PNG_FILLER_AFTER);
		png_set_bgr(png_ptr);
		(void)png_set_interlace_handling(png_ptr);
		png_read_update_info(png_ptr, info_ptr);
		width = png_get_image_width(png_ptr, info_ptr);
		height = png_get_image_height(png_ptr, info_ptr);
		if (width > MAX_IMAGE_DIMENSION || height > MAX_IMAGE_DIMENSION) {
			png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
			return false;
		}
		if (abs((double)width * height) > MAX_IMAGE_PIXELS) {
			png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
			outOfMemory = true;
			return false;
		}
		channels = png_get_channels(png_ptr, info_ptr);
		if (channels != 4)
		{
			png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
			return false;
		}
		rowbytes = (unsigned int)png_get_rowbytes(png_ptr, info_ptr);
		size = (size_t)height * rowbytes;
		// Not animated: only one buffer is needed (the decoded frame is handed over to the caller as is).
		// Animated: image (composed canvas), frame and temp buffer. This keeps huge still images at 1x memory.
		bool bSingle = true;
#ifdef PNG_APNG_SUPPORTED
		if (png_get_valid(png_ptr, info_ptr, PNG_INFO_acTL))
			bSingle = false;
#endif
		p_frame = b16 ? new(std::nothrow) unsigned char[size] : (unsigned char*)malloc(size);
		rows_frame = (png_bytepp)malloc((size_t)height * sizeof(png_bytep));
		rows_image = NULL;
		if (!bSingle)
		{
			p_image = (unsigned char*)malloc(size);
			p_temp = (unsigned char*)malloc(size);
			rows_image = (png_bytepp)malloc((size_t)height * sizeof(png_bytep));
		}
		if (p_frame && rows_frame && (bSingle || (p_image && p_temp && rows_image)))
		{
			png_uint_32     frames = 1;
			png_uint_32     x0 = 0;
			png_uint_32     y0 = 0;
			png_uint_32     w0 = width;
			png_uint_32     h0 = height;
#ifdef PNG_APNG_SUPPORTED
			png_uint_32     plays = 0;
			unsigned short  delay_num = 1;
			unsigned short  delay_den = 10;
			unsigned char   dop = 0;
			unsigned char   bop = 0;
			unsigned int    first = (png_get_first_frame_is_hidden(png_ptr, info_ptr) != 0) ? 1 : 0;
			if (png_get_valid(png_ptr, info_ptr, PNG_INFO_acTL))
				png_get_acTL(png_ptr, info_ptr, &frames, &plays);
#endif
			if (rows_image != NULL)
				for (j = 0; j < height; j++)
					rows_image[j] = p_image + (size_t)j * rowbytes;

			for (j = 0; j < height; j++)
				rows_frame[j] = p_frame + (size_t)j * rowbytes;

#ifdef PNG_APNG_SUPPORTED
			cache.bop = bop;
			// cache.plays = plays
			cache.delay_den = delay_den;
			cache.delay_num = delay_num;
			cache.dop = dop;
			cache.first = first;
#endif
			cache.channels = channels;
			cache.h0 = h0;
			cache.height = height;
			// cache ptrs here, only if valid
			cache.info_ptr = info_ptr;
			cache.png_ptr = png_ptr;
			cache.b16 = b16;
			cache.bit_depth = bit_depth;
			cache.p_image = p_image;
			cache.p_frame = p_frame;
			cache.p_temp = p_temp;
			cache.rows_frame = rows_frame;
			cache.rows_image = rows_image;
			cache.size = size;
			cache.w0 = w0;
			cache.width = width;
			cache.x0 = x0;
			cache.y0 = y0;
			cache.frame_count = frames;
			return frames > 0;
		}
		outOfMemory = true;
		free(p_image);
		free(rows_image);
		free(rows_frame);
		if (b16)
			delete[] p_frame;
		else
			free(p_frame);
		free(p_temp);
	}
	png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
	return false;
}

void* PngReader::ReadImage(int& width,
	int& height,
	int& nchannels,
	bool& has_animation,
	int& frame_count,
	int& frame_time,
	void*& exif_chunk,
	bool& outOfMemory,
	void* buffer,
	size_t sizebytes,
	void** ppBGRA16,
	int* pBitDepth)
{
	exif_chunk = NULL;
	if (ppBGRA16 != NULL)
		*ppBGRA16 = NULL;
	if (!cache.buffer) {
		if (sizebytes < 8)
			return NULL;
		cache.buffer = malloc(sizebytes-8);
		if (!cache.buffer)
			return NULL;
		// copy everything except the PNG signature (first 8 bytes)
		memcpy(cache.buffer, (char*)buffer+8, sizebytes-8);
		cache.buffer_size = sizebytes-8;
	}
	buffer = cache.buffer;
	sizebytes = cache.buffer_size;
	if (!cache.png_ptr || cache.frame_index == 0) {
		DeleteCacheInternal(false);
		if (!buffer || !BeginReading(buffer, sizebytes, outOfMemory)) {
			return NULL;
		}

	}

	void* exif = NULL;
	unsigned int exif_size = 0;
	bool read_two = cache.frame_index < cache.first;
	void* pixels = ReadNextFrame(&exif, &exif_size, ppBGRA16);
	if (pixels && read_two)
		pixels = ReadNextFrame(&exif, &exif_size, ppBGRA16);
	
	width = cache.width;
	height = cache.height;
	nchannels = cache.channels;
	has_animation = (cache.frame_count > 1);
	// PreciseDisplayColors=true: animated PNGs with 16 bits per channel are read with 8 bits (see BeginReading())
	if (has_animation && cache.bit_depth > 8 && cache.transform == NULL && ICCProfileTransform::KeepPrecisePixels()) {
		ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_ANIMATED_PNG);
	}
	frame_count = cache.frame_count;

	// https://wiki.mozilla.org/APNG_Specification
	// "If the denominator is 0, it is to be treated as if it were 100"
	if (!cache.delay_den)
		cache.delay_den = 100;
	frame_time = (int)(1000.0 * cache.delay_num / cache.delay_den);

	if (exif_size > 8 && exif_size < 65528 && exif != NULL) {
		exif_chunk = malloc(exif_size + 10);
		if (exif_chunk != NULL) {
			memcpy(exif_chunk, "\xFF\xE1\0\0Exif\0\0", 10);
			*((unsigned short*)exif_chunk + 1) = _byteswap_ushort(exif_size + 8);
			memcpy((uint8_t*)exif_chunk + 10, exif, exif_size);
		}
		
	}
	if (pBitDepth != NULL)
		*pBitDepth = cache.bit_depth;
	if (!has_animation)
		DeleteCache();
	return pixels;
}

void PngReader::DeleteCacheInternal(bool free_buffer)
{
    if (cache.transform) {
        ICCProfileTransform::DeleteTransform(cache.transform);
        cache.transform = NULL;
    }

	// png_read_end(cache.png_ptr, cache.info_ptr);
	free(cache.rows_frame);
	free(cache.rows_image);
	free(cache.p_temp);
	if (cache.b16)
		delete[] cache.p_frame;
	else
		free(cache.p_frame);
	free(cache.p_image);
	png_destroy_read_struct(&cache.png_ptr, &cache.info_ptr, NULL);
	void* temp_buffer = cache.buffer;
	size_t temp_buffer_size = cache.buffer_size;
	cache = { 0 };
	if (free_buffer) {
		free(temp_buffer);
	} else {
		cache.buffer = temp_buffer;
		cache.buffer_size = temp_buffer_size;
	}
}

void PngReader::DeleteCache() {
	DeleteCacheInternal(true);
}

bool PngReader::MustUseLibpng(const void* bufferIn, size_t sizebytes) {
	const char* buffer = (const char*)bufferIn;

	// GDI+ fails if the uncompressed image size is over INT_MAX
	if (sizebytes < 24) {
		return false;
	}
	unsigned int width = _byteswap_ulong(*(unsigned int*)(buffer + 16));
	unsigned int height = _byteswap_ulong(*(unsigned int*)(buffer + 20));
	if (4.0 * width * height > INT_MAX) {
		return true;
	}

	// GDI+ does not support APNG
	// Valid APNGs must have an acTL chunk before the first IDAT chunk, this lets us quickly determine if a PNG is animated
	size_t offset = 8; // skip PNG signature
	while (offset + 7 < sizebytes) {
		if (memcmp(buffer + offset + 4, "acTL", 4) == 0)
			return true;
		if (memcmp(buffer + offset + 4, "IDAT", 4) == 0)
			return false;
		unsigned int chunksize = *(unsigned int*)(buffer + offset);

		// PNG chunk sizes are big-endian and must be converted to little-endian
		chunksize = _byteswap_ulong(chunksize);

		// Prevent infinite loop
		if (chunksize > PNG_UINT_31_MAX) return false;

		// 12 comes from 4 bytes for chunk size, 4 for chunk name, and 4 for CRC32
		offset += chunksize + 12;
	}
	return false;
}

void* PngReader::GetEXIFBlock(void* buffer, size_t sizebytes) {
	size_t offset = 8; // skip PNG signature
	while (offset + 7 < sizebytes) {
		unsigned int chunksize = *(unsigned int*)((char*)buffer + offset);
		// PNG chunk sizes are big-endian and must be converted to little-endian
		chunksize = _byteswap_ulong(chunksize);

		if (memcmp((char*)buffer + offset + 4, "eXIf", 4) == 0 && chunksize < 65528 && offset + chunksize + 7 < sizebytes) {
			void* exif_chunk = malloc(chunksize + 10);
			if (exif_chunk != NULL) {
				memcpy(exif_chunk, "\xFF\xE1\0\0Exif\0\0", 10);
				*((unsigned short*)exif_chunk + 1) = _byteswap_ushort(chunksize + 8);
				memcpy((char*)exif_chunk + 10, (char*)buffer + offset + 8, chunksize);
			}
			return exif_chunk;
		}

		// Prevent infinite loop
		if (chunksize > PNG_UINT_31_MAX) return NULL;

		// 12 comes from 4 bytes for chunk size, 4 for chunk name, and 4 for CRC32
		offset += chunksize + 12;
	}
	return NULL;
}
