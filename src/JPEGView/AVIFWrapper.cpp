#include "stdafx.h"

#include "AVIFWrapper.h"
#include "avif/avif.h"
#include "BasicProcessing.h"
#include "MaxImageDef.h"
#include "ICCProfileTransform.h"

struct AvifReader::avif_cache {
	avifDecoder* decoder;
	avifRGBImage rgb;
	uint8_t* data;
	size_t data_size;
	void* transform;
};

AvifReader::avif_cache AvifReader::cache = { 0 };

// True if the AVIF file has a colr box with nclx color information. Without one, libavif takes the color primaries,
// transfer characteristics and matrix coefficients from the AV1 bitstream (sequence header). Searched in the meta box,
// which holds only boxes.
static bool HasNclxBox(const uint8_t* data, size_t size) {
	size_t pos = 0;
	while (pos + 8 <= size) {
		uint64_t boxSize = ((uint32_t)data[pos] << 24) | ((uint32_t)data[pos + 1] << 16) | ((uint32_t)data[pos + 2] << 8) | data[pos + 3];
		size_t header = 8;
		if (boxSize == 1) {
			if (pos + 16 > size) return false;
			boxSize = 0;
			for (int i = 8; i < 16; i++) boxSize = (boxSize << 8) | data[pos + i];
			header = 16;
		} else if (boxSize == 0) {
			boxSize = size - pos; // up to the end of the file
		}
		if (boxSize < header || boxSize > size - pos) return false;
		if (memcmp(data + pos + 4, "meta", 4) == 0) {
			for (size_t i = pos + header; i + 8 <= pos + (size_t)boxSize; i++) {
				if (memcmp(data + i, "colrnclx", 8) == 0) return true;
			}
			return false;
		}
		pos += (size_t)boxSize;
	}
	return false;
}

void* AvifReader::ReadImage(int& width,
	int& height,
	int& nchannels,
	bool& has_animation,
	int frame_index,
	int& frame_count,
	int& frame_time,
	void*& exif_chunk,
	bool& outOfMemory,
	const void* buffer,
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
	has_animation = false;
	exif_chunk = NULL;

	avifResult result;
	int nthreads = 256; // sets maximum number of active threads allowed for libavif, default is 1

	// Cache animations
	if (cache.decoder == NULL) {
		cache.data = (uint8_t*)malloc(sizebytes);
		if (cache.data == NULL) {
			outOfMemory = true;
			return NULL;
		}
		memcpy(cache.data, buffer, sizebytes);
		cache.decoder = avifDecoderCreate();
		if (cache.decoder == NULL) {
			DeleteCache();
			outOfMemory = true;
			return NULL;
		}
		cache.decoder->maxThreads = nthreads;
		cache.decoder->strictFlags = AVIF_STRICT_DISABLED;
		result = avifDecoderSetIOMemory(cache.decoder, cache.data, sizebytes);
		if (result != AVIF_RESULT_OK) {
			DeleteCache();
			return NULL;
		}
		result = avifDecoderParse(cache.decoder);
		if (result != AVIF_RESULT_OK) {
			DeleteCache();
			return NULL;
		}
		cache.rgb = { 0 };
		
		cache.data_size = sizebytes;
	}
	
	// Decode a frame
	result = avifDecoderNthImage(cache.decoder, frame_index);
	if (result != AVIF_RESULT_OK) {
		DeleteCache();
		return NULL;
	}
	avifRWData icc = cache.decoder->image->icc;
	if (cache.transform == NULL) {
		if (icc.size > 0) {
			cache.transform = ICCProfileTransform::CreateTransform(icc.data, icc.size, ICCProfileTransform::FORMAT_BGRA);
		} else {
			// No ICC profile: use the color primaries and transfer characteristics of the nclx box (e.g. Display P3), or
			// of the AV1 bitstream if there is no nclx box (libavif takes them from there). sRGB: no profile.
			const avifImage* image = cache.decoder->image;
			std::vector<unsigned char> cicpProfile = ICCProfileTransform::CreateProfileFromCICP(image->colorPrimaries, image->transferCharacteristics);
			if (!ICCProfileTransform::IsUnspecifiedCICP(image->colorPrimaries, image->transferCharacteristics)) {
				ICCProfileTransform::SetColorSource(HasNclxBox(cache.data, cache.data_size) ? ICCProfileTransform::COLOR_SOURCE_NCLX : ICCProfileTransform::COLOR_SOURCE_BITSTREAM_CICP,
					CString(), ICCProfileTransform::DescribeCICP(image->colorPrimaries, image->transferCharacteristics, image->matrixCoefficients,
					image->yuvRange == AVIF_RANGE_FULL ? 1 : 0));
			}
			cache.transform = ICCProfileTransform::CreateTransform(cicpProfile.data(), (unsigned int)cicpProfile.size(), ICCProfileTransform::FORMAT_BGRA);
		}
	}

	// PreciseDisplayColors=true: images with more than 8 bits per channel whose pixels stay in their color space (no
	// transform) are converted to 16 bit B, G, R, A for the 16 bit copy of the pixels, and rounded to 8 bit from these
	bool b16 = ppBGRA16 != NULL && cache.decoder->image->depth > 8 && cache.transform == NULL && ICCProfileTransform::KeepPrecisePixels();
	if (pBitDepth != NULL) {
		*pBitDepth = cache.decoder->image->depth;
	}
	int nBytesPerPixel = b16 ? 8 : 4;
	avifRGBImageSetDefaults(&cache.rgb, cache.decoder->image);
	cache.rgb.depth = b16 ? 16 : 8;
	cache.rgb.format = AVIF_RGB_FORMAT_BGRA;
	cache.rgb.maxThreads = nthreads;

	width = cache.rgb.width;
	height = cache.rgb.height;
	has_animation = cache.decoder->imageCount > 1;
	frame_count = cache.decoder->imageCount;
	frame_time = (int)(cache.decoder->imageTiming.duration * 1000.0);

	size_t size = (size_t)width * nBytesPerPixel * height;
	cache.rgb.pixels = new(std::nothrow) unsigned char[size];
	if (cache.rgb.pixels == NULL) {
		outOfMemory = true;
		return NULL;
	}
	cache.rgb.rowBytes = width * nBytesPerPixel;
	result = avifImageYUVToRGB(cache.decoder->image, &cache.rgb);
	if (result != AVIF_RESULT_OK) {
		delete[] cache.rgb.pixels;
		DeleteCache();
		return NULL;
	}

	// Handle clap, irot and imir boxes
	avifTransformFlags flags = cache.decoder->image->transformFlags;
	if (flags & AVIF_TRANSFORM_CLAP) {
		avifCleanApertureBox* clap = &cache.decoder->image->clap;
		avifCropRect crop;
		avifDiagnostics diag;
		if (avifCropRectConvertCleanApertureBox(&crop, clap, width, height, cache.decoder->image->yuvFormat, &diag)) {
			POINT point = { crop.x, crop.y };
			SIZE sz = { crop.width, crop.height };
			void* pixels = b16 ? CBasicProcessing::Crop48bpp(width, height, cache.rgb.pixels, CRect(point, sz), 8) :
				CBasicProcessing::Crop32bpp(width, height, cache.rgb.pixels, CRect(point, sz));
			if (pixels != NULL) {
				delete[] cache.rgb.pixels;
				cache.rgb.pixels = (uint8_t*)pixels;
				width = crop.width;
				height = crop.height;
			}
		}
	}
	if (flags & AVIF_TRANSFORM_IROT) {
		int angle = 360 - cache.decoder->image->irot.angle * 90;
		void* pixels = b16 ? CBasicProcessing::Rotate48bpp(width, height, cache.rgb.pixels, angle, 8) :
			CBasicProcessing::Rotate32bpp(width, height, cache.rgb.pixels, angle);
		if (pixels != NULL) {
			delete[] cache.rgb.pixels;
			cache.rgb.pixels = (uint8_t*)pixels;
			if (angle != 180) {
				int temp = width;
				width = height;
				height = temp;
			}
		}
	}
	if (flags & AVIF_TRANSFORM_IMIR) {
		void* pixels = b16 ? CBasicProcessing::Mirror48bpp(width, height, cache.rgb.pixels, cache.decoder->image->imir.axis != 0, 8) :
			CBasicProcessing::Mirror32bpp(width, height, cache.rgb.pixels, cache.decoder->image->imir.axis);
		if (pixels != NULL) {
			delete[] cache.rgb.pixels;
			cache.rgb.pixels = (uint8_t*)pixels;
		}
	}

	if (b16) {
		unsigned char* pixels8 = new(std::nothrow) unsigned char[(size_t)width * height * 4];
		if (pixels8 == NULL) {
			delete[] cache.rgb.pixels;
			cache.rgb.pixels = NULL;
			DeleteCache();
			outOfMemory = true;
			return NULL;
		}
		CBasicProcessing::ConvertBGRA16To8Bit(width, height, cache.rgb.pixels, pixels8);
		*ppBGRA16 = cache.rgb.pixels;
		cache.rgb.pixels = pixels8;
	} else {
		ICCProfileTransform::DoTransform(cache.transform, cache.rgb.pixels, cache.rgb.pixels, width, height);
	}

	avifRWData exif = cache.decoder->image->exif;
	if (exif.size > 8 && exif.size < 65528 && exif.data != NULL) {
		exif_chunk = malloc(exif.size + 10);
		if (exif_chunk != NULL) {
			memcpy(exif_chunk, "\xFF\xE1\0\0Exif\0\0", 10);
			*((unsigned short*)exif_chunk + 1) = _byteswap_ushort(exif.size + 8);
			memcpy((uint8_t*)exif_chunk + 10, exif.data, exif.size);
		}
	}

	void* pPixelData = cache.rgb.pixels;
	if (!has_animation)
		DeleteCache();

	return pPixelData;
}

void AvifReader::DeleteCache() {
	if (cache.decoder)
		avifDecoderDestroy(cache.decoder);
	free(cache.data);
	ICCProfileTransform::DeleteTransform(cache.transform);
	cache = { 0 };
}
