#include "stdafx.h"

#include "JXLWrapper.h"
#include "jxl/decode.h"
#include "jxl/decode_cxx.h"
#include "jxl/resizable_parallel_runner.h"
#include "jxl/resizable_parallel_runner_cxx.h"
#include "MaxImageDef.h"
#include "ICCProfileTransform.h"
#include "BasicProcessing.h"
#include "Helpers.h"

static int CountJxlFrames(const uint8_t* jxl_data, size_t size) {
    auto decoder = JxlDecoderMake(nullptr);
    if (!decoder) return 1;

    // Wir abonnieren NUR das Frame-Event (keine Pixel, keine Farbprofile, keine Boxen)
    if (JXL_DEC_SUCCESS != JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_FRAME)) {
        return 1;
    }

    JxlDecoderSetInput(decoder.get(), jxl_data, size);
    JxlDecoderCloseInput(decoder.get());

    int count = 0;
    for (;;) {
        JxlDecoderStatus status = JxlDecoderProcessInput(decoder.get());
        if (status == JXL_DEC_FRAME) {
            count++;
        } else if (status == JXL_DEC_SUCCESS || status == JXL_DEC_ERROR || status == JXL_DEC_NEED_MORE_INPUT) {
            break;
        }
    }
    return count > 0 ? count : 1;
}

// For lossy (XYB) images, the decoder converts to the color encoding requested here. Without a request it decodes to
// the original color encoding, or to linear sRGB if the original profile is an ICC profile: as 8 bit values, linear
// light has very few dark levels (banding), colors outside of sRGB are clipped and grayscale images are shown too dark.
// Requested instead:
// - original color encoding with linear transfer function: the same color encoding with the sRGB tone curve
// - original ICC profile: sRGB, or with display color management (the profile of the decoded pixels is kept with the
//   image) Rec. 2020 primaries with the sRGB tone curve (the wide gamut working space), so colors outside of sRGB are kept
// The decoder then describes the decoded pixels with an ICC profile of this encoding (JXL_COLOR_PROFILE_TARGET_DATA).
// Must be called after the JXL_DEC_COLOR_ENCODING event (also again after JxlDecoderRewind()).
// Returns true if the wide gamut working space was requested.
static bool SetOutputColorEncoding(JxlDecoder* decoder, const JxlBasicInfo& info) {
	if (info.uses_original_profile) {
		return false; // not XYB: always decoded in the original color profile
	}
	JxlColorEncoding encoding;
	if (JXL_DEC_SUCCESS == JxlDecoderGetColorAsEncodedProfile(decoder, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &encoding)) {
		if (encoding.transfer_function != JXL_TRANSFER_FUNCTION_LINEAR) {
			return false; // decoded in the original color encoding (HDR transfer functions are not handled)
		}
		encoding.transfer_function = JXL_TRANSFER_FUNCTION_SRGB;
	} else {
		bool bGray = info.num_color_channels == 1;
		memset(&encoding, 0, sizeof(encoding));
		encoding.color_space = bGray ? JXL_COLOR_SPACE_GRAY : JXL_COLOR_SPACE_RGB;
		encoding.white_point = JXL_WHITE_POINT_D65;
		encoding.primaries = (!bGray && ICCProfileTransform::KeepEmbeddedColorSpace()) ? JXL_PRIMARIES_2100 : JXL_PRIMARIES_SRGB;
		encoding.transfer_function = JXL_TRANSFER_FUNCTION_SRGB;
		encoding.rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
	}
	JxlDecoderSetPreferredColorProfile(decoder, &encoding);
	return encoding.primaries == JXL_PRIMARIES_2100;
}

struct JxlReader::jxl_cache {
	JxlDecoderPtr decoder;
	JxlResizableParallelRunnerPtr runner;
	JxlBasicInfo info;
	uint8_t* data;
	size_t data_size;
	int prev_frame_timestamp;
	int width;
	int height;
	void* transform;
	std::vector<uint8_t> exif;
	int total_frames;
	bool wide_gamut; // decoded to the wide gamut working space (see SetOutputColorEncoding())
	bool decode16; // decoded as 16 bit RGB for the 16 bit copy of the pixels (see JxlReader::ReadImage())
	CString original_profile_name; // name of the original ICC profile if wide_gamut
};

JxlReader::jxl_cache JxlReader::cache = { 0 };

// based on https://github.com/libjxl/libjxl/blob/main/examples/decode_oneshot.cc
// and https://github.com/libjxl/libjxl/blob/main/examples/decode_exif_metadata.cc
bool JxlReader::DecodeJpegXlOneShot(const uint8_t* jxl, size_t size, std::vector<uint8_t>* pixels, int& xsize,
	int& ysize, bool& have_animation, int& frame_count, int& frame_time, std::vector<uint8_t>* icc_profile, bool& outOfMemory) {

	if (cache.decoder.get() == NULL) {
		cache.runner = JxlResizableParallelRunnerMake(nullptr);

		cache.decoder = JxlDecoderMake(nullptr);
		if (JXL_DEC_SUCCESS !=
			JxlDecoderSubscribeEvents(cache.decoder.get(), JXL_DEC_BASIC_INFO |
				JXL_DEC_COLOR_ENCODING |
				JXL_DEC_BOX |
				JXL_DEC_FRAME |
				JXL_DEC_FULL_IMAGE)) {
			return false;
		}

		if (JXL_DEC_SUCCESS != JxlDecoderSetDecompressBoxes(cache.decoder.get(), JXL_TRUE)) {
			return false;
		}

		if (JXL_DEC_SUCCESS != JxlDecoderSetParallelRunner(cache.decoder.get(),
			JxlResizableParallelRunner,
			cache.runner.get())) {
			return false;
		}

		JxlDecoderSetInput(cache.decoder.get(), jxl, size);
		JxlDecoderCloseInput(cache.decoder.get());
		cache.data = (uint8_t*)jxl;
		cache.data_size = size;
	}

	JxlBasicInfo info;
	JxlPixelFormat format = { 4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0 };
	const constexpr size_t kChunkSize = 65536;
	size_t output_pos = 0;

	bool loop_check = false;
	for (;;) {
		JxlDecoderStatus status = JxlDecoderProcessInput(cache.decoder.get());

		if (status == JXL_DEC_ERROR) {
			return false;
		} else if (status == JXL_DEC_NEED_MORE_INPUT) {
			return false;
		} else if (status == JXL_DEC_BASIC_INFO) {
			if (JXL_DEC_SUCCESS != JxlDecoderGetBasicInfo(cache.decoder.get(), &info)) {
				return false;
			}
			cache.info = info;
			if (cache.info.xsize > MAX_IMAGE_DIMENSION || cache.info.ysize > MAX_IMAGE_DIMENSION)
				return false;
			if (abs((double)cache.info.xsize * cache.info.ysize) > MAX_IMAGE_PIXELS) {
				outOfMemory = true;
				return false;
			}
			JxlResizableParallelRunnerSetThreads(
				cache.runner.get(),
				JxlResizableParallelRunnerSuggestThreads(info.xsize, info.ysize));
		} else if (status == JXL_DEC_COLOR_ENCODING) {
			// Lossy images: the color encoding of the decoded pixels
			cache.wide_gamut = SetOutputColorEncoding(cache.decoder.get(), cache.info);
			if (cache.wide_gamut) {
				// name of the original ICC profile, for the About dialog (see ReadImage())
				size_t original_size = 0;
				if (JXL_DEC_SUCCESS == JxlDecoderGetICCProfileSize(cache.decoder.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, &original_size) &&
					original_size > 0) {
					std::vector<uint8_t> original(original_size);
					if (JXL_DEC_SUCCESS == JxlDecoderGetColorAsICCProfile(cache.decoder.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL,
						original.data(), original.size())) {
						cache.original_profile_name = ICCProfileTransform::GetProfileName(original.data(), (unsigned int)original.size());
					}
				}
			}
			// Get the ICC color profile of the pixel data
			size_t icc_size;
			if (JXL_DEC_SUCCESS !=
				JxlDecoderGetICCProfileSize(
					cache.decoder.get(), JXL_COLOR_PROFILE_TARGET_DATA, &icc_size)) {
				return false;
			}
			icc_profile->resize(icc_size);
			if (JXL_DEC_SUCCESS != JxlDecoderGetColorAsICCProfile(
				cache.decoder.get(),
				JXL_COLOR_PROFILE_TARGET_DATA,
				icc_profile->data(), icc_profile->size())) {
				return false;
			}
		} else if (status == JXL_DEC_FRAME) {
			JxlFrameHeader header;
			JxlDecoderGetFrameHeader(cache.decoder.get(), &header);
			JxlAnimationHeader animation = cache.info.animation;
			if (animation.tps_numerator)
				frame_time = (int)(1000.0 * header.duration * animation.tps_denominator / animation.tps_numerator);
			else
				frame_time = 0;
		} else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
			// Opaque still images in the wide gamut working space are decoded as 16 bit RGB for the 16 bit copy of the
			// pixels (ICCProfileTransform::KeepPrecisePixels(), see ReadImage())
			cache.decode16 = cache.wide_gamut && cache.info.alpha_bits == 0 && !cache.info.have_animation &&
				ICCProfileTransform::KeepPrecisePixels();
			if (cache.decode16) {
				format = { 3, JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0 };
			}
			size_t nBytesPerPixel = cache.decode16 ? 6 : 4;
			size_t buffer_size;
			if (JXL_DEC_SUCCESS !=
				JxlDecoderImageOutBufferSize(cache.decoder.get(), &format, &buffer_size)) {
				return false;
			}
			if (buffer_size != (size_t)cache.info.xsize * cache.info.ysize * nBytesPerPixel) {
				return false;
			}
			pixels->resize((size_t)cache.info.xsize * cache.info.ysize * nBytesPerPixel);
			void* pixels_buffer = static_cast<void*>(pixels->data());
			size_t pixels_buffer_size = pixels->size() * sizeof(uint8_t);
			if (JXL_DEC_SUCCESS != JxlDecoderSetImageOutBuffer(cache.decoder.get(), &format,
				pixels_buffer,
				pixels_buffer_size)) {
				return false;
			}
		} else if (status == JXL_DEC_FULL_IMAGE) {
			// Full frame has been decoded

			xsize = cache.info.xsize;
			ysize = cache.info.ysize;
			have_animation = cache.info.have_animation;
			if (have_animation) {
				// Falls die Frame-Anzahl für diese Datei noch nicht ermittelt wurde: einmalig zählen
				if (cache.total_frames == 0) {
					cache.total_frames = CountJxlFrames(cache.data, cache.data_size);
				}
				frame_count = cache.total_frames;
			} else {
				frame_count = 1;
			}
			return true;
		} else if (status == JXL_DEC_SUCCESS) {
			// All decoding successfully finished, we are at the end of the file.
			// We must rewind the decoder to get a new frame.
			if (loop_check)
				return false; // escape infinite loop
			loop_check = true;
			JxlDecoderRewind(cache.decoder.get());
			// JXL_DEC_COLOR_ENCODING: the requested output color encoding is not kept when rewinding, it is set again
			JxlDecoderSubscribeEvents(cache.decoder.get(), JXL_DEC_COLOR_ENCODING | JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE);
			JxlDecoderSetInput(cache.decoder.get(), cache.data, cache.data_size);
			JxlDecoderCloseInput(cache.decoder.get());
		} else if (status == JXL_DEC_BOX) {
			if (!cache.exif.empty()) {
				size_t remaining = JxlDecoderReleaseBoxBuffer(cache.decoder.get());
				cache.exif.resize(cache.exif.size() - remaining);
			} else {
				JxlBoxType type;
				if (JXL_DEC_SUCCESS !=
					JxlDecoderGetBoxType(cache.decoder.get(), type, true)) {
					return false;
				}
				if (!memcmp(type, "Exif", 4)) {
					cache.exif.resize(kChunkSize);
					JxlDecoderSetBoxBuffer(cache.decoder.get(), cache.exif.data(), cache.exif.size());
				}
			}
		} else if (status == JXL_DEC_BOX_NEED_MORE_OUTPUT) {
			size_t remaining = JxlDecoderReleaseBoxBuffer(cache.decoder.get());
			output_pos += kChunkSize - remaining;
			cache.exif.resize(cache.exif.size() + kChunkSize);
			JxlDecoderSetBoxBuffer(cache.decoder.get(), cache.exif.data() + output_pos, cache.exif.size() - output_pos);
		} else if (status == JXL_DEC_BOX_COMPLETE) {
			if (!cache.exif.empty()) {
				size_t remaining = JxlDecoderReleaseBoxBuffer(cache.decoder.get());
				cache.exif.resize(cache.exif.size() - remaining);
				return true;
			}
		} else {
			return false;
		}
	}
}

void* JxlReader::ReadImage(int& width,
	int& height,
	int& nchannels,
	bool& has_animation,
	int& frame_count,
	int& frame_time,
	void*& exif_chunk,
	bool& outOfMemory,
	const void* buffer,
	int sizebytes,
	void** ppPixels16)
{
	if (ppPixels16 != NULL) {
		*ppPixels16 = NULL;
	}
	outOfMemory = false;
	width = height = 0;
	nchannels = 4;
	has_animation = false;
	unsigned char* pPixelData = NULL;
	exif_chunk = NULL;


	std::vector<uint8_t> pixels;
	std::vector<uint8_t> icc_profile;
	if (!DecodeJpegXlOneShot((const uint8_t*)buffer, sizebytes, &pixels, width, height,
		has_animation, frame_count, frame_time, &icc_profile, outOfMemory)) {
		return NULL;
	}
	size_t size = (size_t)width * height * nchannels;
	pPixelData = new(std::nothrow) unsigned char[size];
	if (pPixelData == NULL) {
		outOfMemory = true;
		return NULL;
	}
	// Decoded as 16 bit RGB (see DecodeJpegXlOneShot()): the 16 bit copy of the pixels (B, G, R, lines padded to
	// 4 bytes, see CJPEGImage::SetPrecisePixels()), and the pixels rounded to 8 bit RGBA as decoded otherwise
	uint8_t* pPixels16 = NULL;
	if (cache.decode16) {
		size_t nStride16 = (size_t)Helpers::DoPadding(width * 6, 4);
		pPixels16 = (ppPixels16 == NULL) ? NULL : new(std::nothrow) uint8_t[nStride16 * height];
		std::vector<uint8_t> pixels8;
		pixels8.resize(size);
		const uint16_t* pRGB16 = (const uint16_t*)pixels.data();
		uint8_t* pRGBA8 = pixels8.data();
		int nWidth = width;
		CBasicProcessing::ProcessInParallel(width, height, [=](int nFirstLine, int nEndLine) {
			for (int y = nFirstLine; y < nEndLine; y++) {
				const uint16_t* s = pRGB16 + (size_t)y * nWidth * 3;
				uint8_t* d8 = pRGBA8 + (size_t)y * nWidth * 4;
				uint16_t* d16 = (pPixels16 == NULL) ? NULL : (uint16_t*)(pPixels16 + (size_t)y * nStride16);
				if (d16 != NULL) {
					memset(d16, 0, nStride16); // padding
				}
				for (int x = 0; x < nWidth; x++, s += 3, d8 += 4) {
					// v * 255 / 65535 = v / 257, rounded
					d8[0] = (uint8_t)((s[0] + 128) / 257);
					d8[1] = (uint8_t)((s[1] + 128) / 257);
					d8[2] = (uint8_t)((s[2] + 128) / 257);
					d8[3] = 0xFF;
					if (d16 != NULL) {
						d16[0] = s[2];
						d16[1] = s[1];
						d16[2] = s[0];
						d16 += 3;
					}
				}
			}
		});
		pixels.swap(pixels8);
	}
	if (cache.transform == NULL)
		cache.transform = ICCProfileTransform::CreateTransform(icc_profile.data(), icc_profile.size(), ICCProfileTransform::FORMAT_RGBA);
	if (cache.wide_gamut) {
		ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_JXL_ORIGINAL, cache.original_profile_name);
	}
	if (pPixels16 != NULL) {
		if (cache.transform == NULL) {
			*ppPixels16 = pPixels16; // the pixels stay in the wide gamut working space (the profile is kept with the image)
		} else {
			delete[] pPixels16; // converted to sRGB in 8 bit
		}
	}
	if (!ICCProfileTransform::DoTransform(cache.transform, pixels.data(), pPixelData, width, height)) {
		// RGBA -> BGRA conversion (with little-endian integers)
		uint32_t* data = (uint32_t*)pixels.data();
		for (size_t i = 0; i * sizeof(uint32_t) < size; i++) {
			((uint32_t*)pPixelData)[i] = _rotr(_byteswap_ulong(data[i]), 8);
		}
	}

	// Copy Exif data into the format understood by CEXIFReader
	if (!cache.exif.empty() && cache.exif.size() > 8 && cache.exif.size() < 65532) {
		exif_chunk = malloc(cache.exif.size() + 6);
		if (exif_chunk != NULL) {
			memcpy(exif_chunk, "\xFF\xE1\0\0Exif\0\0", 10);
			*((unsigned short*)exif_chunk + 1) = _byteswap_ushort(cache.exif.size() + 4);
			memcpy((uint8_t*)exif_chunk + 10, cache.exif.data() + 4, cache.exif.size() - 4);
		}
	}

	if (!has_animation)
		DeleteCache();

	return pPixelData;
}

void JxlReader::DeleteCache() {
	// Do NOT free cache.data at this point! 
	// It is a buffer allocated in CImageLoadThread.
	// CImageLoadThread is responsible for freeing it.
	
	ICCProfileTransform::DeleteTransform(cache.transform);
	// Setting the decoder and runner to 0 (NULL) will automatically destroy them
	cache = { 0 };
}
