
#include "StdAfx.h"
#include "ImageLoadThread.h"
#include <gdiplus.h>
#include <wincodec.h>
#include "JPEGImage.h"
#include "MessageDef.h"
#include "Helpers.h"
#include "SettingsProvider.h"
#include "ReaderBMP.h"
#include "ReaderTGA.h"
#include "BasicProcessing.h"
#include "dcraw_mod.h"
#include "TJPEGWrapper.h"
#include "PNGWrapper.h"
#include "JXLWrapper.h"
#include "HEIFWrapper.h"
#include "AVIFWrapper.h"
#include "RAWWrapper.h"
#include "WEBPWrapper.h"
#include "QOIWrapper.h"
#include "PSDWrapper.h"
#include "MaxImageDef.h"
#include "ICCProfileTransform.h"
#include <vector>

#include "zip/zip.h"

using namespace Gdiplus;

using namespace bit7z;
#include "bit7z/include/bitfileextractor.hpp"
#include "bit7z/include/bitarchivereader.hpp"

// static initializers
volatile int CImageLoadThread::m_curHandle = 0;

/////////////////////////////////////////////////////////////////////////////////////////////
// static helpers
/////////////////////////////////////////////////////////////////////////////////////////////

// find image format from an in-memory 16-byte header, with sFileName used only
// as a fallback for the extension-based check (Helpers::GetImageFormat) and the
// magic-byte checks that must run after it. sFileName does not need to point to
// an actual file on disk - only its name/extension is used here.
static EImageFormat GetImageFormatInMemory(const unsigned char* pHeader, LPCTSTR sFileName) {

	if (pHeader[0] == 0x42 && pHeader[1] == 0x4d) {
		return IF_WindowsBMP;
	} else if (pHeader[0] == 0xff && pHeader[1] == 0xd8) {
		return IF_JPEG;
	} else if (pHeader[0] == 0x89 && pHeader[1] == 'P' && pHeader[2] == 'N' && pHeader[3] == 'G' &&
		pHeader[4] == 0x0d && pHeader[5] == 0x0a && pHeader[6] == 0x1a && pHeader[7] == 0x0a) {
		return IF_PNG;
	} else if (pHeader[0] == 'G' && pHeader[1] == 'I' && pHeader[2] == 'F' && pHeader[3] == '8' &&
		(pHeader[4] == '7' || pHeader[4] == '9') && pHeader[5] == 'a') {
		return IF_GIF;
	} else if (pHeader[0] == 'R' && pHeader[1] == 'I' && pHeader[2] == 'F' && pHeader[3] == 'F' &&
		pHeader[8] == 'W' && pHeader[9] == 'E' && pHeader[10] == 'B' && pHeader[11] == 'P') {
		return IF_WEBP;
	} else if ((pHeader[0] == 0xff && pHeader[1] == 0x0a) ||
		memcmp(pHeader, "\x00\x00\x00\x0cJXL\x20\x0d\x0a\x87\x0a", 12) == 0) {
		return IF_JXL;
	} else if (!memcmp(pHeader + 4, "ftyp", 4)) {
		// https://github.com/strukturag/libheif/issues/83
		// https://github.com/strukturag/libheif/blob/ce1e4586b6222588c5afcd60c7ba9caa86bcc58c/libheif/heif.h#L602-L805

		// AV1: avif, avis
		if (!memcmp(pHeader + 8, "avi", 3))
			return IF_AVIF;
		// H265: heic, heix, hevc, hevx, heim, heis, hevm, hevs
		if (!memcmp(pHeader + 8, "hei", 3) || !memcmp(pHeader + 8, "hev", 3))
			return IF_HEIF;
		// Canon CR3
		if (!memcmp(pHeader + 8, "crx ", 4))
			return IF_CameraRAW;
	} else if (pHeader[0] == 'q' && pHeader[1] == 'o' && pHeader[2] == 'i' && pHeader[3] == 'f') {
		return IF_QOI;
	} else if (pHeader[0] == '8' && pHeader[1] == 'B' && pHeader[2] == 'P' && pHeader[3] == 'S') {
		return IF_PSD;
	} else if (pHeader[0] == 'P' && pHeader[1] == 'K' && pHeader[2] == 0x03 && pHeader[3] == 0x04) {
		return IF_ZIP;
	}

	// default fallback if no matches based on magic bytes
	EImageFormat eImageFormat = Helpers::GetImageFormat(sFileName);

	if (eImageFormat != IF_Unknown) {
		return eImageFormat;
	} else if (!memcmp(pHeader + 4, "ftyp", 4)) {
		// Unspecified encoding (possibly AVIF or HEIF): mif1, mif2, msf1, miaf, 1pic
		return IF_AVIF;
	} else if (!memcmp(pHeader, "II*\0", 4) || !memcmp(pHeader, "MM\0*", 4)) {
		// Must be checked after file extension to avoid classifying RAW as TIFF
		// A few RAW image formats use TIFF as the container
		// ex: CR2 - http://lclevy.free.fr/cr2/#key_info
		// ex: DNG - https://www.adobe.com/creativecloud/file-types/image/raw/dng-file.html#dng
		return IF_TIFF;
	} else if (pHeader[0] == 0x00 && pHeader[1] == 0x00 && pHeader[2] == 0x01 && pHeader[3] == 0x00) {
		return IF_ICO;
	}
	return IF_Unknown;
}

// opens the file, reads up to 16 header bytes, and determines the image format
static EImageFormat GetImageFormat(LPCTSTR sFileName) {
	FILE *fptr;
	if ((fptr = _tfopen(sFileName, _T("rb"))) == NULL) {
		return IF_Unknown;
	}
	unsigned char header[16] = { 0 };
	int nSize = (int)fread((void*)header, 1, 16, fptr);
	fclose(fptr);
	if (nSize < 2) {
		return IF_Unknown;
	}

	return GetImageFormatInMemory(header, sFileName);
}

static EImageFormat GetBitmapFormat(Gdiplus::Bitmap * pBitmap) {
	GUID guid{ 0 };
	pBitmap->GetRawFormat(&guid);
	if (guid == Gdiplus::ImageFormatBMP) {
		return IF_WindowsBMP;
	} else if (guid == Gdiplus::ImageFormatPNG) {
		return IF_PNG;
	} else if (guid == Gdiplus::ImageFormatGIF) {
		return IF_GIF;
	} else if (guid == Gdiplus::ImageFormatTIFF) {
		return IF_TIFF;
	} else if (guid == Gdiplus::ImageFormatJPEG || guid == Gdiplus::ImageFormatEXIF) {
		return IF_JPEG;
	} else {
		return IF_Unknown;
	}
}

// True if GDI+ shall apply embedded color profiles when loading. Not the case when the embedded profile is kept
// with the image and applied when painting (ICCProfileTransform::KeepEmbeddedColorSpace()).
static bool UseGDIPlusICM() {
	return CSettingsProvider::This().UseImageColorProfiles() && !ICCProfileTransform::KeepEmbeddedColorSpace();
}

// Gets the embedded ICC profile of a GDI+ bitmap, empty if none.
// The property is only asked for if the image has it: asking for a missing property sets the "last status" of the
// bitmap, which ConvertGDIPlusBitmapToJPEGImage() takes as read error (e.g. all GIFs failed with display color management).
static std::vector<unsigned char> GetGDIPlusICCProfile(Gdiplus::Bitmap* pBitmap) {
	std::vector<unsigned char> profile;
	UINT nCount = (pBitmap == NULL) ? 0 : pBitmap->GetPropertyCount();
	if (nCount == 0) {
		return profile;
	}
	std::vector<PROPID> propertyIds(nCount);
	if (pBitmap->GetPropertyIdList(nCount, propertyIds.data()) != Gdiplus::Ok) {
		return profile;
	}
	bool bHasProfile = false;
	for (UINT i = 0; i < nCount; i++) {
		bHasProfile = bHasProfile || propertyIds[i] == PropertyTagICCProfile;
	}
	UINT nSize = bHasProfile ? pBitmap->GetPropertyItemSize(PropertyTagICCProfile) : 0;
	if (nSize > sizeof(Gdiplus::PropertyItem)) {
		std::vector<char> buffer(nSize);
		Gdiplus::PropertyItem* pItem = (Gdiplus::PropertyItem*)buffer.data();
		if (pBitmap->GetPropertyItem(PropertyTagICCProfile, nSize, pItem) == Gdiplus::Ok && pItem->value != NULL && pItem->length > 0) {
			const unsigned char* pValue = (const unsigned char*)pItem->value;
			profile.assign(pValue, pValue + pItem->length);
		}
	}
	return profile;
}

// Extracts the ICC profile from the APP2 "ICC_PROFILE" markers of a JPEG stream (the profile may be split into several markers)
static std::vector<unsigned char> GetJPEGICCProfile(const void* pBuffer, long long nSize) {
	std::vector<unsigned char> profile;
	const unsigned char* p = (const unsigned char*)pBuffer;
	if (p == NULL || nSize < 4 || p[0] != 0xFF || p[1] != 0xD8) {
		return profile;
	}
	std::vector<std::vector<unsigned char>> chunks;
	long long i = 2;
	while (i + 4 <= nSize && p[i] == 0xFF) {
		unsigned char marker = p[i + 1];
		if (marker == 0xFF) { i++; continue; } // fill byte
		if (marker == 0xD9 || marker == 0xDA) break; // EOI or start of scan: no more APP markers
		if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) { i += 2; continue; } // markers without length
		int nLength = (p[i + 2] << 8) | p[i + 3];
		if (nLength < 2 || i + 2 + nLength > nSize) break;
		if (marker == 0xE2 && nLength > 16 && memcmp(p + i + 4, "ICC_PROFILE\0", 12) == 0) {
			int nSequence = p[i + 16];
			int nCount = p[i + 17];
			if (nCount > 0 && nSequence >= 1 && nSequence <= nCount) {
				if (chunks.empty()) chunks.resize(nCount);
				if ((int)chunks.size() == nCount) chunks[nSequence - 1].assign(p + i + 18, p + i + 2 + nLength);
			}
		}
		i += 2 + nLength;
	}
	for (size_t n = 0; n < chunks.size(); n++) {
		if (chunks[n].empty()) return std::vector<unsigned char>(); // incomplete
		profile.insert(profile.end(), chunks[n].begin(), chunks[n].end());
	}
	return profile;
}

// True if the JPEG stream has an Adobe APP14 marker. CMYK JPEGs with this marker (written by Photoshop and most other
// applications) store inverted CMYK values, as handled by other image viewers and browsers.
static bool HasJPEGAdobeMarker(const void* pBuffer, long long nSize) {
	const unsigned char* p = (const unsigned char*)pBuffer;
	if (p == NULL || nSize < 4 || p[0] != 0xFF || p[1] != 0xD8) {
		return false;
	}
	long long i = 2;
	while (i + 4 <= nSize && p[i] == 0xFF) {
		unsigned char marker = p[i + 1];
		if (marker == 0xFF) { i++; continue; } // fill byte
		if (marker == 0xD9 || marker == 0xDA) break; // EOI or start of scan: no more APP markers
		if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) { i += 2; continue; } // markers without length
		int nLength = (p[i + 2] << 8) | p[i + 3];
		if (nLength < 2 || i + 2 + nLength > nSize) break;
		if (marker == 0xEE && nLength >= 7 && memcmp(p + i + 4, "Adobe", 5) == 0) {
			return true;
		}
		i += 2 + nLength;
	}
	return false;
}

// WIC identifiers, defined here to not depend on windowscodecs.lib (WIC is not available on all systems)
static const CLSID JV_CLSID_WICImagingFactory = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
static const GUID JV_GUID_WICPixelFormat32bppCMYK = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x1c } };
static const GUID JV_GUID_WICPixelFormat64bppCMYK = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x1f } };
static const GUID JV_GUID_WICPixelFormat16bppGray = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0b } };
static const GUID JV_GUID_WICPixelFormat48bppRGB = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x15 } };
static const GUID JV_GUID_WICPixelFormat48bppBGR = { 0xe605a384, 0xb468, 0x46ce, { 0xbb, 0x2e, 0x36, 0xf1, 0x80, 0xe6, 0x43, 0x13 } };
static const GUID JV_GUID_WICPixelFormat64bppRGBA = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x16 } };
static const GUID JV_GUID_WICPixelFormat64bppBGRA = { 0x1562ff7c, 0xd352, 0x46f9, { 0x97, 0x9e, 0x42, 0x97, 0x6b, 0x79, 0x22, 0x46 } };
static const GUID JV_GUID_WICPixelFormat64bppPRGBA = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x17 } };
static const GUID JV_GUID_WICPixelFormat64bppPBGRA = { 0x8c518e8e, 0xa4ec, 0x468b, { 0xae, 0x70, 0xc9, 0xa3, 0x5a, 0x9c, 0x55, 0x30 } };

// Reads the pixels of a CMYK frame as 8 bit C, M, Y, K (nWidth * 4 bytes per line). 16 bit CMYK is rounded to 8 bit here,
// in strips of lines: WIC's format converter from 64bppCMYK to 32bppCMYK does not only round, it changes the colors.
static bool ReadCMYK8BitWithWIC(IWICBitmapFrameDecode* pFrame, bool b16Bit, UINT nWidth, UINT nHeight, unsigned char* pCMYK) {
	if (!b16Bit) {
		return SUCCEEDED(pFrame->CopyPixels(NULL, nWidth * 4, nWidth * 4 * nHeight, pCMYK));
	}
	const UINT nStripLines = max(1u, min(nHeight, (UINT)((8u << 20) / (nWidth * 8u))));
	std::vector<uint16> strip((size_t)nWidth * 4 * nStripLines);
	for (UINT y = 0; y < nHeight; y += nStripLines) {
		UINT nLines = min(nStripLines, nHeight - y);
		WICRect rect = { 0, (INT)y, (INT)nWidth, (INT)nLines };
		if (FAILED(pFrame->CopyPixels(&rect, nWidth * 8, nWidth * 8 * nLines, (BYTE*)strip.data()))) {
			return false;
		}
		unsigned char* pTarget = pCMYK + (size_t)y * nWidth * 4;
		for (size_t i = 0, n = (size_t)nWidth * 4 * nLines; i < n; i++) {
			pTarget[i] = (unsigned char)((strip[i] + 128) / 257);
		}
	}
	return true;
}

// Reads a frame of a CMYK image (TIFF) with WIC, as GDI+ only delivers RGB, and converts it with the embedded CMYK profile
// with lcms2: to the wide gamut working space if the embedded color space is kept (bWideGamut is then set to true, see
// ICCProfileTransform::CreateWideGamutTransform()), else to sRGB. With the high precision copy of the pixels
// (ICCProfileTransform::KeepPrecisePixels()), 16 bit CMYK is converted with its 16 bit values, else as 8 bit CMYK.
// Returns NULL if the image is not 8 or 16 bit CMYK without alpha or cannot be read - then GDI+ converts it to sRGB as before.
static CJPEGImage* ReadCMYKImageWithWIC(LPCWSTR sFileName, int nFrameIndex, const std::vector<unsigned char>& profile, bool& isOutOfMemory, bool& bWideGamut) {
	isOutOfMemory = false;
	bWideGamut = false;
	CJPEGImage* pImage = NULL;
	void* transform = NULL;
	unsigned char* pCMYK = NULL;
	unsigned char* pDIB = NULL;
	void* pPixels16 = NULL;
	try {
		CComPtr<IWICImagingFactory> pFactory;
		CComPtr<IWICBitmapDecoder> pDecoder;
		CComPtr<IWICBitmapFrameDecode> pFrame;
		UINT nFrameCount = 0, nWidth = 0, nHeight = 0;
		WICPixelFormatGUID pixelFormat;
		if (FAILED(::CoCreateInstance(JV_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void**)&pFactory)) ||
			FAILED(pFactory->CreateDecoderFromFilename(sFileName, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &pDecoder)) ||
			FAILED(pDecoder->GetFrameCount(&nFrameCount)) || nFrameCount == 0) {
			return NULL;
		}
		nFrameIndex = max(0, min((int)nFrameCount - 1, nFrameIndex));
		if (FAILED(pDecoder->GetFrame(nFrameIndex, &pFrame)) || FAILED(pFrame->GetPixelFormat(&pixelFormat))) {
			return NULL;
		}
		bool b16BitCMYK = false;
		if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat32bppCMYK)) {
			// 8 bit CMYK
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat64bppCMYK)) {
			b16BitCMYK = true;
		} else {
			return NULL; // not CMYK or with alpha channel
		}
		if (FAILED(pFrame->GetSize(&nWidth, &nHeight)) || nWidth == 0 || nHeight == 0 ||
			nWidth > MAX_IMAGE_DIMENSION || nHeight > MAX_IMAGE_DIMENSION) {
			return NULL;
		}
		if ((double)nWidth * nHeight > MAX_IMAGE_PIXELS || (double)nWidth * nHeight * 4 > UINT_MAX) {
			isOutOfMemory = true;
			return NULL;
		}
		transform = ICCProfileTransform::CreateWideGamutTransform(profile.data(), (unsigned int)profile.size(), ICCProfileTransform::FORMAT_CMYK);
		bWideGamut = transform != NULL;
		if (transform == NULL) {
			transform = ICCProfileTransform::CreateCMYKToSRGBTransform(profile.data(), (unsigned int)profile.size(), ICCProfileTransform::FORMAT_CMYK);
		}
		if (transform == NULL) {
			return NULL;
		}
		pDIB = new(std::nothrow) unsigned char[(size_t)Helpers::DoPadding(nWidth * 3, 4) * nHeight];
		bool bRead16Bit = pDIB != NULL && b16BitCMYK && bWideGamut && ICCProfileTransform::KeepPrecisePixels();
		if (bRead16Bit && (double)nWidth * nHeight * 8 > UINT_MAX) {
			bRead16Bit = false; // converted as 8 bit CMYK below
			ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_TOO_LARGE_FOR_16_BIT);
		}
		if (bRead16Bit) {
			// 16 bit CMYK with its 16 bit values to the high precision copy of the pixels, the 8 bit pixels rounded from it.
			// If this fails (e.g. out of memory), it is converted as 8 bit CMYK below.
			unsigned char* pCMYK16 = new(std::nothrow) unsigned char[(size_t)nWidth * 8 * nHeight];
			if (pCMYK16 == NULL) {
				ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_OUT_OF_MEMORY_LOADING);
			}
			if (pCMYK16 != NULL && SUCCEEDED(pFrame->CopyPixels(NULL, nWidth * 8, nWidth * 8 * nHeight, pCMYK16))) {
				pPixels16 = ICCProfileTransform::DoPreciseWideGamutTransform(profile.data(), (unsigned int)profile.size(),
					ICCProfileTransform::FORMAT_CMYK_16, pCMYK16, pDIB, nWidth, nHeight, nWidth * 8);
			}
			delete[] pCMYK16;
		}
		if (pPixels16 == NULL && pDIB != NULL) {
			pCMYK = new(std::nothrow) unsigned char[(size_t)nWidth * 4 * nHeight];
		}
		if (pDIB == NULL || (pPixels16 == NULL && pCMYK == NULL)) {
			isOutOfMemory = true;
		} else if (pPixels16 != NULL || ReadCMYK8BitWithWIC(pFrame, b16BitCMYK, nWidth, nHeight, pCMYK)) {
			// 8 bit CMYK: also the high precision copy of the pixels if wanted (ICCProfileTransform::KeepPrecisePixels())
			if (pPixels16 == NULL && bWideGamut) {
				pPixels16 = ICCProfileTransform::DoPreciseWideGamutTransform(profile.data(), (unsigned int)profile.size(),
					ICCProfileTransform::FORMAT_CMYK, pCMYK, pDIB, nWidth, nHeight, nWidth * 4);
			}
			if (pPixels16 != NULL || ICCProfileTransform::DoTransform(transform, pCMYK, pDIB, nWidth, nHeight, nWidth * 4)) {
				pImage = new CJPEGImage(nWidth, nHeight, pDIB, NULL, 3, 0, IF_TIFF, false, nFrameIndex, nFrameCount, 100);
				pDIB = NULL; // owned by the image
				pImage->SetPrecisePixels(pPixels16, CJPEGImage::WorkingSpacePreciseFormat());
				pPixels16 = NULL; // owned by the image
			}
		}
	} catch (...) {
		delete pImage;
		pImage = NULL;
	}
	ICCProfileTransform::DeleteTransform(transform);
	delete[] pCMYK;
	delete[] pDIB;
	delete[] static_cast<uint8*>(pPixels16);
	return pImage;
}

// PreciseDisplayColors=true: reads a frame of an image (TIFF) with 16 bits per channel (integer RGB, RGBA or gray) with
// WIC, which delivers the 16 bit values (GDI+ only 8 bit): rounded to 8 bit for the image, and kept as 16 bit copy of the
// pixels (CJPEGImage::SetPrecisePixels()), both alpha blended with the background. The pixels stay in their color space.
// Returns NULL if the image has another pixel format or cannot be read - then GDI+ reads it as before.
static CJPEGImage* ReadHighBitDepthImageWithWIC(LPCWSTR sFileName, int nFrameIndex, Helpers::ETransparencyMode eTransparencyMode, bool& isOutOfMemory) {
	isOutOfMemory = false;
	CJPEGImage* pImage = NULL;
	uint8* pRaw = NULL; // the pixels as read
	uint8* pBGRA16 = NULL;
	uint8* pBGRA8 = NULL;
	try {
		CComPtr<IWICImagingFactory> pFactory;
		CComPtr<IWICBitmapDecoder> pDecoder;
		CComPtr<IWICBitmapFrameDecode> pFrame;
		UINT nFrameCount = 0, nWidth = 0, nHeight = 0;
		WICPixelFormatGUID pixelFormat;
		if (FAILED(::CoCreateInstance(JV_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void**)&pFactory)) ||
			FAILED(pFactory->CreateDecoderFromFilename(sFileName, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &pDecoder)) ||
			FAILED(pDecoder->GetFrameCount(&nFrameCount)) || nFrameCount == 0) {
			return NULL;
		}
		nFrameIndex = max(0, min((int)nFrameCount - 1, nFrameIndex));
		if (FAILED(pDecoder->GetFrame(nFrameIndex, &pFrame)) || FAILED(pFrame->GetPixelFormat(&pixelFormat))) {
			return NULL;
		}
		// bytes per pixel as read and channel layout
		int nRawBytes = 0;
		bool bGray = false, bBGR = false, bAlpha = false, bPremultiplied = false;
		if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat16bppGray)) {
			nRawBytes = 2; bGray = true;
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat48bppRGB)) {
			nRawBytes = 6;
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat48bppBGR)) {
			nRawBytes = 6; bBGR = true;
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat64bppRGBA)) {
			nRawBytes = 8; bAlpha = true;
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat64bppBGRA)) {
			nRawBytes = 8; bAlpha = true; bBGR = true;
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat64bppPRGBA)) {
			nRawBytes = 8; bAlpha = true; bPremultiplied = true;
		} else if (IsEqualGUID(pixelFormat, JV_GUID_WICPixelFormat64bppPBGRA)) {
			nRawBytes = 8; bAlpha = true; bPremultiplied = true; bBGR = true;
		} else {
			return NULL; // 8 bit, floating point, CMYK, ...
		}
		if (FAILED(pFrame->GetSize(&nWidth, &nHeight)) || nWidth == 0 || nHeight == 0 ||
			nWidth > MAX_IMAGE_DIMENSION || nHeight > MAX_IMAGE_DIMENSION) {
			return NULL;
		}
		if ((double)nWidth * nHeight > MAX_IMAGE_PIXELS || (double)nWidth * nHeight * nRawBytes > UINT_MAX) {
			if ((double)nWidth * nHeight <= MAX_IMAGE_PIXELS) {
				ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_TOO_LARGE_FOR_16_BIT);
			}
			return NULL; // GDI+ (or WIC in 8 bit) reads it as before
		}
		const size_t nRawStride = (size_t)nWidth * nRawBytes;
		pRaw = new(std::nothrow) uint8[nRawStride * nHeight];
		pBGRA16 = new(std::nothrow) uint8[(size_t)nWidth * nHeight * 8];
		pBGRA8 = new(std::nothrow) uint8[(size_t)nWidth * nHeight * 4];
		if (pRaw == NULL || pBGRA16 == NULL || pBGRA8 == NULL) {
			isOutOfMemory = true; // GDI+ reads it with 8 bits
			ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_OUT_OF_MEMORY_LOADING);
		} else if (SUCCEEDED(pFrame->CopyPixels(NULL, (UINT)nRawStride, (UINT)(nRawStride * nHeight), pRaw))) {
			// to 16 bit B, G, R, A with straight alpha
			const uint8* pSource = pRaw;
			uint16* pTarget = (uint16*)pBGRA16;
			const int nW = (int)nWidth;
			CBasicProcessing::ProcessInParallel(nW, (int)nHeight, [=](int nFirstLine, int nEndLine) {
				for (int y = nFirstLine; y < nEndLine; y++) {
					const uint16* s = (const uint16*)(pSource + (size_t)y * nRawStride);
					uint16* d = pTarget + (size_t)y * nW * 4;
					for (int x = 0; x < nW; x++, d += 4) {
						uint32 r, g, b, a = 65535;
						if (bGray) {
							r = g = b = s[0];
							s += 1;
						} else {
							r = s[bBGR ? 2 : 0];
							g = s[1];
							b = s[bBGR ? 0 : 2];
							if (bAlpha) {
								a = s[3];
								s += 4;
							} else {
								s += 3;
							}
						}
						if (bPremultiplied && a != 65535) {
							if (a == 0) {
								r = g = b = 0;
							} else {
								r = min(65535u, (r * 65535u + a / 2) / a);
								g = min(65535u, (g * 65535u + a / 2) / a);
								b = min(65535u, (b * 65535u + a / 2) / a);
							}
						}
						d[0] = (uint16)b; d[1] = (uint16)g; d[2] = (uint16)r; d[3] = (uint16)a;
					}
				}
			});
			CBasicProcessing::ConvertBGRA16To8Bit(nW, (int)nHeight, pBGRA16, pBGRA8);
			if (bAlpha) {
				Helpers::BlendAlpha((uint32*)pBGRA8, nW, (int)nHeight, eTransparencyMode);
			}
			pImage = new CJPEGImage(nW, (int)nHeight, pBGRA8, NULL, 4, 0, IF_TIFF, false, nFrameIndex, nFrameCount, 100);
			pBGRA8 = NULL; // owned by the image
			pImage->SetSourceBitDepth(16); // only formats with 16 bits per channel are read here
			pImage->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nW, (int)nHeight, eTransparencyMode));
			pBGRA16 = NULL; // deleted by BlendAlphaToBGR48()
		}
	} catch (...) {
		delete pImage;
		pImage = NULL;
	}
	delete[] pRaw;
	delete[] pBGRA16;
	delete[] pBGRA8;
	return pImage;
}

static CJPEGImage* ConvertGDIPlusBitmapToJPEGImage(Gdiplus::Bitmap* pBitmap, int nFrameIndex, void* pEXIFData, 
	__int64 nJPEGHash, bool &isOutOfMemory, bool &isAnimatedGIF, Helpers::ETransparencyMode nTransparencyMode) {

	isOutOfMemory = false;
	isAnimatedGIF = false;
	if (pBitmap == NULL) {
		return NULL;
	}
	Gdiplus::Status lastStatus = pBitmap->GetLastStatus();
	if (lastStatus != Gdiplus::Ok) {
		isOutOfMemory = lastStatus == Gdiplus::OutOfMemory;
		return NULL;
	}

	if (pBitmap->GetWidth() > MAX_IMAGE_DIMENSION || pBitmap->GetHeight() > MAX_IMAGE_DIMENSION)
	{
		return NULL;
	}
	if ((double)pBitmap->GetWidth() * pBitmap->GetHeight() > MAX_IMAGE_PIXELS)
	{
		isOutOfMemory = true;
		return NULL;
	}

	EImageFormat eImageFormat = GetBitmapFormat(pBitmap);

	// Keep the embedded RGB profile with the image if GDI+ did not apply it (see UseGDIPlusICM())
	if (ICCProfileTransform::KeepEmbeddedColorSpace()) {
		std::vector<unsigned char> profile = GetGDIPlusICCProfile(pBitmap);
		if (!profile.empty()) {
			ICCProfileTransform::CaptureProfile(profile.data(), (unsigned int)profile.size());
		}
	}

	// Handle multiframe images.
	// Note that only the first frame dimension is looked at, it is unclear if GDI+ anyway supports image formats with more dimensions
	UINT nDimensions = pBitmap->GetFrameDimensionsCount();
	GUID* pDimensionIDs = new GUID[nDimensions];
	pBitmap->GetFrameDimensionsList(pDimensionIDs, nDimensions);
	int nFrameCount = (nDimensions == 0) ? 1 : pBitmap->GetFrameCount(&pDimensionIDs[0]);
	nFrameIndex = max(0, min(nFrameCount - 1, nFrameIndex));
	int nFrameTimeMs = 100;
	if (nFrameCount > 1) {
		isAnimatedGIF = eImageFormat == IF_GIF;
		int nTagFrameDelaySize = pBitmap->GetPropertyItemSize(PropertyTagFrameDelay);
		if (nTagFrameDelaySize > 0) {
			PropertyItem* pPropertyItem = (PropertyItem*)new char[nTagFrameDelaySize];
			if (pBitmap->GetPropertyItem(PropertyTagFrameDelay, nTagFrameDelaySize, pPropertyItem) == Gdiplus::Ok) {
				nFrameTimeMs = ((long*)pPropertyItem->value)[nFrameIndex] * 10;
			}
			delete[] pPropertyItem;
		}
		GUID pageGuid = (eImageFormat == IF_TIFF) ? FrameDimensionPage : FrameDimensionTime;
		pBitmap->SelectActiveFrame(&pageGuid, nFrameIndex);
	}
	delete[] pDimensionIDs;

	// If there is an alpha channel in the original file we must blit the image onto a background color offscreen
	// bitmap first to achieve proper rendering.
	CJPEGImage* pJPEGImage = NULL;
	Gdiplus::PixelFormat pixelFormat = pBitmap->GetPixelFormat();
	bool bHasAlphaChannel = (pixelFormat & (PixelFormatAlpha | PixelFormatPAlpha));
	Gdiplus::Bitmap* pBmTarget = NULL;
	Gdiplus::Graphics* pBmGraphics = NULL;

	Gdiplus::Rect bmRect(0, 0, pBitmap->GetWidth(), pBitmap->GetHeight());
	Gdiplus::BitmapData bmData;
	lastStatus = pBitmap->LockBits(&bmRect, Gdiplus::ImageLockModeRead, PixelFormat32bppRGB, &bmData);
	if (lastStatus == Gdiplus::Ok) {
		assert(bmData.PixelFormat == PixelFormat32bppRGB);
		void* pDIB = CBasicProcessing::ConvertGdiplus32bppRGB(bmRect.Width, bmRect.Height, bmData.Stride, bmData.Scan0, !bHasAlphaChannel);
		if (bHasAlphaChannel == true)
			Helpers::BlendAlpha((uint32*)pDIB, bmRect.Width, bmRect.Height, nTransparencyMode);
		if (pDIB != NULL) {
			pJPEGImage = new CJPEGImage(bmRect.Width, bmRect.Height, pDIB, pEXIFData, 4, nJPEGHash, eImageFormat,
				eImageFormat == IF_GIF && nFrameCount > 1, nFrameIndex, nFrameCount, nFrameTimeMs);
			// images with 16 bits per channel (e.g. TIFFs) are read with 8 bits by GDI+
			Gdiplus::PixelFormat eSourceFormat = pBitmap->GetPixelFormat();
			if (eSourceFormat == PixelFormat48bppRGB || eSourceFormat == PixelFormat64bppARGB || eSourceFormat == PixelFormat64bppPARGB ||
				eSourceFormat == PixelFormat16bppGrayScale) {
				pJPEGImage->SetSourceBitDepth(16);
				if (ICCProfileTransform::KeepPrecisePixels()) {
					ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_GDIPLUS_8_BIT);
				}
			}
		}
		pBitmap->UnlockBits(&bmData);
	} else if (lastStatus == Gdiplus::ValueOverflow || lastStatus == Gdiplus::OutOfMemory) {
		isOutOfMemory = true;
	}

	if (pBmGraphics != NULL && pBmTarget != NULL) {
		delete pBmGraphics;
		delete pBmTarget;
	}

	pBitmap->GetLastStatus(); // reset status

	return pJPEGImage;
}

/////////////////////////////////////////////////////////////////////////////////////////////
// Public
/////////////////////////////////////////////////////////////////////////////////////////////

CImageLoadThread::CImageLoadThread(void) : CWorkThread(true) {
	m_pLastBitmap = NULL;
	m_bLastBitmapColorManaged = false;
}

CImageLoadThread::~CImageLoadThread(void) {
	DeleteCachedGDIBitmap();
	DeleteCachedWebpDecoder();
	DeleteCachedPngDecoder();
	DeleteCachedJxlDecoder();
	DeleteCachedAvifDecoder();
	DeleteCachedZip();
}

int CImageLoadThread::AsyncLoad(LPCTSTR strFileName, int nFrameIndex, const CProcessParams & processParams, HWND targetWnd, HANDLE eventFinished,
	bool bReadAhead) {
	CRequest* pRequest = new CRequest(strFileName, nFrameIndex, targetWnd, processParams, eventFinished, bReadAhead);

	ProcessAsync(pRequest);

	return pRequest->RequestHandle;
}

CImageData CImageLoadThread::GetLoadedImage(int nHandle) {
	Helpers::CAutoCriticalSection criticalSection(m_csList);
	CJPEGImage* imageFound = NULL;
	bool bFailedMemory = false;
	bool bFailedException = false;
	bool bReadAheadSkipped = false;
	std::list<CRequestBase*>::iterator iter;
	for (iter = m_requestList.begin( ); iter != m_requestList.end( ); iter++ ) {
		CRequest* pRequest = (CRequest*)(*iter);
		if (pRequest->Processed && pRequest->Deleted == false && pRequest->RequestHandle == nHandle) {
			imageFound = pRequest->Image;
			bFailedMemory = pRequest->OutOfMemory;
			bFailedException = pRequest->ExceptionError;
			bReadAheadSkipped = pRequest->ReadAheadSkipped;
			// only mark as deleted
			pRequest->Deleted = true;
			break;
		}
	}
	return CImageData(imageFound, bFailedMemory, bFailedException, bReadAheadSkipped);
}

std::vector<int> CImageLoadThread::CancelPendingLoads(const std::vector<int>& handles) {
	std::vector<int> cancelled;
	Helpers::CAutoCriticalSection criticalSection(m_csList);
	for (std::list<CRequestBase*>::iterator iter = m_requestList.begin(); iter != m_requestList.end(); ) {
		CRequestBase* pBase = *iter;
		// the request picked by the worker thread (running) is never touched, nor are the ones already processed
		if (pBase->Type == 0 && pBase != m_pCurrent && !pBase->Processed && !pBase->Deleted) {
			int nHandle = ((CRequest*)pBase)->RequestHandle;
			if (std::find(handles.begin(), handles.end(), nHandle) != handles.end()) {
				cancelled.push_back(nHandle);
				delete pBase;
				iter = m_requestList.erase(iter);
				continue;
			}
		}
		++iter;
	}
	return cancelled;
}

int CImageLoadThread::AbortRunningLoad(const std::vector<int>& handles) {
	Helpers::CAutoCriticalSection criticalSection(m_csList);
	if (m_pCurrent != NULL && m_pCurrent->Type == 0 && !m_pCurrent->Processed && !m_pCurrent->Deleted) {
		int nHandle = ((CRequest*)m_pCurrent)->RequestHandle;
		if (std::find(handles.begin(), handles.end(), nHandle) != handles.end()) {
			m_pCurrent->AbortRequested = true;
			return nHandle;
		}
	}
	return -1;
}

void CImageLoadThread::ReleaseFile(LPCTSTR strFileName) {
	CReleaseFileRequest* pRequest = new CReleaseFileRequest(strFileName);
	ProcessAndWait(pRequest);
}

/////////////////////////////////////////////////////////////////////////////////////////////
// Protected
/////////////////////////////////////////////////////////////////////////////////////////////

// Called on the processing thread
void CImageLoadThread::ProcessRequest(CRequestBase& request) {
	if (request.Type == CReleaseFileRequest::ReleaseFileRequest) {
		CReleaseFileRequest& rq = (CReleaseFileRequest&)request;
		if (rq.FileName == m_sLastFileName) {
			DeleteCachedGDIBitmap();
		}
		if (rq.FileName == m_sLastWebpFileName) {
			DeleteCachedWebpDecoder();
		}
		if (rq.FileName == m_sLastPngFileName) {
			DeleteCachedPngDecoder();
		}
		if (rq.FileName == m_sLastJxlFileName) {
			DeleteCachedJxlDecoder();
		}
		if (rq.FileName == m_sLastAvifFileName) {
			DeleteCachedAvifDecoder();
		}
		return;
	}

	CRequest& rq = (CRequest&)request;

	// Pre-caching stops while memory is short; the image is loaded anyway when the user goes to it
	if (rq.ReadAhead && !Helpers::StillEnoughFree()) {
		rq.ReadAheadSkipped = true;
		return;
	}

	double dStartTime = Helpers::GetExactTickCount(); 
	ICCProfileTransform::ResetCapturedProfile(); // set by the decoders if the embedded profile is kept with the image
	// Get image format and read the image
	switch (GetImageFormat(rq.FileName)) {
		case IF_JPEG :
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadJPEGRequest(&rq);
			break;
		case IF_WindowsBMP :
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadBMPRequest(&rq);
			break;
		case IF_TGA :
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadTGARequest(&rq);
			break;
		case IF_WEBP:
			DeleteCachedGDIBitmap();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadWEBPRequest(&rq);
			break;
		case IF_PNG:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadPNGRequest(&rq);
			break;
		case IF_JXL:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadJXLRequest(&rq);
			break;
		case IF_AVIF:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedZip();
			ProcessReadAVIFRequest(&rq);
			break;
		case IF_HEIF:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadHEIFRequest(&rq);
			break;
		case IF_PSD:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadPSDRequest(&rq);
			break;
		case IF_CameraRAW:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			ProcessReadRAWRequest(&rq);
			break;
		case IF_QOI:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadQOIRequest(&rq);
			break;
		case IF_WIC:
			DeleteCachedGDIBitmap();
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			DeleteCachedZip();
			ProcessReadWICRequest(&rq);
			break;
		case IF_ZIP:
			// ProcessReadZipRequest decides internally which cached decoders to drop.
			// This is neccessary since only *it* knows which type of file inside the ZIP it actually is going to display next.
			ProcessReadZipRequest(&rq);
			break;
		default:
			// try with GDI+
			DeleteCachedWebpDecoder();
			DeleteCachedPngDecoder();
			DeleteCachedJxlDecoder();
			DeleteCachedAvifDecoder();
			ProcessReadGDIPlusRequest(&rq);
			break;
	}
	// The owner does not need the image any more (read ahead out of range): skip rotation and resampling,
	// which take the most time after decoding, and free the memory right away
	if (rq.Image != NULL && rq.AbortRequested) {
		delete rq.Image;
		rq.Image = NULL;
		rq.ReadAheadSkipped = true; // no image and no error: the provider just forgets the request
		return;
	}

	// then process the image if read was successful
	if (rq.Image != NULL) {
		// Attach the embedded profile if the pixels were kept in its color space (see ICCProfileTransform::KeepEmbeddedColorSpace())
		ICCProfilePtr profile = ICCProfileTransform::GetCapturedProfile();
		ICCProfileTransform::CColorSource colorSource = ICCProfileTransform::GetColorSource();
		if (rq.Image->IsAnimation()) {
			// decoders of animations read the profile only when decoding the first frame
			if (profile != NULL) {
				m_animationProfile = profile;
				m_animationColorSource = colorSource;
				m_sAnimationProfileFile = rq.FileName;
			} else if (rq.FileName == m_sAnimationProfileFile) {
				profile = m_animationProfile;
				colorSource = m_animationColorSource;
			}
		}
		rq.Image->SetColorSource(colorSource);
		// The pixels stay as they are: for profiles with other tone curves than the sRGB curve, the image gets lookup tables
		// built from the profile's curves for resampling in linear light (see CJPEGImage::SetICCProfile())
		rq.Image->SetICCProfile(profile);
		// PreciseDisplayColors=true: profiles that cannot be decoded with tone curves are converted to a working space now
		rq.Image->CreateWorkingSpacePixelsIfNeeded();
		// Causes of reduced color accuracy noted by the decoders and by CreateWorkingSpacePixelsIfNeeded() (shown as red
		// warning with PreciseDisplayColors=true), and GDI+ color management, which converted the image to 8 bit sRGB
		unsigned int nAccuracyLoss = ICCProfileTransform::GetAccuracyLoss();
		if (colorSource.Source == ICCProfileTransform::COLOR_SOURCE_GDIPLUS) {
			nAccuracyLoss |= ICCProfileTransform::ACCURACY_LOSS_GDIPLUS_COLOR_MANAGEMENT;
		}
		rq.Image->AddAccuracyLoss(nAccuracyLoss);
		ICCProfileTransform::ResetCapturedProfile();
		rq.Image->SetLoadTickCount(Helpers::GetExactTickCount() - dStartTime); 
		if (!ProcessImageAfterLoad(&rq)) {
			delete rq.Image;
			rq.Image = NULL;
			rq.OutOfMemory = true;
		}
	}
}

// Called on the processing thread
void CImageLoadThread::AfterFinishProcess(CRequestBase& request) {
	if (request.Type == CReleaseFileRequest::ReleaseFileRequest) {
		return;
	}

	CRequest& rq = (CRequest&)request;
	if (rq.TargetWnd != NULL) {
		// post message to window that request has been processed
		::PostMessage(rq.TargetWnd, WM_IMAGE_LOAD_COMPLETED, 0, rq.RequestHandle);
	}
}

/////////////////////////////////////////////////////////////////////////////////////////////
// Private
/////////////////////////////////////////////////////////////////////////////////////////////

static void LimitOffsets(CPoint& offsets, CSize clippingSize, const CSize & imageSize) {
	int nMaxOffsetX = (imageSize.cx - clippingSize.cx)/2;
	nMaxOffsetX = max(0, nMaxOffsetX);
	int nMaxOffsetY = (imageSize.cy - clippingSize.cy)/2;
	nMaxOffsetY = max(0, nMaxOffsetY);
	offsets.x = max(-nMaxOffsetX, min(+nMaxOffsetX, offsets.x));
	offsets.y = max(-nMaxOffsetY, min(+nMaxOffsetY, offsets.y));
}

void CImageLoadThread::DeleteCachedGDIBitmap() {
	if (m_pLastBitmap != NULL) {
		delete m_pLastBitmap;
	}
	m_pLastBitmap = NULL;
	m_sLastFileName.Empty();
	m_bLastBitmapColorManaged = false;
}

void CImageLoadThread::DeleteCachedWebpDecoder() {
	WebpReaderWriter::DeleteCache();
	m_sLastWebpFileName.Empty();
}

void CImageLoadThread::DeleteCachedPngDecoder() {
	PngReader::DeleteCache();
	m_sLastPngFileName.Empty();
}

void CImageLoadThread::DeleteCachedJxlDecoder() {
	JxlReader::DeleteCache();
	m_sLastJxlFileName.Empty();
}

void CImageLoadThread::DeleteCachedAvifDecoder() {
	// prevent crashing when libavif/dav1d fail or missing
	UINT nPrevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS);
	try {
		AvifReader::DeleteCache();
	} catch (...) {}
	SetErrorMode(nPrevErrorMode);
	m_sLastAvifFileName.Empty();
}

void CImageLoadThread::ProcessReadJPEGRequest(CRequest * request) {
	HANDLE hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (hFile == INVALID_HANDLE_VALUE) {
		return;
	}

	HGLOBAL hFileBuffer = NULL;
	void* pBuffer = NULL;
	try {
		// Don't read too huge files
		long long nFileSize = Helpers::GetFileSize(hFile);
		if (nFileSize > MAX_JPEG_FILE_SIZE) {
			request->OutOfMemory = true;
			::CloseHandle(hFile);
			return;
		}
		hFileBuffer  = ::GlobalAlloc(GMEM_MOVEABLE, nFileSize);
		pBuffer = (hFileBuffer == NULL) ? NULL : ::GlobalLock(hFileBuffer);
		if (pBuffer == NULL) {
			if (hFileBuffer) ::GlobalFree(hFileBuffer);
			request->OutOfMemory = true;
			::CloseHandle(hFile);
			return;
		}
		unsigned int nNumBytesRead = 0;
		if (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD) &nNumBytesRead, NULL) && nNumBytesRead == nFileSize) {
			// With ImageColorProfile=true, an embedded RGB profile is handled by JPEGView itself, so the fast TurboJPEG
			// decoder can be used: either the profile is kept with the image and applied when painting (display color
			// management), or the decoded pixels are converted to sRGB with lcms2 by TurboJpeg::ReadImage(). Gray profiles are handled as
			// RGB profiles (see ICCProfileTransform::CreateTransform()). CMYK images are converted with their profile by lcms2 too.
			// Only images with other profiles, or if lcms2 is not available, are read with GDI+ color management.
			bool bKeepColorSpace = ICCProfileTransform::KeepEmbeddedColorSpace();
			bool bProfileHandled = true;
			void* pTransformCMYK = NULL; // embedded CMYK profile to the wide gamut working space or to sRGB, see below
			bool bCMYKWideGamut = false;
			std::vector<unsigned char> profileCMYK; // for the high precision copy of the pixels (ICCProfileTransform::KeepPrecisePixels())
			ICCProfileTransform::PixelFormat eFormatCMYK = ICCProfileTransform::FORMAT_CMYK;
			CString sCMYKProfileName; // for the About dialog (ICCProfileTransform::SetColorSource())
			if (CSettingsProvider::This().UseImageColorProfiles()) {
				std::vector<unsigned char> iccProfile = GetJPEGICCProfile(pBuffer, nFileSize);
				unsigned int nProfileSize = (unsigned int)iccProfile.size();
				if (iccProfile.empty()) {
					// no profile: sRGB
				} else if (!ICCProfileTransform::IsRGBProfile(iccProfile.data(), nProfileSize)) {
					// CMYK images are read with TurboJPEG and converted with lcms2 (relative colorimetric with black point
					// compensation, as CMYK PSDs and TIFFs): with display color management to a wide gamut RGB working space that is
					// kept with the image, as converting them to sRGB would clip colors outside of sRGB, else to sRGB.
					if (ICCProfileTransform::IsCMYKProfile(iccProfile.data(), nProfileSize)) {
						ICCProfileTransform::PixelFormat eFormat = HasJPEGAdobeMarker(pBuffer, nFileSize) ?
							ICCProfileTransform::FORMAT_CMYK_INVERTED : ICCProfileTransform::FORMAT_CMYK;
						if (bKeepColorSpace) {
							pTransformCMYK = ICCProfileTransform::CreateWideGamutTransform(iccProfile.data(), nProfileSize, eFormat);
							bCMYKWideGamut = pTransformCMYK != NULL;
							if (bCMYKWideGamut) {
								sCMYKProfileName = ICCProfileTransform::GetProfileName(iccProfile.data(), nProfileSize);
							}
							if (bCMYKWideGamut && ICCProfileTransform::KeepPrecisePixels()) {
								profileCMYK = iccProfile;
								eFormatCMYK = eFormat;
							}
						}
						if (pTransformCMYK == NULL) {
							pTransformCMYK = ICCProfileTransform::CreateCMYKToSRGBTransform(iccProfile.data(), nProfileSize, eFormat);
						}
					}
					bProfileHandled = pTransformCMYK != NULL; // else: Lab profile, unusable CMYK profile, or lcms2 not available
				} else if (bKeepColorSpace) {
					ICCProfileTransform::CaptureProfile(iccProfile.data(), nProfileSize);
				} else {
					// TurboJpeg::ReadImage() converts the pixels to sRGB itself, the transform is only created here to check
					// that lcms2 can use the profile, else GDI+ color management is used
					void* pTransformToSRGB = ICCProfileTransform::CreateTransform(iccProfile.data(), nProfileSize, ICCProfileTransform::FORMAT_BGR);
					bProfileHandled = pTransformToSRGB != NULL;
					ICCProfileTransform::DeleteTransform(pTransformToSRGB);
				}
			}
			// GDI+ is only used for its color management of profiles JPEGView cannot handle itself
			bool bUseGDIPlusICM = CSettingsProvider::This().UseImageColorProfiles() && !bProfileHandled;
			bool bUseGDIPlus = bUseGDIPlusICM;
			if (bUseGDIPlus) {
				IStream* pStream = NULL;
				if (::CreateStreamOnHGlobal(hFileBuffer, FALSE, &pStream) == S_OK) {
					Gdiplus::Bitmap* pBitmap = Gdiplus::Bitmap::FromStream(pStream, bUseGDIPlusICM);
					if (bUseGDIPlusICM) {
						ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_GDIPLUS);
					}
					bool isOutOfMemory, isAnimatedGIF;
					request->Image = ConvertGDIPlusBitmapToJPEGImage(pBitmap, 0, Helpers::FindEXIFBlock(pBuffer, nFileSize),
						Helpers::CalculateJPEGFileHash(pBuffer, nFileSize), isOutOfMemory, isAnimatedGIF, request->ProcessParams.TransparencyMode);
					request->OutOfMemory = request->Image == NULL && isOutOfMemory;
					if (request->Image != NULL) {
						request->Image->SetJPEGComment(Helpers::GetJPEGComment(pBuffer, nFileSize));
					}
					pStream->Release();
					delete pBitmap;
				} else {
					request->OutOfMemory = true;
				}
			}
			if (pTransformCMYK != NULL) {
				int nWidth, nHeight;
				TJSAMP eChromoSubSampling;
				bool bOutOfMemory;
				void* pPixels16 = NULL;
				void* pPixelData = TurboJpeg::ReadImageCMYK(nWidth, nHeight, eChromoSubSampling, bOutOfMemory, pBuffer, nFileSize, pTransformCMYK,
					profileCMYK.empty() ? NULL : profileCMYK.data(), (unsigned int)profileCMYK.size(), eFormatCMYK, &pPixels16);
				if (pPixelData != NULL) {
					request->Image = new CJPEGImage(nWidth, nHeight, pPixelData,
						Helpers::FindEXIFBlock(pBuffer, nFileSize), 3,
						Helpers::CalculateJPEGFileHash(pBuffer, nFileSize), IF_JPEG, false, 0, 1, 0);
					request->Image->SetJPEGComment(Helpers::GetJPEGComment(pBuffer, nFileSize));
					request->Image->SetJPEGChromoSampling(eChromoSubSampling);
					if (bCMYKWideGamut) {
						ICCProfileTransform::CaptureWideGamutProfile();
						ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_CMYK, sCMYKProfileName);
					}
					request->Image->SetPrecisePixels(pPixels16, CJPEGImage::WorkingSpacePreciseFormat());
				} else if (bOutOfMemory) {
					request->OutOfMemory = true;
				} else {
					// failed, GDI+ converts the CMYK image to sRGB as before (see ProcessReadGDIPlusRequest())
					ProcessReadGDIPlusRequest(request);
				}
			} else if (!bUseGDIPlus || request->OutOfMemory) {
				int nWidth, nHeight, nBPP;
				TJSAMP eChromoSubSampling;
				bool bOutOfMemory;
				// int nTicks = ::GetTickCount();

				void* pPixelData = TurboJpeg::ReadImage(nWidth, nHeight, nBPP, eChromoSubSampling, bOutOfMemory, pBuffer, nFileSize);
				
				/*
				TCHAR buffer[20];
				_stprintf_s(buffer, 20, _T("%d"), ::GetTickCount() - nTicks);
				::MessageBox(NULL, CString(_T("Elapsed ticks: ")) + buffer, _T("Time"), MB_OK);
				*/

				// Color and b/w JPEG is supported
				if (pPixelData != NULL && (nBPP == 3 || nBPP == 1)) {
					request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, 
						Helpers::FindEXIFBlock(pBuffer, nFileSize), nBPP, 
						Helpers::CalculateJPEGFileHash(pBuffer, nFileSize), IF_JPEG, false, 0, 1, 0);
					request->Image->SetJPEGComment(Helpers::GetJPEGComment(pBuffer, nFileSize));
					request->Image->SetJPEGChromoSampling(eChromoSubSampling);
				} else if (bOutOfMemory) {
					request->OutOfMemory = true;
				} else {
					// failed, try GDI+
					delete[] pPixelData;
					ProcessReadGDIPlusRequest(request);
				}
			}
			ICCProfileTransform::DeleteTransform(pTransformCMYK);
		}
	} catch (...) {
		delete request->Image;
		request->Image = NULL;
		request->ExceptionError = true;
	}
	::CloseHandle(hFile);
	if (pBuffer) ::GlobalUnlock(hFileBuffer);
	if (hFileBuffer) ::GlobalFree(hFileBuffer);
}


void CImageLoadThread::ProcessReadBMPRequest(CRequest * request) {
	bool bOutOfMemory;
	request->Image = CReaderBMP::ReadBmpImage(request->FileName, bOutOfMemory);
	if (bOutOfMemory) {
		request->OutOfMemory = true;
	} else if (request->Image == NULL) {
		// probably one of the bitmap formats that can not be read directly, try with GDI+
		ProcessReadGDIPlusRequest(request);
	}
}

void CImageLoadThread::ProcessReadTGARequest(CRequest * request) {
	bool bOutOfMemory;
	request->Image = CReaderTGA::ReadTgaImage(request->FileName, request->ProcessParams.TransparencyMode, bOutOfMemory);
	if (bOutOfMemory) {
		request->OutOfMemory = true;
	}
}

void CImageLoadThread::ProcessReadWEBPRequest(CRequest * request) {
	bool bUseCachedDecoder = false;
	const wchar_t* sFileName;
	sFileName = (const wchar_t*)request->FileName;
	if (sFileName != m_sLastWebpFileName) {
		DeleteCachedWebpDecoder();
	}
	else {
		bUseCachedDecoder = true;
	}

	HANDLE hFile;
	if (!bUseCachedDecoder) {
		hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		if (hFile == INVALID_HANDLE_VALUE) {
			return;
		}
	}
	char* pBuffer = NULL;
	try {
		long long nFileSize = 0;
		unsigned int nNumBytesRead = 0;
		if (!bUseCachedDecoder) {
			// Don't read too huge files
			nFileSize = Helpers::GetFileSize(hFile);
			if (nFileSize > MAX_WEBP_FILE_SIZE) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}

			pBuffer = new(std::nothrow) char[nFileSize];
			if (pBuffer == NULL) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}
		}
		if (bUseCachedDecoder || (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == nFileSize)) {
			int nWidth, nHeight;
			bool bHasAnimation = bUseCachedDecoder;
			int nFrameCount = 1;
			int nFrameTimeMs = 0;
			int nBPP;
			void* pEXIFData = NULL;
			uint8* pPixelData = (uint8*)WebpReaderWriter::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize);
			if (pPixelData && nBPP == 4) {
				// Multiply alpha value into each AABBGGRR pixel
				Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);

				if (bHasAnimation) {
					m_sLastWebpFileName = sFileName;
				}
				request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, nBPP, 0, IF_WEBP, bHasAnimation, request->FrameIndex, nFrameCount, nFrameTimeMs);
				free(pEXIFData);
			}
			else {
				delete[] pPixelData;
				DeleteCachedWebpDecoder();
			}
		}
	} catch (...) {
		delete request->Image;
		request->Image = NULL;
	}
	if (!bUseCachedDecoder) {
		::CloseHandle(hFile);
		delete[] pBuffer;
	}
}

void CImageLoadThread::ProcessReadPNGRequest(CRequest* request) {
	bool bUseCachedDecoder = false;
	const wchar_t* sFileName;
	sFileName = (const wchar_t*)request->FileName;
	if (sFileName != m_sLastPngFileName) {
		DeleteCachedPngDecoder();
	}
	else {
		bUseCachedDecoder = true;
	}

	HANDLE hFile;
	if (!bUseCachedDecoder) {
		hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		if (hFile == INVALID_HANDLE_VALUE) {
			return;
		}
	}
	HGLOBAL hFileBuffer = NULL;
	void* pBuffer = NULL;
	try {
		long long nFileSize;
		unsigned int nNumBytesRead = 0;
		if (!bUseCachedDecoder) {
			// Don't read too huge files
			nFileSize = Helpers::GetFileSize(hFile);
			if (nFileSize > MAX_PNG_FILE_SIZE) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}
			hFileBuffer = ::GlobalAlloc(GMEM_MOVEABLE, nFileSize);
			pBuffer = (hFileBuffer == NULL) ? NULL : ::GlobalLock(hFileBuffer);
			if (pBuffer == NULL) {
				if (hFileBuffer) ::GlobalFree(hFileBuffer);
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}
		} else {
			nFileSize = 0; // to avoid compiler warnings, not used
		}
		if (bUseCachedDecoder || (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == nFileSize)) {
			int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
			bool bHasAnimation;
			uint8* pPixelData = NULL;
			void* pEXIFData = NULL;
			void* pBGRA16 = NULL; // 16 bit pixels (PreciseDisplayColors=true, see Helpers::BlendAlphaToBGR48())
			int nBitDepth = 8; // bits per channel in the file

			// libpng reads the embedded profile (iCCP) and lcms2 applies it (see PngReader), so GDI+ is only needed for
			// color management if lcms2 is not available
			bool bUseGDIPlus = CSettingsProvider::This().UseImageColorProfiles() && !ICCProfileTransform::IsAvailable();
			if (bUseCachedDecoder || !bUseGDIPlus || PngReader::MustUseLibpng(pBuffer, nFileSize))
				pPixelData = (uint8*)PngReader::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize, &pBGRA16, &nBitDepth);

			if (pPixelData != NULL) {
				if (bHasAnimation)
					m_sLastPngFileName = sFileName;
				// Multiply alpha value into each AABBGGRR pixel
				Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
				request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, 4, 0, IF_PNG, bHasAnimation, request->FrameIndex, nFrameCount, nFrameTimeMs);
				request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
				request->Image->SetSourceBitDepth(nBitDepth);
			} else {
				DeleteCachedPngDecoder();
				
				IStream* pStream = NULL;
				if (::CreateStreamOnHGlobal(hFileBuffer, FALSE, &pStream) == S_OK) {
					Gdiplus::Bitmap* pBitmap = Gdiplus::Bitmap::FromStream(pStream, UseGDIPlusICM());
					bool isOutOfMemory, isAnimatedGIF;
					pEXIFData = PngReader::GetEXIFBlock(pBuffer, nFileSize);
					request->Image = ConvertGDIPlusBitmapToJPEGImage(pBitmap, 0, pEXIFData, 0, isOutOfMemory, isAnimatedGIF, request->ProcessParams.TransparencyMode);
					request->OutOfMemory = request->Image == NULL && isOutOfMemory;
					pStream->Release();
					delete pBitmap;
				} else {
					request->OutOfMemory = true;
				}
			}
			free(pEXIFData);
		}
	}
	catch (...) {
		delete request->Image;
		request->Image = NULL;
		request->ExceptionError = true;
	}
	if (!bUseCachedDecoder) {
		::CloseHandle(hFile);
		if (pBuffer) ::GlobalUnlock(hFileBuffer);
		if (hFileBuffer) ::GlobalFree(hFileBuffer);
	}
}

void CImageLoadThread::ProcessReadJXLRequest(CRequest* request) {
	bool bUseCachedDecoder = false;
	const wchar_t* sFileName;
	sFileName = (const wchar_t*)request->FileName;


	if (sFileName != m_sLastJxlFileName) {
		DeleteCachedJxlDecoder();
	} else {
		bUseCachedDecoder = true;
	}
	
	HANDLE hFile;
	if (!bUseCachedDecoder) {
		hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		if (hFile == INVALID_HANDLE_VALUE) {
			return;
		}
	}
	char* pBuffer = NULL;
	UINT nPrevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS);
	try {
		long long nFileSize = 0;
		unsigned int nNumBytesRead = 0;
		if (!bUseCachedDecoder) {
			// Don't read too huge files
			nFileSize = Helpers::GetFileSize(hFile);
			if (nFileSize > MAX_JXL_FILE_SIZE) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}

			pBuffer = new(std::nothrow) char[nFileSize];
			if (pBuffer == NULL) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}
		}
		if (bUseCachedDecoder || (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == nFileSize)) {
			int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
			bool bHasAnimation;
			void* pEXIFData = NULL;
			void* pBGRA16 = NULL; // 16 bit pixels (PreciseDisplayColors=true, see Helpers::BlendAlphaToBGR48())
			int nBitDepth = 8; // bits per channel in the file
			uint8* pPixelData = (uint8*)JxlReader::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
			if (pPixelData != NULL) {
				if (bHasAnimation) {
					m_sLastJxlFileName = sFileName;
					}
				// Multiply alpha value into each AABBGGRR pixel
				Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
				request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, 4, 0, IF_JXL, bHasAnimation, request->FrameIndex, nFrameCount, nFrameTimeMs);
				request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
				request->Image->SetSourceBitDepth(nBitDepth);
				free(pEXIFData);
			} else {
				DeleteCachedJxlDecoder();
			}
		}
	}
	catch (...) {
		delete request->Image;
		request->Image = NULL;
		request->ExceptionError = true;
	}
	SetErrorMode(nPrevErrorMode);
	if (!bUseCachedDecoder) {
		::CloseHandle(hFile);
		// pBuffer is held as a shared resource within JxlReader's static cache.data. 
		// Calling delete[] here would result in a dangling pointer reference when the next frame
		// of an animated JXL is requested, or a double-free error during free(cache.data)
		// inside DeleteCachedJxlDecoder(). 
		// Memory deallocation is centralized within DeleteCachedJxlDecoder().
		// delete[] pBuffer;
	}
}

void CImageLoadThread::ProcessReadAVIFRequest(CRequest* request) {
	bool bSuccess = false;
	bool bUseCachedDecoder = false;
	const wchar_t* sFileName;
	sFileName = (const wchar_t*)request->FileName;
	if (sFileName != m_sLastAvifFileName) {
		DeleteCachedAvifDecoder();
	} else {
		bUseCachedDecoder = true;
	}

	HANDLE hFile;
	if (!bUseCachedDecoder) {
		hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		if (hFile == INVALID_HANDLE_VALUE) {
			return;
		}
	}
	char* pBuffer = NULL;
	UINT nPrevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS);
	try {
		long long nFileSize = 0;
		unsigned int nNumBytesRead = 0;
		if (!bUseCachedDecoder) {
			// Don't read too huge files
			nFileSize = Helpers::GetFileSize(hFile);
			if (nFileSize > MAX_HEIF_FILE_SIZE) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}

			pBuffer = new(std::nothrow) char[nFileSize];
			if (pBuffer == NULL) {
				request->OutOfMemory = true;
				::CloseHandle(hFile);
				return;
			}
		}
		if (bUseCachedDecoder || (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == nFileSize)) {
			int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
			bool bHasAnimation;
			void* pEXIFData = NULL;
			void* pBGRA16 = NULL; // 16 bit pixels (PreciseDisplayColors=true, see Helpers::BlendAlphaToBGR48())
			int nBitDepth = 8; // bits per channel in the file
			uint8* pPixelData = (uint8*)AvifReader::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, request->FrameIndex, 
				nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
			if (pPixelData != NULL) {
				if (bHasAnimation)
					m_sLastAvifFileName = sFileName;
				// Multiply alpha value into each AABBGGRR pixel
				Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
				request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, 4, 0, IF_AVIF, bHasAnimation, request->FrameIndex, nFrameCount, nFrameTimeMs);
				request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
				request->Image->SetSourceBitDepth(nBitDepth);
				free(pEXIFData);
				bSuccess = true;
			} else {
				DeleteCachedAvifDecoder();
			}
		}
	}
	catch (...) {
		delete request->Image;
		request->Image = NULL;
		request->ExceptionError = true;
	}
	SetErrorMode(nPrevErrorMode);
	if (!bUseCachedDecoder) {
		::CloseHandle(hFile);
		delete[] pBuffer;
	}
	if (!bSuccess)
		return ProcessReadHEIFRequest(request);
}

void CImageLoadThread::ProcessReadHEIFRequest(CRequest* request) {
	HANDLE hFile;
	hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (hFile == INVALID_HANDLE_VALUE) {
		return;
	}
	char* pBuffer = NULL;
	UINT nPrevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS);
	try {
		unsigned int nNumBytesRead = 0;
		// Don't read too huge files
		long long nFileSize = Helpers::GetFileSize(hFile);
		if (nFileSize > MAX_HEIF_FILE_SIZE) {
			request->OutOfMemory = true;
			::CloseHandle(hFile);
			return;
		}

		pBuffer = new(std::nothrow) char[nFileSize];
		if (pBuffer == NULL) {
			request->OutOfMemory = true;
			::CloseHandle(hFile);
			return;
		}
		if (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == nFileSize) {
			int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
			nFrameCount = 1;
			nFrameTimeMs = 0;
			void* pEXIFData = NULL;
			void* pBGRA16 = NULL; // 16 bit pixels (PreciseDisplayColors=true, see Helpers::BlendAlphaToBGR48())
			int nBitDepth = 8; // bits per channel in the file
			uint8* pPixelData = (uint8*)HeifReader::ReadImage(nWidth, nHeight, nBPP, nFrameCount, pEXIFData, request->OutOfMemory, request->FrameIndex, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
			if (pPixelData != NULL) {
				// Multiply alpha value into each AABBGGRR pixel
				Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
				request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, nBPP, 0, IF_HEIF, false, request->FrameIndex, nFrameCount, nFrameTimeMs);
				request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
				request->Image->SetSourceBitDepth(nBitDepth);
				free(pEXIFData);
			}
		}
	} catch(heif::Error he) {
		// invalid image
		delete request->Image;
		request->Image = NULL;
	} catch (...) {
		delete request->Image;
		request->Image = NULL;
		request->ExceptionError = true;
	}
	SetErrorMode(nPrevErrorMode);
	::CloseHandle(hFile);
	delete[] pBuffer;
}

void CImageLoadThread::ProcessReadPSDRequest(CRequest* request) {
	request->Image = PsdReader::ReadImage(request->FileName, request->ProcessParams.TransparencyMode, request->OutOfMemory);
	if (request->Image == NULL && !request->OutOfMemory) {
		request->Image = PsdReader::ReadThumb(request->FileName, request->OutOfMemory);
	}
}


void CImageLoadThread::ProcessReadQOIRequest(CRequest* request) {
	HANDLE hFile;
	hFile = ::CreateFile(request->FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (hFile == INVALID_HANDLE_VALUE) {
		return;
	}
	char* pBuffer = NULL;
	try {
		unsigned int nNumBytesRead = 0;
		// Don't read too huge files
		long long nFileSize = Helpers::GetFileSize(hFile);
		if (nFileSize > MAX_PNG_FILE_SIZE) {
			request->OutOfMemory = true;
			::CloseHandle(hFile);
			return;
		}

		pBuffer = new(std::nothrow) char[nFileSize];
		if (pBuffer == NULL) {
			request->OutOfMemory = true;
			::CloseHandle(hFile);
			return;
		}
		if (::ReadFile(hFile, pBuffer, nFileSize, (LPDWORD)&nNumBytesRead, NULL) && nNumBytesRead == nFileSize) {
			int nWidth, nHeight, nBPP;
			void* pPixelData = QoiReaderWriter::ReadImage(nWidth, nHeight, nBPP, request->OutOfMemory, pBuffer, nFileSize);
			if (pPixelData != NULL) {
				if (nBPP == 4) {
					// Multiply alpha value into each AABBGGRR pixel
					Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
				}
				request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, NULL, nBPP, 0, IF_QOI, false, 0, 1, 0);
			}
		}
	} catch (...) {
		delete request->Image;
		request->Image = NULL;
		request->ExceptionError = true;
	}
	::CloseHandle(hFile);
	delete[] pBuffer;
}

void CImageLoadThread::ProcessReadRAWRequest(CRequest * request) {
	bool bOutOfMemory = false;
	try {
		int fullsize = CSettingsProvider::This().DisplayFullSizeRAW();

		// Try with libraw
		UINT nPrevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS);
		try {
			if (fullsize == 2 || fullsize == 3) {
				request->Image = RawReader::ReadImage(request->FileName, bOutOfMemory, fullsize == 2);
			}
			if (request->Image == NULL && fullsize == 2) {
				request->Image = CReaderRAW::ReadRawImage(request->FileName, bOutOfMemory);
			}
			if (request->Image == NULL) {
				request->Image = RawReader::ReadImage(request->FileName, bOutOfMemory, fullsize == 0 || fullsize == 3);
			}
		} catch (...) {
			// libraw.dll not found or VC++ Runtime not installed
		}
		SetErrorMode(nPrevErrorMode);

		// Try with dcraw_mod
		if (request->Image == NULL && fullsize != 1 && fullsize != 2) {
			request->Image = CReaderRAW::ReadRawImage(request->FileName, bOutOfMemory);
		}
	} catch (...) {
		delete request->Image;
		request->Image = NULL;
	}
	if (bOutOfMemory) {
		request->OutOfMemory = true;
	}
}

void CImageLoadThread::ProcessReadGDIPlusRequest(CRequest * request) {
	const wchar_t* sFileName;
	sFileName = (const wchar_t*)request->FileName;

	Gdiplus::Bitmap* pBitmap = NULL;
	if (sFileName == m_sLastFileName) {
		pBitmap = m_pLastBitmap;
		if (m_bLastBitmapColorManaged) {
			ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_GDIPLUS); // as for the first frame, see below
		}
	} else {
		DeleteCachedGDIBitmap();
		m_pLastBitmap = pBitmap = new Gdiplus::Bitmap(sFileName, UseGDIPlusICM());
		if (CSettingsProvider::This().UseImageColorProfiles()) {
			// CMYK TIFFs are read with WIC and converted with their profile by lcms2, as CMYK JPEGs and PSDs: to a wide gamut
			// RGB working space that is kept with the image (display color management), else to sRGB.
			std::vector<unsigned char> profile = GetGDIPlusICCProfile(pBitmap);
			bool bRGBProfile = profile.empty() || ICCProfileTransform::IsRGBProfile(profile.data(), (unsigned int)profile.size());
			if (!bRGBProfile && GetBitmapFormat(pBitmap) == IF_TIFF && ICCProfileTransform::IsCMYKProfile(profile.data(), (unsigned int)profile.size())) {
				bool isOutOfMemory = false, bWideGamut = false;
				CJPEGImage* pImage = ReadCMYKImageWithWIC(sFileName, request->FrameIndex, profile, isOutOfMemory, bWideGamut);
				if (pImage != NULL) {
					DeleteCachedGDIBitmap(); // the cached bitmap must not be used for the next frame
					request->Image = pImage;
					if (bWideGamut) {
						ICCProfileTransform::CaptureWideGamutProfile();
						ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_CMYK, ICCProfileTransform::GetProfileName(profile.data(), (unsigned int)profile.size()));
					}
					return;
				}
			}
			// PreciseDisplayColors=true: TIFFs with 16 bits per channel are read with WIC to keep the 16 bit values, if their
			// pixels stay in their color space (no profile, or an RGB profile that is kept with the image)
			if (bRGBProfile && GetBitmapFormat(pBitmap) == IF_TIFF && ICCProfileTransform::KeepPrecisePixels()) {
				bool bKept = profile.empty() || ICCProfileTransform::CaptureProfile(profile.data(), (unsigned int)profile.size());
				bool isOutOfMemory = false;
				CJPEGImage* pImage = bKept ? ReadHighBitDepthImageWithWIC(sFileName, request->FrameIndex, request->ProcessParams.TransparencyMode, isOutOfMemory) : NULL;
				if (pImage != NULL) {
					DeleteCachedGDIBitmap(); // the cached bitmap must not be used for the next frame
					request->Image = pImage;
					return;
				}
			}
			if (!bRGBProfile && !UseGDIPlusICM()) {
				// The embedded profile is kept with the image, but only RGB profiles can be applied when painting.
				// Let GDI+ convert images with other profiles to sRGB as before (gray profiles are handled as RGB profiles).
				delete pBitmap;
				m_pLastBitmap = pBitmap = new Gdiplus::Bitmap(sFileName, TRUE);
				m_bLastBitmapColorManaged = true;
				ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_GDIPLUS);
			}
		}
		m_sLastFileName = sFileName;
	}
	bool isOutOfMemory, isAnimatedGIF;
	request->Image = ConvertGDIPlusBitmapToJPEGImage(pBitmap, request->FrameIndex, NULL, 0, isOutOfMemory, isAnimatedGIF, request->ProcessParams.TransparencyMode);
	request->OutOfMemory = request->Image == NULL && isOutOfMemory;
	if (request->OutOfMemory && GetBitmapFormat(pBitmap) == IF_TIFF) {
		DeleteCachedGDIBitmap();
		return ProcessReadWICRequest(request);
	}
	if (!isAnimatedGIF) {
		DeleteCachedGDIBitmap();
	}
}

static unsigned char* alloc(size_t sizeInBytes) {
	return new(std::nothrow) unsigned char[sizeInBytes];
}

static void dealloc(unsigned char* buffer) {
	delete[] buffer;
}

typedef unsigned char* Allocator(size_t sizeInBytes);
typedef void Deallocator(unsigned char* buffer);

__declspec(dllimport) unsigned char* __stdcall LoadImageWithWIC(LPCWSTR fileName, Allocator* allocator, Deallocator* deallocator,
	unsigned int* width, unsigned int* height, unsigned char** profile, unsigned int* profileSize, unsigned int* exifColorSpace);

// Bits per channel of the first frame of an image file as WIC decodes it, 8 if not known (see CJPEGImage::SetSourceBitDepth())
static int GetWICBitsPerChannel(LPCWSTR sFileName) {
	try {
		CComPtr<IWICImagingFactory> pFactory;
		CComPtr<IWICBitmapDecoder> pDecoder;
		CComPtr<IWICBitmapFrameDecode> pFrame;
		CComPtr<IWICComponentInfo> pInfo;
		CComPtr<IWICPixelFormatInfo> pFormatInfo;
		WICPixelFormatGUID pixelFormat;
		UINT nBits = 0, nChannels = 0;
		if (SUCCEEDED(::CoCreateInstance(JV_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void**)&pFactory)) &&
			SUCCEEDED(pFactory->CreateDecoderFromFilename(sFileName, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &pDecoder)) &&
			SUCCEEDED(pDecoder->GetFrame(0, &pFrame)) && SUCCEEDED(pFrame->GetPixelFormat(&pixelFormat)) &&
			SUCCEEDED(pFactory->CreateComponentInfo(pixelFormat, &pInfo)) &&
			SUCCEEDED(pInfo->QueryInterface(__uuidof(IWICPixelFormatInfo), (void**)&pFormatInfo)) &&
			SUCCEEDED(pFormatInfo->GetBitsPerPixel(&nBits)) && SUCCEEDED(pFormatInfo->GetChannelCount(&nChannels)) && nChannels > 0) {
			return (int)(nBits / nChannels);
		}
	} catch (...) {
	}
	return 8;
}

void CImageLoadThread::ProcessReadWICRequest(CRequest* request) {
	const wchar_t* sFileName;
	sFileName = (const wchar_t*)request->FileName;

	unsigned char* pProfile = NULL;
	try {
		uint32 nWidth, nHeight;
		unsigned int nProfileSize = 0, nExifColorSpace = 0;
		unsigned char* pDIB = LoadImageWithWIC(sFileName, &alloc, &dealloc, &nWidth, &nHeight, &pProfile, &nProfileSize, &nExifColorSpace);
		if (pDIB != NULL) {
			// WIC does not color manage the pixels: apply the embedded profile, or Adobe RGB marked in the EXIF data
			// (converted to sRGB, or the profile is kept with the image, then no transform is returned)
			void* transform = NULL;
			if (pProfile != NULL) {
				transform = ICCProfileTransform::CreateTransform(pProfile, nProfileSize, ICCProfileTransform::FORMAT_BGRA);
			} else if (nExifColorSpace == 2) {
				ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_EXIF_ADOBE_RGB);
				ICCProfilePtr adobeRGB = ICCProfileTransform::GetAdobeRGBProfile();
				if (adobeRGB != NULL) {
					transform = ICCProfileTransform::CreateTransform(adobeRGB->data(), (unsigned int)adobeRGB->size(), ICCProfileTransform::FORMAT_BGRA);
				}
			}
			ICCProfileTransform::DoTransform(transform, pDIB, pDIB, nWidth, nHeight, nWidth * 4);
			ICCProfileTransform::DeleteTransform(transform);
			request->Image = new CJPEGImage(nWidth, nHeight, pDIB, NULL, 4, 0, IF_WIC, false, 0, 1, 0);
			request->Image->SetSourceBitDepth(GetWICBitsPerChannel(sFileName));
			if (request->Image->GetSourceBitDepth() > 8 && ICCProfileTransform::KeepPrecisePixels()) {
				ICCProfileTransform::AddAccuracyLoss(ICCProfileTransform::ACCURACY_LOSS_WIC_8_BIT);
			}
		}
	} catch (...) {
		// fatal error in WIC
	}
	delete[] pProfile;
}

bool CImageLoadThread::ProcessImageAfterLoad(CRequest * request) {
	// set process parameters depending on filename
	request->Image->SetFileDependentProcessParams(request->FileName, &(request->ProcessParams));

	// First do rotation, this maybe modifies the width and height
	if (!request->Image->VerifyRotation(CRotationParams(request->ProcessParams.RotationParams, request->ProcessParams.RotationParams.Rotation + request->ProcessParams.UserRotation))) {
		return false;
	}

	// Do nothing (except rotation) if processing after load turned off
	if (GetProcessingFlag(request->ProcessParams.ProcFlags, PFLAG_NoProcessingAfterLoad)) {
		return true;
	}

	int nWidth = request->Image->OrigWidth();
	int nHeight = request->Image->OrigHeight();

	double dZoom = request->ProcessParams.Zoom;
	CSize newSize;
	if (dZoom < 0.0) {
		newSize = Helpers::GetImageRect(nWidth, nHeight, 
			request->ProcessParams.TargetWidth, request->ProcessParams.TargetHeight, request->ProcessParams.AutoZoomMode, dZoom);
	} else {
		newSize = CSize((int)(nWidth*dZoom + 0.5), (int)(nHeight*dZoom + 0.5));
	}

	newSize.cx = max(1, min(65535, newSize.cx));
	newSize.cy = max(1, min(65535, newSize.cy)); // max size must not be bigger than this after zoom

	// clip to target rectangle
	CSize clippedSize(min(request->ProcessParams.TargetWidth, newSize.cx), 
		min(request->ProcessParams.TargetHeight, newSize.cy));

	LimitOffsets(request->ProcessParams.Offsets, CSize(request->ProcessParams.TargetWidth, request->ProcessParams.TargetHeight), newSize);

	// this will process the image and cache the processed DIB in the CJPEGImage instance
	CPoint offsetInImage = request->Image->ConvertOffset(newSize, clippedSize, request->ProcessParams.Offsets);
	return NULL != request->Image->GetDIB(newSize, clippedSize, offsetInImage,
		request->ProcessParams.ImageProcParams, request->ProcessParams.ProcFlags);
}


// #################################################

ZipEntry::ZipEntry(const char* a_pchName, unsigned int a_index, unsigned long long a_size) :
	name(a_pchName),
	index(a_index),
	size(a_size)
{
}

ZipEntry::ZipEntry(bit7z::tstring a_name, unsigned int a_index, unsigned long long a_size) :
	name(a_name.c_str()),
	index(a_index),
	size(a_size)
{
}

//default frame interval in ms for images in CB* archives: 1hr
#define DEF_MANGA_FRAME_TIME_MS 360000
#define EXTRA_MANGA_PARAMS IF_ZIP, bMultipleFiles, request->FrameIndex, m_nZipCount, DEF_MANGA_FRAME_TIME_MS

static BOOL StringEndsWithIgnoreCase(CString& str, CString& end)
{
	int lenFind = end.GetLength();
	int len = str.GetLength();
	if (len < lenFind) return false;
	CString find = str.Right(lenFind);
	return find.CompareNoCase(end) == 0;
}

// 7za.dll of 7-Zip Extra (7z format only, without the RAR code of 7z.dll, whose unRAR license is not compatible with the
// GPL) is loaded once per load thread and kept, instead of loading and unloading it for every image of an archive.
// The archive itself must still be reopened for each extraction. Throws BitException if the dll can not be loaded.
static Bit7zLibrary& GetBit7zLibrary() {
	thread_local std::unique_ptr<Bit7zLibrary> pLib;
	if (!pLib) {
		pLib.reset(new Bit7zLibrary{ "7za.dll" });
	}
	return *pLib;
}

void CImageLoadThread::ProcessReadZipRequest(CRequest* request) {
	bool bSuccess = false;
	bool bIsSameArchive = false;
	bool bMultipleFiles = false;
	const wchar_t* sFileName;
	int nArchiveItemIndex = request->FrameIndex;	// For archives, we treat request->FrameIndex as the index of the file in the archive to display
	int nFrameIndexFixed = 0;
	sFileName = (const wchar_t*)request->FileName;

/*
Note on "request->FrameIndex":
	- These readers take FrameIndex as an argument and are able to return specific frames without stepping through them one by one:
		AvifReader::ReadImage()
		HeifReader::ReadImage() 
	  In ZIP-Mode, we feed them "nFrameIndexFixed = 0" so no animations will be available within archives.
	
	- These readers deliver consecutive frames of animation when calling them repeatedly for the same image:
		PngReader::ReadImage()
		WebpReaderWriter::ReadImage()
		JxlReader::ReadImage() 
	
	- These readers take it as an argument but do nothing with it and internally just hand it over to CJPEGImage():
		CReaderBMP::ReadBmpImage()
		RawReader::ReadImage()
*/


	if (sFileName == m_sLastZipFileName) {
		if (m_nZipCount <= 0)
			return; //abort as no valid image entries in archive; all marked as non-image

		bIsSameArchive = true;
		if (nArchiveItemIndex >= m_nZipCount)
			nArchiveItemIndex = m_nZipCount - 1;
		if (nArchiveItemIndex < 0)
			nArchiveItemIndex = 0;
		request->FrameIndex = nArchiveItemIndex;
		bMultipleFiles = m_nZipCount > 1;

	}
	else {
		// New ZIP. Delete all cached decoders.
		DeleteCachedGDIBitmap();
		DeleteCachedWebpDecoder();
		DeleteCachedPngDecoder();
		DeleteCachedJxlDecoder();
		DeleteCachedAvifDecoder();
		DeleteCachedZip();

	}

	bool use7z = true;
	if ((StringEndsWithIgnoreCase(CString(sFileName), CString(".cbz"))) || (StringEndsWithIgnoreCase(CString(sFileName), CString(".zip")))) {
		 use7z = false;
	}

	int bufFilenameLen = request->FileName.GetLength() + 1;
	char* bufFilename = new char[bufFilenameLen];
	wcstombs(bufFilename, request->FileName.GetString(), bufFilenameLen);
	struct zip_t* zip = NULL;
	BitArchiveReader* zip7 = NULL;

	if (!bIsSameArchive) {
		if (use7z) {
			try {
				Bit7zLibrary& lib = GetBit7zLibrary();
				zip7 = new BitArchiveReader(lib, bufFilename, BitFormat::SevenZip);

				for (const auto& item : *zip7) {
					if (!item.isDir()) {
						zipEntries.push_back(ZipEntry(item.name(), item.index(), item.size()));
					}
				}
				delete zip7;
				zip7 = NULL; //somehow later extract will fail unless reopened, so delete here, reopen later
				m_nZipCount = zipEntries.size();
			}
			catch (...) { // BitException, but bit7z also throws the standard exceptions
				delete zip7;
				zip7 = NULL;
				delete[] bufFilename;
				return;
			}
		}
		else {
			zip = zip_open(bufFilename, 0, 'r');
			int n = zip_entries_total(zip);
			for (int i = 0; i < n; ++i) {
				zip_entry_openbyindex(zip, i);
				if (!zip_entry_isdir(zip)) {
					zipEntries.push_back(ZipEntry(zip_entry_name(zip), i, zip_entry_size(zip)));
				}
				zip_entry_close(zip);
			}
			m_nZipCount = zipEntries.size(); //adjust count to valid one only
		}
		
		
		// No entries: empty archive, only folders, or not readable (then zip_open() returns NULL). The loop below needs at
		// least one entry; it used to throw std::out_of_range outside of its try block, which ended the program, also
		// when such an archive was only read ahead because it is next to the image shown.
		if (m_nZipCount <= 0) {
			if (zip) {
				zip_close(zip);
				zip = NULL;
			} else if (zip7) {
				delete zip7;
				zip7 = NULL;
			}
			delete[] bufFilename;
			return;
		}
		
		if (m_nZipCount > 1) {
			bMultipleFiles = true;
			m_sLastZipFileName = sFileName;
		}
		
		if (nArchiveItemIndex >= m_nZipCount)
			nArchiveItemIndex = m_nZipCount - 1;

		if (nArchiveItemIndex < 0)
			nArchiveItemIndex = 0;
	}

	bool bZipBufferHandedOver = false;
	bool bEntryOutOfMemory = false; // an entry was skipped because it is too big or its buffer could not be allocated
	char* pBuffer = NULL;
	do {
		try {
			ZipEntry z = zipEntries.at(nArchiveItemIndex);
			CString& name = z.name;
			uint64_t nFileSize = z.size;

			// The size is taken from the archive's directory, which a damaged or crafted archive can fill with any value.
			// Entries bigger than the size limit of single image files are not read, like such files outside of archives,
			// and an entry whose buffer can not be allocated is skipped (it was read to and from a NULL pointer).
			if (nFileSize <= MAX_ARCHIVE_ENTRY_SIZE) {
				pBuffer = new(std::nothrow) char[(size_t)nFileSize];
			}
			if (pBuffer == NULL) {
				bEntryOutOfMemory = true;
			}
			else if (use7z) {
				try {
					//const tstring name = ConvertLPCWSTRToString(entryName); //not needed, as can access by index
					//somehow, has to reopen, else extract fails!
					Bit7zLibrary& lib = GetBit7zLibrary();
					zip7 = new BitArchiveReader(lib, bufFilename, BitFormat::SevenZip);
					zip7->extractTo((byte_t*)pBuffer, nFileSize, z.index);
					delete zip7;
					zip7 = NULL;
				}
				catch (...) { // BitException, but bit7z also throws the standard exceptions
					delete zip7;
					zip7 = NULL;
					delete[] pBuffer;
					delete[] bufFilename;
					return;
				}
			}
			else {
				if (!zip) {
					zip = zip_open(bufFilename, 0, 'r');
				}
				
				zip_entry_openbyindex(zip, z.index);
				{
					zip_entry_noallocread(zip, (void*)pBuffer, nFileSize);
				}
				zip_entry_close(zip);
				zip_close(zip);
				zip = NULL;
			}

			unsigned char header[16] = { 0 };
			if (pBuffer != NULL) {
				memcpy(header, pBuffer, (size_t)std::min<uint64_t>(16, nFileSize));
			}

			switch (pBuffer == NULL ? IF_Unknown : GetImageFormatInMemory(header, z.name)) {
				case IF_JXL:
					{
						int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
						bool bHasAnimation = false;
						void* pEXIFData = NULL;
						void* pBGRA16 = NULL;
						int nBitDepth = 8; // bits per channel in the file
						uint8* pPixelData = (uint8*)JxlReader::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
						if (pPixelData != NULL) {
							if (bHasAnimation) {
								bZipBufferHandedOver = true; // Decoder caches buffer. Don't free.
								m_sLastJxlFileName = sFileName;
							}

							// Multiply alpha value into each AABBGGRR pixel
							Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
							request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, 4, 0, IF_JXL, EXTRA_MANGA_PARAMS);
							request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
							request->Image->SetSourceBitDepth(nBitDepth);
							free(pEXIFData);
							if (request->Image) bSuccess = true;
						}
					}
					break;
				case IF_JPEG :
					{
						int nWidth, nHeight, nBPP;
						TJSAMP eChromoSubSampling;
						bool bOutOfMemory;

						void* pPixelData = TurboJpeg::ReadImage(nWidth, nHeight, nBPP, eChromoSubSampling, bOutOfMemory, pBuffer, nFileSize);

						// Color and b/w JPEG is supported
						if (pPixelData != NULL && (nBPP == 3 || nBPP == 1)) {
							request->Image = new CJPEGImage(nWidth, nHeight, pPixelData,
								Helpers::FindEXIFBlock(pBuffer, nFileSize), nBPP,
								Helpers::CalculateJPEGFileHash(pBuffer, nFileSize), IF_JPEG, EXTRA_MANGA_PARAMS);
							request->Image->SetJPEGComment(Helpers::GetJPEGComment(pBuffer, nFileSize));
							request->Image->SetJPEGChromoSampling(eChromoSubSampling);
							if (request->Image) bSuccess = true;
						}
						else if (bOutOfMemory) {
							request->OutOfMemory = true;
						}
					}
					break;
				case IF_PNG:
					{
						if (nFileSize > MAX_PNG_FILE_SIZE) {
							request->OutOfMemory = true;
							delete[] pBuffer;
							delete[] bufFilename;
							return;
						}
						int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
						bool bHasAnimation;
						void* pEXIFData = NULL;
						void* pBGRA16 = NULL;
						int nBitDepth = 8; // bits per channel in the file
						uint8* pPixelData = (uint8*)PngReader::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
						if (pPixelData != NULL) {
							if (bHasAnimation) {
								bZipBufferHandedOver = true; // Decoder caches buffer. Don't free.
								m_sLastPngFileName = sFileName;
							}
							// Multiply alpha value into each AABBGGRR pixel
							Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
							request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, 4, 0, IF_PNG, EXTRA_MANGA_PARAMS);
							request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
							request->Image->SetSourceBitDepth(nBitDepth);
							free(pEXIFData);
							if (request->Image) bSuccess = true;
						}
					}
					break;
				case IF_WEBP:
					{
						int nWidth, nHeight;
						bool bHasAnimation;
						int nFrameCount = 1;
						int nFrameTimeMs = 0;
						int nBPP;
						void* pEXIFData = NULL;
						uint8* pPixelData = (uint8*)WebpReaderWriter::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize);
						if (pPixelData && nBPP == 4) {
							if (bHasAnimation) {
								bZipBufferHandedOver = true; // Decoder caches buffer. Don't free.
								m_sLastWebpFileName = sFileName;
							}
							// Multiply alpha value into each AABBGGRR pixel
							Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
							request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, nBPP, 0, IF_WEBP, EXTRA_MANGA_PARAMS);
							free(pEXIFData);
							if (request->Image) bSuccess = true;
						}
						else {
							delete[] pPixelData;
						}
					}
					break;
				case IF_QOI:
					{
						int nWidth, nHeight, nBPP;
						void* pPixelData = QoiReaderWriter::ReadImage(nWidth, nHeight, nBPP, request->OutOfMemory, pBuffer, nFileSize);
						if (pPixelData != NULL) {
							if (nBPP == 4) {
								// Multiply alpha value into each AABBGGRR pixel
								Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
							}
							request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, NULL, nBPP, 0, IF_QOI, EXTRA_MANGA_PARAMS);
							if (request->Image) bSuccess = true;
						}
					}
					break;
				case IF_WindowsBMP :
					{
						bool bOutOfMemory;
						request->Image = CReaderBMP::ReadBmpImage(pBuffer, nFileSize, bOutOfMemory, EXTRA_MANGA_PARAMS);
						if (request->Image) bSuccess = true;
						if (bOutOfMemory) {
							request->OutOfMemory = true;
						}
					}
					break;
				case IF_CameraRAW:
					{
						int fullsize = CSettingsProvider::This().DisplayFullSizeRAW();
						// Try with libraw
						UINT nPrevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS);
						try {
							bool bOutOfMemory = false;
							if (fullsize == 2 || fullsize == 3) {
								request->Image = RawReader::ReadImage(pBuffer, nFileSize, bOutOfMemory, fullsize == 2, EXTRA_MANGA_PARAMS);
							}
							//Skip CReaderRAW as it does Not support reading from memory
							//if (request->Image == NULL && fullsize == 2) {
							//	request->Image = CReaderRAW::ReadRawImage(request->FileName, bOutOfMemory);
							//}
							if (request->Image == NULL) {
								request->Image = RawReader::ReadImage(pBuffer, nFileSize, bOutOfMemory, fullsize == 0 || fullsize == 3, EXTRA_MANGA_PARAMS);
							}
							if (request->Image) bSuccess = true;
							if (bOutOfMemory) {
								request->OutOfMemory = true;
							}
						}
						catch (...) {
							// libraw.dll not found or VC++ Runtime not installed
						}
						SetErrorMode(nPrevErrorMode);
					}
					break;
				case IF_AVIF:
					{
						int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
						bool bHasAnimation;
						void* pEXIFData = NULL;
						void* pBGRA16 = NULL;
						int nBitDepth = 8; // bits per channel in the file
						uint8* pPixelData = (uint8*)AvifReader::ReadImage(nWidth, nHeight, nBPP, bHasAnimation, nFrameIndexFixed, nFrameCount, nFrameTimeMs, pEXIFData, request->OutOfMemory, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
						if (pPixelData != NULL) {
							if (bHasAnimation) {
								bZipBufferHandedOver = true; // Decoder caches buffer. Don't free.
								m_sLastAvifFileName = sFileName;
							}
							// Multiply alpha value into each AABBGGRR pixel
							Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);
							request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, 4, 0, IF_AVIF, EXTRA_MANGA_PARAMS);
							request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
							request->Image->SetSourceBitDepth(nBitDepth);
							free(pEXIFData);
							if (request->Image) bSuccess = true;
						} else {
							DeleteCachedAvifDecoder();
						}
					}
					break;
				case IF_HEIF:
					{
						try
						{
							int nWidth, nHeight, nBPP, nFrameCount, nFrameTimeMs;
							nFrameCount = 1;
							nFrameTimeMs = 0;
							void* pEXIFData = NULL;
							void* pBGRA16 = NULL;
							int nBitDepth = 8; // bits per channel in the file
							uint8* pPixelData = (uint8*)HeifReader::ReadImage(nWidth, nHeight, nBPP, nFrameCount, pEXIFData, request->OutOfMemory, nFrameIndexFixed, pBuffer, nFileSize, &pBGRA16, &nBitDepth);
							if (pPixelData != NULL) {
								// Multiply alpha value into each AABBGGRR pixel
								Helpers::BlendAlpha((uint32*)pPixelData, nWidth, nHeight, request->ProcessParams.TransparencyMode);

								request->Image = new CJPEGImage(nWidth, nHeight, pPixelData, pEXIFData, nBPP, 0, IF_HEIF, EXTRA_MANGA_PARAMS);
								request->Image->SetPrecisePixels(Helpers::BlendAlphaToBGR48(pBGRA16, nWidth, nHeight, request->ProcessParams.TransparencyMode));
								request->Image->SetSourceBitDepth(nBitDepth);
								free(pEXIFData);
								if (request->Image) {
									bSuccess = true;
								} else {
								}
							} else {
							}
						}
						catch (heif::Error he) {
							// invalid image
							delete request->Image;
							request->Image = NULL;
						}
					}
					break;
				default:
					//unable to do as API reads from file and not buffer
					break;
			}
		}
		catch (...) {
			delete request->Image;
			request->Image = NULL;
			request->ExceptionError = true;
		}

		if (zip != NULL) {
			zip_close(zip);
			zip = NULL; // the next entry opens the archive again if zip is NULL
		}


		if (!bZipBufferHandedOver) {
			if (pBuffer) {
				delete[] pBuffer;
			}
		}
		pBuffer = NULL; // for the next entry; a handed over buffer belongs to the decoder now

		if (!bSuccess) {
			//erase non-image entry
			if (nArchiveItemIndex >= (int)zipEntries.size()) {
				break;
			}
			zipEntries.erase(zipEntries.begin() + nArchiveItemIndex);
			if ((--m_nZipCount <= 0) || (nArchiveItemIndex >= m_nZipCount)) {
				break; //abort
			}
			//continue: try next file in archive
		}
	} while (!bSuccess);
	if (!bSuccess && bEntryOutOfMemory) {
		request->OutOfMemory = true;
	}

	delete[] bufFilename;
}

void CImageLoadThread::DeleteCachedZip()
{
	m_sLastZipFileName.Empty();
	m_nZipCount = 0;
	zipEntries.clear();
}
