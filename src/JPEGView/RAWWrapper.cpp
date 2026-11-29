#include "stdafx.h"

#include "RAWWrapper.h"
#include "libraw/libraw.h"
#include "Helpers.h"
#include "ICCProfileTransform.h"
#include "TJPEGWrapper.h"
#include "RawMetadata.h"
#include "MaxImageDef.h"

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
		RawProcessor.imgdata.params.output_bps = 8;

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
		if (RawProcessor.copy_mem_image(pPixelData, stride, 1) != LIBRAW_SUCCESS) {
			delete[] pPixelData;
			return NULL;
		}

		void* transform = ICCProfileTransform::CreateTransform(RawProcessor.imgdata.color.profile, RawProcessor.imgdata.color.profile_length, ICCProfileTransform::FORMAT_BGR);
		ICCProfileTransform::DoTransform(transform, pPixelData, pPixelData, width, height, stride);
		ICCProfileTransform::DeleteTransform(transform);

		CRawMetadata* metadata = new CRawMetadata(RawProcessor.imgdata.idata.make, RawProcessor.imgdata.idata.model, RawProcessor.imgdata.other.timestamp,
			RawProcessor.imgdata.color.flash_used != 0.0f, RawProcessor.imgdata.other.iso_speed, RawProcessor.imgdata.other.shutter,
			RawProcessor.imgdata.other.focal_len, RawProcessor.imgdata.other.aperture, RawProcessor.imgdata.sizes.flip, width, height,
			RawProcessor.imgdata.other.parsed_gps.latitude, RawProcessor.imgdata.other.parsed_gps.latref, RawProcessor.imgdata.other.parsed_gps.longitude,
			RawProcessor.imgdata.other.parsed_gps.longref, RawProcessor.imgdata.other.parsed_gps.altitude, RawProcessor.imgdata.other.parsed_gps.altref);

		if (pPixelData)
			Image = new CJPEGImage(width, height, pPixelData, NULL, colors, 0, IF_CameraRAW, eContainerFormat, bIsAnimation, nFrameIndex, nNumberOfFrames, nFrameTimeMs, NULL, false, metadata);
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
