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
#include "NLS.h"

// True if a color encoding is sRGB: then the pixels are not converted (no profile), like PNG images with an sRGB chunk.
// Gray with the sRGB tone curve is sRGB too (the decoder outputs the gray values as R = G = B).
static bool IsSRGBEncoding(const JxlColorEncoding& encoding) {
	return (encoding.color_space == JXL_COLOR_SPACE_GRAY || (encoding.color_space == JXL_COLOR_SPACE_RGB && encoding.primaries == JXL_PRIMARIES_SRGB)) &&
		encoding.white_point == JXL_WHITE_POINT_D65 && encoding.transfer_function == JXL_TRANSFER_FUNCTION_SRGB;
}

static CString GetTransferFunctionName(const JxlColorEncoding& encoding) {
	CString sName;
	switch (encoding.transfer_function) {
		case JXL_TRANSFER_FUNCTION_709: sName = _T("BT.709"); break;
		case JXL_TRANSFER_FUNCTION_LINEAR: sName = CNLS::GetString(_T("linear")); break;
		case JXL_TRANSFER_FUNCTION_SRGB: sName = _T("sRGB"); break;
		case JXL_TRANSFER_FUNCTION_PQ: sName = _T("PQ"); break;
		case JXL_TRANSFER_FUNCTION_DCI: sName = _T("DCI"); break;
		case JXL_TRANSFER_FUNCTION_HLG: sName = _T("HLG"); break;
		case JXL_TRANSFER_FUNCTION_GAMMA:
			// gamma: the encoding exponent, e.g. 0.45455 for gamma 2.2
			if (encoding.gamma > 0.0) {
				sName.Format(CNLS::GetString(_T("gamma %.2f")), 1.0 / encoding.gamma);
				break;
			}
			// fall through
		default: sName = CNLS::GetString(_T("unknown")); break;
	}
	return sName;
}

// What a color encoding (enum values instead of an ICC profile, the decoder creates the ICC profile from them) is
// recognized as and its values, for the About dialog (ICCProfileTransform::CColorSource::Details), e.g.
// "sRGB, white point D65, primaries sRGB, transfer sRGB, rendering intent perceptual". pDecoded: the color encoding of
// the decoded pixels if it differs (lossy images with linear transfer, see SetOutputColorEncoding()), else NULL.
static CString DescribeColorEncoding(const JxlColorEncoding& encoding, const JxlColorEncoding* pDecoded, bool bSRGB) {
	CString sText = bSRGB ? CString(_T("sRGB")) : CString();
	auto add = [&](const CString& sPart) {
		if (!sText.IsEmpty()) sText += _T(", ");
		sText += sPart;
	};
	if (encoding.color_space == JXL_COLOR_SPACE_GRAY) {
		add(CNLS::GetString(_T("gray")));
	} else if (encoding.color_space == JXL_COLOR_SPACE_XYB) {
		add(_T("XYB"));
	} else if (encoding.color_space != JXL_COLOR_SPACE_RGB) {
		add(CNLS::GetString(_T("unknown color space")));
	}
	CString sValue, sPart;
	switch (encoding.white_point) {
		case JXL_WHITE_POINT_D65: sValue = _T("D65"); break;
		case JXL_WHITE_POINT_E: sValue = _T("E"); break;
		case JXL_WHITE_POINT_DCI: sValue = _T("DCI"); break;
		default: sValue.Format(_T("%.4f %.4f"), encoding.white_point_xy[0], encoding.white_point_xy[1]); break;
	}
	sPart.Format(CNLS::GetString(_T("white point %s")), (LPCTSTR)sValue);
	add(sPart);
	if (encoding.color_space == JXL_COLOR_SPACE_RGB) {
		switch (encoding.primaries) {
			case JXL_PRIMARIES_SRGB: sValue = _T("sRGB"); break;
			case JXL_PRIMARIES_2100: sValue = _T("BT.2100"); break;
			case JXL_PRIMARIES_P3: sValue = _T("P3"); break;
			default: sValue = CNLS::GetString(_T("custom")); break;
		}
		sPart.Format(CNLS::GetString(_T("primaries %s")), (LPCTSTR)sValue);
		add(sPart);
	}
	if (pDecoded != NULL && pDecoded->transfer_function != encoding.transfer_function) {
		sPart.Format(CNLS::GetString(_T("transfer %s, decoded with transfer %s")), (LPCTSTR)GetTransferFunctionName(encoding),
			(LPCTSTR)GetTransferFunctionName(*pDecoded));
	} else {
		sPart.Format(CNLS::GetString(_T("transfer %s")), (LPCTSTR)GetTransferFunctionName(encoding));
	}
	add(sPart);
	add(ICCProfileTransform::DescribeRenderingIntent(encoding.rendering_intent));
	return sText;
}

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
	bool decode16; // decoded as 16 bit RGBA for the 16 bit copy of the pixels (see JxlReader::ReadImage())
	bool srgb; // the decoded pixels are sRGB (color encoding, see IsSRGBEncoding()): not converted, no profile
	CString original_profile_name; // name of the original ICC profile if wide_gamut
	CString encoding_details; // the color encoding if the image has one instead of an ICC profile (see DescribeColorEncoding())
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
			// Color encoding instead of an ICC profile: the decoder creates the ICC profile above from it. Decoded pixels
			// in sRGB are not converted (see ReadImage()).
			JxlColorEncoding original, decoded;
			bool bOriginalEncoding = JXL_DEC_SUCCESS == JxlDecoderGetColorAsEncodedProfile(cache.decoder.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, &original);
			bool bDecodedEncoding = JXL_DEC_SUCCESS == JxlDecoderGetColorAsEncodedProfile(cache.decoder.get(), JXL_COLOR_PROFILE_TARGET_DATA, &decoded);
			cache.srgb = bDecodedEncoding && IsSRGBEncoding(decoded);
			cache.encoding_details = bOriginalEncoding ? DescribeColorEncoding(original, bDecodedEncoding ? &decoded : NULL, cache.srgb) : CString();
		} else if (status == JXL_DEC_FRAME) {
			JxlFrameHeader header;
			JxlDecoderGetFrameHeader(cache.decoder.get(), &header);
			JxlAnimationHeader animation = cache.info.animation;
			if (animation.tps_numerator)
				frame_time = (int)(1000.0 * header.duration * animation.tps_denominator / animation.tps_numerator);
			else
				frame_time = 0;
		} else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
			// PreciseDisplayColors=true: lossy images (decoded in floating point) and images with more than 8 bits per
			// channel are decoded as 16 bit RGBA for the 16 bit copy of the pixels, also with alpha and animated (see ReadImage())
			cache.decode16 = (!cache.info.uses_original_profile || cache.info.bits_per_sample > 8) &&
				ICCProfileTransform::KeepPrecisePixels();
			if (cache.decode16) {
				format = { 4, JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0 };
			}
			size_t nBytesPerPixel = cache.decode16 ? 8 : 4;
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
	unsigned char* pPixelData = NULL;
	exif_chunk = NULL;


	std::vector<uint8_t> pixels;
	std::vector<uint8_t> icc_profile;
	if (!DecodeJpegXlOneShot((const uint8_t*)buffer, sizebytes, &pixels, width, height,
		has_animation, frame_count, frame_time, &icc_profile, outOfMemory)) {
		return NULL;
	}
	if (pBitDepth != NULL) {
		*pBitDepth = cache.info.bits_per_sample;
	}
	size_t size = (size_t)width * height * nchannels;
	pPixelData = new(std::nothrow) unsigned char[size];
	if (pPixelData == NULL) {
		outOfMemory = true;
		return NULL;
	}
	if (cache.transform == NULL && !cache.srgb)
		cache.transform = ICCProfileTransform::CreateTransform(icc_profile.data(), icc_profile.size(), ICCProfileTransform::FORMAT_RGBA);
	if (cache.wide_gamut) {
		ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_JXL_ORIGINAL, cache.original_profile_name);
	} else if (!cache.encoding_details.IsEmpty()) {
		ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_JXL_ENCODING, CString(), cache.encoding_details);
	}
	// Decoded as 16 bit RGBA (see DecodeJpegXlOneShot()): rounded to 8 bit RGBA as decoded otherwise, and handed over as
	// 16 bit B, G, R, A for the 16 bit copy of the pixels if they stay in their color space (no transform)
	if (cache.decode16) {
		uint8_t* pBGRA16 = (ppBGRA16 == NULL || cache.transform != NULL) ? NULL : new(std::nothrow) uint8_t[(size_t)width * height * 8];
		if (pBGRA16 == NULL && ppBGRA16 != NULL && cache.transform == NULL) {
			ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_OUT_OF_MEMORY_LOADING); // 8 bit pixels only
		}
		std::vector<uint8_t> pixels8;
		pixels8.resize(size);
		const uint16_t* pRGBA16 = (const uint16_t*)pixels.data();
		uint8_t* pRGBA8 = pixels8.data();
		uint16_t* pDst16 = (uint16_t*)pBGRA16;
		int nWidth = width;
		CBasicProcessing::ProcessInParallel(width, height, [=](int nFirstLine, int nEndLine) {
			for (size_t i = (size_t)nFirstLine * nWidth * 4, n = (size_t)nEndLine * nWidth * 4; i < n; i += 4) {
				const uint16_t* s = pRGBA16 + i;
				uint8_t* d8 = pRGBA8 + i;
				// v * 255 / 65535 = v / 257, rounded
				d8[0] = (uint8_t)((s[0] + 128) / 257);
				d8[1] = (uint8_t)((s[1] + 128) / 257);
				d8[2] = (uint8_t)((s[2] + 128) / 257);
				d8[3] = (uint8_t)((s[3] + 128) / 257);
				if (pDst16 != NULL) {
					pDst16[i] = s[2];
					pDst16[i + 1] = s[1];
					pDst16[i + 2] = s[0];
					pDst16[i + 3] = s[3];
				}
			}
		});
		pixels.swap(pixels8);
		if (pBGRA16 != NULL) {
			*ppBGRA16 = pBGRA16;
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
