#include "stdafx.h"

#include "RAWWrapper.h"
#include "libraw/libraw.h"
#include "Helpers.h"
#include "ICCProfileTransform.h"
#include "TJPEGWrapper.h"
#include "RawMetadata.h"
#include "MaxImageDef.h"
#include "BasicProcessing.h"

CJPEGImage* RawReader::ReadImage(LPCTSTR strFileName, bool& bOutOfMemory, bool bGetThumb)
{
	LibRaw RawProcessor;
	if (RawProcessor.open_file(strFileName) != LIBRAW_SUCCESS) {
		return NULL;
	}
	return RawReader::ReadImage(RawProcessor, bOutOfMemory, bGetThumb);
}

CJPEGImage* RawReader::ReadImage(const void* buffer, size_t size, bool& bOutOfMemory, bool bGetThumb, EImageFormat eContainerFormat, bool bIsAnimation, int nFrameIndex, int nNumberOfFrames, int nFrameTimeMs)
{
	LibRaw RawProcessor;
	if (RawProcessor.open_buffer(buffer, size) != LIBRAW_SUCCESS) {
		return NULL;
	}
	return RawReader::ReadImage(RawProcessor, bOutOfMemory, bGetThumb, eContainerFormat, bIsAnimation, nFrameIndex, nNumberOfFrames, nFrameTimeMs);
}

CJPEGImage* RawReader::ReadImage(LibRaw &RawProcessor, bool& bOutOfMemory, bool bGetThumb, EImageFormat eContainerFormat, bool bIsAnimation, int nFrameIndex, int nNumberOfFrames, int nFrameTimeMs)
{
	unsigned char* pPixelData = NULL;
	int width, height, colors, bps;
	
	CJPEGImage* Image = NULL;
	if (!bGetThumb) {
		// With display color management the output keeps colors outside of sRGB: it is encoded in the wide gamut working
		// space (Rec. 2020 primaries, sRGB tone curve, see ICCProfileTransform::CaptureWideGamutProfile()), else in sRGB
		bool bWideGamut = ICCProfileTransform::KeepEmbeddedColorSpace();
		// 16 bit output for the 16 bit copy of the pixels (see ICCProfileTransform::KeepPrecisePixels()), the 8 bit pixels
		// are rounded from it
		bool b16Bit = bWideGamut && ICCProfileTransform::KeepPrecisePixels();
		libraw_output_params_t& params = RawProcessor.imgdata.params;
		params.output_bps = b16Bit ? 16 : 8;
		params.use_camera_wb = 1;      // white balance as shot (LibRaw's default are daylight multipliers)
		params.no_auto_bright = 1;     // exposure as shot (LibRaw's default brightens by the histogram, clipping 1%)
		params.gamm[0] = 1.0 / 2.4;    // sRGB tone curve, as the output is shown (LibRaw's default is BT.709)
		params.gamm[1] = 12.92;
		params.output_color = bWideGamut ? 8 /* Rec. 2020 */ : 1 /* sRGB */;

		// DNG files can tell an exposure correction (BaselineExposure tag, in EV), applied by raw converters by default.
		// LibRaw sets imgdata.color.dng_levels.baseline_exposure to -999 if the tag is missing (and does not set the
		// LIBRAW_DNGFM_BASELINEEXPOSURE flag in imgdata.color.dng_levels.parsedfields, only in its per IFD copies).
		float fBaselineExposure = RawProcessor.imgdata.color.dng_levels.baseline_exposure;
		if (RawProcessor.imgdata.idata.dng_version != 0 && fBaselineExposure > -100.0f && fabs(fBaselineExposure) >= 0.01f) {
			params.exp_correc = 1;
			params.exp_shift = (float)pow(2.0, max(-2.0, min(3.0, (double)fBaselineExposure))); // LibRaw: 0.25 to 8
			params.exp_preser = 1.0f; // compresses the highlights instead of clipping them when brightening
		}

		// Must unpack and process first to get accurate info
		if (RawProcessor.unpack() != LIBRAW_SUCCESS || RawProcessor.dcraw_process() != LIBRAW_SUCCESS) {
			return NULL;
		}

		RawProcessor.get_mem_image_format(&width, &height, &colors, &bps);

		if (width > MAX_IMAGE_DIMENSION || height > MAX_IMAGE_DIMENSION) {
			return NULL;
		}

		if ((double)width * height > MAX_IMAGE_PIXELS) {
			bOutOfMemory = true;
			return NULL;
		}

		int stride = Helpers::DoPadding(width * colors, 4);
		
		pPixelData = new(std::nothrow) unsigned char[stride * height];
		if (pPixelData == NULL) {
			bOutOfMemory = true;
			return NULL;
		}
		unsigned char* pPixels16 = NULL;
		if (bps == 16) {
			// 16 bit: B, G, R (lines padded to 4 bytes), the 8 bit pixels rounded from it
			int stride16 = Helpers::DoPadding(width * colors * 2, 4);
			pPixels16 = new(std::nothrow) unsigned char[(size_t)stride16 * height];
			if (pPixels16 == NULL || RawProcessor.copy_mem_image(pPixels16, stride16, 1) != LIBRAW_SUCCESS) {
				bOutOfMemory = pPixels16 == NULL;
				delete[] pPixels16;
				delete[] pPixelData;
				return NULL;
			}
			for (int y = 0; y < height; y++) {
				memset(pPixels16 + (size_t)y * stride16 + (size_t)width * colors * 2, 0, stride16 - width * colors * 2); // padding
			}
			if (colors == 3) {
				CBasicProcessing::Convert48bppTo8Bit(width, height, pPixels16, pPixelData, 3);
			} else {
				for (int y = 0; y < height; y++) {
					const unsigned short* s = (const unsigned short*)(pPixels16 + (size_t)y * stride16);
					unsigned char* d = pPixelData + (size_t)y * stride;
					for (int i = 0; i < width * colors; i++) {
						d[i] = (unsigned char)((s[i] + 128) / 257);
					}
				}
				// The 16 bit copy is B, G, R: monochrome images (one channel, cameras without color filter array) get the
				// gray value in all three, as the 8 bit gray pixels (see CJPEGImage). That is the same neutral gray in the
				// working space, which has the same tone curve.
				unsigned char* pBGR16 = NULL;
				if (colors == 1) {
					int strideBGR16 = Helpers::DoPadding(width * 6, 4);
					pBGR16 = new(std::nothrow) unsigned char[(size_t)strideBGR16 * height];
					if (pBGR16 == NULL) {
						ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_OUT_OF_MEMORY_LOADING);
					} else {
						for (int y = 0; y < height; y++) {
							const unsigned short* s = (const unsigned short*)(pPixels16 + (size_t)y * stride16);
							unsigned short* d = (unsigned short*)(pBGR16 + (size_t)y * strideBGR16);
							for (int x = 0; x < width; x++, d += 3) {
								d[0] = d[1] = d[2] = s[x];
							}
							memset(d, 0, strideBGR16 - (size_t)width * 6); // padding
						}
					}
				}
				delete[] pPixels16;
				pPixels16 = pBGR16;
			}
		} else if (RawProcessor.copy_mem_image(pPixelData, stride, 1) != LIBRAW_SUCCESS) {
			delete[] pPixelData;
			return NULL;
		}

		// The output is already in the output color space set above. An ICC profile embedded in the RAW file
		// (imgdata.color.profile) describes the camera colors before this conversion and must not be applied again.
		if (bWideGamut) {
			ICCProfileTransform::CaptureWideGamutProfile();
			ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_CAMERA);
		}

		CRawMetadata* metadata = new CRawMetadata(RawProcessor.imgdata.idata.make, RawProcessor.imgdata.idata.model, RawProcessor.imgdata.other.timestamp,
			RawProcessor.imgdata.color.flash_used != 0.0f, RawProcessor.imgdata.other.iso_speed, RawProcessor.imgdata.other.shutter,
			RawProcessor.imgdata.other.focal_len, RawProcessor.imgdata.other.aperture, RawProcessor.imgdata.sizes.flip, width, height,
			RawProcessor.imgdata.other.parsed_gps.latitude, RawProcessor.imgdata.other.parsed_gps.latref, RawProcessor.imgdata.other.parsed_gps.longitude,
			RawProcessor.imgdata.other.parsed_gps.longref, RawProcessor.imgdata.other.parsed_gps.altitude, RawProcessor.imgdata.other.parsed_gps.altref);

		if (pPixelData) {
			Image = new CJPEGImage(width, height, pPixelData, NULL, colors, 0, IF_CameraRAW, eContainerFormat, bIsAnimation, nFrameIndex, nNumberOfFrames, nFrameTimeMs, NULL, false, metadata);
			Image->SetPrecisePixels(pPixels16);
		} else {
			delete[] pPixels16;
		}
	} else if (RawProcessor.is_jpeg_thumb()) {
		TJSAMP eChromoSubSampling;
		if (RawProcessor.unpack_thumb() != LIBRAW_SUCCESS) {
			return NULL;
		}
		libraw_processed_image_t* thumb = RawProcessor.dcraw_make_mem_thumb();
		if (thumb == NULL) {
			return NULL;
		}
		// The embedded JPEG is in the color space set in the camera. Without own profile or EXIF color space, LibRaw
		// tells it from the EXIF or maker note data of the RAW file.
		bool bAdobeRGB = RawProcessor.imgdata.color.ExifColorSpace == LIBRAW_COLORSPACE_AdobeRGB;
		pPixelData = (unsigned char*)TurboJpeg::ReadImage(width, height, colors, eChromoSubSampling, bOutOfMemory, thumb->data, thumb->data_size, bAdobeRGB);
		if (pPixelData != NULL && (colors == 3 || colors == 1))
		{
			CRawMetadata* metadata = new CRawMetadata(RawProcessor.imgdata.idata.make, RawProcessor.imgdata.idata.model, RawProcessor.imgdata.other.timestamp,
				RawProcessor.imgdata.color.flash_used != 0.0f, RawProcessor.imgdata.other.iso_speed, RawProcessor.imgdata.other.shutter,
				RawProcessor.imgdata.other.focal_len, RawProcessor.imgdata.other.aperture, RawProcessor.imgdata.sizes.flip, width, height,
				RawProcessor.imgdata.other.parsed_gps.latitude, RawProcessor.imgdata.other.parsed_gps.latref, RawProcessor.imgdata.other.parsed_gps.longitude,
				RawProcessor.imgdata.other.parsed_gps.longref, RawProcessor.imgdata.other.parsed_gps.altitude, RawProcessor.imgdata.other.parsed_gps.altref);

			Image = new CJPEGImage(width, height, pPixelData, NULL /* Helpers::FindEXIFBlock(thumb->data, thumb->data_size) */, colors,
				Helpers::CalculateJPEGFileHash(thumb->data, thumb->data_size), IF_JPEG_Embedded, eContainerFormat, bIsAnimation, nFrameIndex, nNumberOfFrames, nFrameTimeMs, NULL, false, metadata);

			Image->SetJPEGComment(Helpers::GetJPEGComment(thumb->data, thumb->data_size));
			Image->SetJPEGChromoSampling(eChromoSubSampling);
		}
		RawProcessor.dcraw_clear_mem(thumb);
	}
	// RawProcessor.recycle();

	return Image;
}
