
#include "stdafx.h"
#include "TJPEGWrapper.h"
#include "libjpeg-turbo\include\turbojpeg.h"
#include "MaxImageDef.h"
#include "ICCProfileTransform.h"
#include "ImageProcessingTypes.h"
#include "Helpers.h"
#include "EXIFReader.h"
#include "SettingsProvider.h"

// True if the EXIF data of the JPEG marks it as Adobe RGB, see CEXIFReader::IsAdobeRGB()
static bool IsMarkedAsAdobeRGB(const void* buffer, int sizebytes) {
	unsigned char* pEXIF = (unsigned char*)Helpers::FindEXIFBlock((void*)buffer, sizebytes);
	if (pEXIF == NULL) {
		return false;
	}
	// FindEXIFBlock() checked that the segment is inside the buffer
	CEXIFReader exif(pEXIF, pEXIF[2] * 256 + pEXIF[3] + 2, IF_JPEG);
	return exif.IsAdobeRGB();
}

void * TurboJpeg::ReadImage(int &width,
					   int &height,
					   int &nchannels,
					   TJSAMP &chromoSubsampling,
					   bool &outOfMemory,
					   const void *buffer,
					   int sizebytes,
					   bool bAdobeRGB)
{
	outOfMemory = false;
	width = height = 0;
	nchannels = 3;
	chromoSubsampling = TJSAMP_420;

	tjhandle hDecoder = tj3Init(TJINIT_DECOMPRESS);
	if (hDecoder == NULL) {
		return NULL;
	}

	unsigned char* pPixelData = NULL;
	int nResult = tj3DecompressHeader(hDecoder, (unsigned char*)buffer, sizebytes);
	if (nResult == 0) {
		width = tj3Get(hDecoder, TJPARAM_JPEGWIDTH);
		height = tj3Get(hDecoder, TJPARAM_JPEGHEIGHT);
		chromoSubsampling = (TJSAMP)tj3Get(hDecoder, TJPARAM_SUBSAMP);
		if (abs((double)width * height) > MAX_IMAGE_PIXELS) {
			outOfMemory = true;
		} else if (width <= MAX_IMAGE_DIMENSION && height <= MAX_IMAGE_DIMENSION && chromoSubsampling != TJSAMP_UNKNOWN) {
			pPixelData = new(std::nothrow) unsigned char[TJPAD(static_cast<std::size_t>(width) * 3) * height];
			if (pPixelData != NULL) {
				nResult = tj3Decompress8(hDecoder, (unsigned char*)buffer, sizebytes, pPixelData, TJPAD(width * 3), TJPF_BGR);
				if (nResult != 0) {
					delete[] pPixelData;
					pPixelData = NULL;
				} else {
					unsigned char *iccBuf = NULL;
					size_t iccSize = 0;
					nResult = tj3GetICCProfile(hDecoder, &iccBuf, &iccSize);
					if (nResult == 0) {
						void* transform = ICCProfileTransform::CreateTransform(iccBuf, iccSize, ICCProfileTransform::FORMAT_BGR);
						if (transform != NULL) {
							ICCProfileTransform::DoTransform(transform, pPixelData, pPixelData, width, height, TJPAD(width * 3));
							ICCProfileTransform::DeleteTransform(transform);
						}
					tj3Free(iccBuf);
					} else if (CSettingsProvider::This().UseImageColorProfiles() && (bAdobeRGB || IsMarkedAsAdobeRGB(buffer, sizebytes))) {
						// No embedded profile, but Adobe RGB: cameras mark it in the EXIF data instead of embedding a profile
						ICCProfileTransform::SetColorSource(ICCProfileTransform::COLOR_SOURCE_EXIF_ADOBE_RGB);
						ICCProfilePtr adobeRGB = ICCProfileTransform::GetAdobeRGBProfile();
						if (adobeRGB != NULL) {
							// converts to sRGB, or keeps the profile with the image (then NULL is returned)
							void* transform = ICCProfileTransform::CreateTransform(adobeRGB->data(), (unsigned int)adobeRGB->size(), ICCProfileTransform::FORMAT_BGR);
							if (transform != NULL) {
								ICCProfileTransform::DoTransform(transform, pPixelData, pPixelData, width, height, TJPAD(width * 3));
								ICCProfileTransform::DeleteTransform(transform);
							}
						}
					}
				}
			} else {
				outOfMemory = true;
			}
		}
	}

	tj3Destroy(hDecoder);

	return pPixelData;
}

void * TurboJpeg::ReadImageCMYK(int &width,
					   int &height,
					   TJSAMP &chromoSubsampling,
					   bool &outOfMemory,
					   const void *buffer,
					   int sizebytes,
					   void *transformCMYKToBGR,
					   const void *profile16,
					   unsigned int profileSize16,
					   int format16,
					   void **ppPixels16)
{
	if (ppPixels16 != NULL) {
		*ppPixels16 = NULL;
	}
	outOfMemory = false;
	width = height = 0;
	chromoSubsampling = TJSAMP_420;

	if (transformCMYKToBGR == NULL) {
		return NULL;
	}
	tjhandle hDecoder = tj3Init(TJINIT_DECOMPRESS);
	if (hDecoder == NULL) {
		return NULL;
	}

	unsigned char* pPixelData = NULL;
	if (tj3DecompressHeader(hDecoder, (unsigned char*)buffer, sizebytes) == 0) {
		int nColorSpace = tj3Get(hDecoder, TJPARAM_COLORSPACE);
		width = tj3Get(hDecoder, TJPARAM_JPEGWIDTH);
		height = tj3Get(hDecoder, TJPARAM_JPEGHEIGHT);
		chromoSubsampling = (TJSAMP)tj3Get(hDecoder, TJPARAM_SUBSAMP);
		if (nColorSpace != TJCS_CMYK && nColorSpace != TJCS_YCCK) {
			// not a CMYK JPEG
		} else if (abs((double)width * height) > MAX_IMAGE_PIXELS) {
			outOfMemory = true;
		} else if (width > 0 && height > 0 && width <= MAX_IMAGE_DIMENSION && height <= MAX_IMAGE_DIMENSION && chromoSubsampling != TJSAMP_UNKNOWN) {
			// CMYK pixels as stored in the JPEG (YCCK is converted to CMYK by the decoder), the transform knows if they are inverted
			unsigned char* pCMYK = new(std::nothrow) unsigned char[static_cast<std::size_t>(width) * 4 * height];
			pPixelData = new(std::nothrow) unsigned char[TJPAD(static_cast<std::size_t>(width) * 3) * height];
			if (pCMYK == NULL || pPixelData == NULL) {
				outOfMemory = true;
				delete[] pPixelData;
				pPixelData = NULL;
			} else if (tj3Decompress8(hDecoder, (unsigned char*)buffer, sizebytes, pCMYK, width * 4, TJPF_CMYK) != 0) {
				delete[] pPixelData;
				pPixelData = NULL;
			} else {
				void* pPixels16 = (profile16 == NULL || ppPixels16 == NULL) ? NULL : ICCProfileTransform::DoPreciseWideGamutTransform(profile16,
					profileSize16, (ICCProfileTransform::PixelFormat)format16, pCMYK, pPixelData, width, height, width * 4);
				if (pPixels16 != NULL) {
					*ppPixels16 = pPixels16; // pPixelData is filled too
				} else if (!ICCProfileTransform::DoTransform(transformCMYKToBGR, pCMYK, pPixelData, width, height, width * 4)) {
					delete[] pPixelData;
					pPixelData = NULL;
				}
			}
			delete[] pCMYK;
		}
	}

	tj3Destroy(hDecoder);

	return pPixelData;
}

void * TurboJpeg::Compress(const void *source,
					  int width,
					  int height,
					  int &len,
					  bool &outOfMemory,
					  int quality)
{
	outOfMemory = false;
	len = 0;
	tjhandle hEncoder = tj3Init(TJINIT_COMPRESS);
	if (hEncoder == NULL) {
		return NULL;
	}

	unsigned char* pJPEGCompressed = NULL;
	size_t nCompressedLen = 0;
	tj3Set(hEncoder, TJPARAM_SUBSAMP, TJSAMP_420);
	tj3Set(hEncoder, TJPARAM_QUALITY, quality);
	int nResult = tj3Compress8(hEncoder, (unsigned char*)source, width, TJPAD(width * 3), height, TJPF_BGR,
		&pJPEGCompressed, &nCompressedLen);
	if (nResult != 0 || nCompressedLen > INT_MAX) {
		if (pJPEGCompressed == NULL) {
			outOfMemory = true;
		}
		Free(pJPEGCompressed);
		pJPEGCompressed = NULL;
	}

	len = nCompressedLen;

	tj3Destroy(hEncoder);

	return pJPEGCompressed;
}

void TurboJpeg::Free(void* buffer) {
	tj3Free(buffer);
}
