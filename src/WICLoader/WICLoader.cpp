// Exported methods of the WICLoader DLL

#include "stdafx.h"
#include "MaxImageDef.h"
#include <string.h>

#pragma comment(lib, "WindowsCodecs.lib")


#define IFS(fn)                \
{                              \
	if (SUCCEEDED(hr)) {       \
		hr = (fn);             \
	}                          \
}

#define RELEASE_INTERFACE(pi)  \
{                              \
	if (pi) {                  \
		pi->Release();         \
		pi = NULL;             \
	}                          \
}


// forward declaration
static HRESULT CopyWICBitmapToBuffer(IWICBitmapSource *piBitmapSource, byte* pBuffer);

typedef byte* Allocator(size_t sizeInBytes);
typedef void Deallocator(byte* buffer);

// Checks if WIC is installed by asking for the WIC imaging factory.
// WIC is integral part of Windows Vista and Windows 7 and can be installed for XP
__declspec(dllexport) bool __stdcall WICPresent(void) {
	bool wicPresent = false;
	IWICImagingFactory *piImagingFactory = NULL;
	HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (LPVOID*) &piImagingFactory);
	if (SUCCEEDED(hr)) {
		wicPresent = true;
	}
	RELEASE_INTERFACE(piImagingFactory);

	return wicPresent;
}

// EXIF color space from the metadata of a frame: 1 = sRGB, 2 = Adobe RGB (ColorSpace tag 2, or "uncalibrated" with the
// interoperability index "R03", as cameras mark Adobe RGB), 0 if not present.
// The WIC decoders report the EXIF color space as color context only for some formats (TIFF, not JPEG XR) and do not
// report "R03".
static unsigned int GetExifColorSpaceFromMetadata(IWICBitmapFrameDecode* piBitmapFrame) {
	IWICMetadataQueryReader* pReader = NULL;
	if (FAILED(piBitmapFrame->GetMetadataQueryReader(&pReader)) || pReader == NULL) {
		return 0;
	}
	static const wchar_t* const colorSpaceQueries[] = { L"/ifd/exif/{ushort=40961}", L"/app1/ifd/exif/{ushort=40961}" };
	static const wchar_t* const interopQueries[] = { L"/ifd/exif/{ushort=40965}/{ushort=1}", L"/app1/ifd/exif/{ushort=40965}/{ushort=1}" };
	unsigned int result = 0;
	for (int i = 0; i < 2 && result == 0; i++) {
		PROPVARIANT value;
		PropVariantInit(&value);
		if (FAILED(pReader->GetMetadataByName(colorSpaceQueries[i], &value))) {
			continue;
		}
		unsigned int colorSpace = (value.vt == VT_UI2) ? value.uiVal : ((value.vt == VT_UI4) ? value.ulVal : 0);
		PropVariantClear(&value);
		if (colorSpace == 1 || colorSpace == 2) {
			result = colorSpace;
		} else if (colorSpace == 0xFFFF) {
			PropVariantInit(&value);
			if (SUCCEEDED(pReader->GetMetadataByName(interopQueries[i], &value))) {
				if (value.vt == VT_LPSTR && value.pszVal != NULL && strncmp(value.pszVal, "R03", 3) == 0) {
					result = 2;
				}
				PropVariantClear(&value);
			}
			break;
		}
	}
	pReader->Release();
	return result;
}

// Gets the color context of a frame: the bytes of an embedded ICC profile (allocated with allocator, its size in
// *profileSize) and/or the EXIF color space (1 = sRGB, 2 = Adobe RGB) in *exifColorSpace. Nothing if the frame has none.
static void GetColorContext(IWICImagingFactory* piImagingFactory, IWICBitmapFrameDecode* piBitmapFrame,
	Allocator* allocator, Deallocator* deallocator, byte** profile, unsigned int* profileSize, unsigned int* exifColorSpace) {

	const UINT MAX_CONTEXTS = 8;
	UINT count = 0;
	if (FAILED(piBitmapFrame->GetColorContexts(0, NULL, &count)) || count == 0) {
		*exifColorSpace = GetExifColorSpaceFromMetadata(piBitmapFrame);
		return;
	}
	count = min(count, MAX_CONTEXTS);
	IWICColorContext* contexts[MAX_CONTEXTS] = { NULL };
	UINT created = 0;
	while (created < count && SUCCEEDED(piImagingFactory->CreateColorContext(&contexts[created]))) {
		created++;
	}
	UINT actual = 0;
	if (created == count && SUCCEEDED(piBitmapFrame->GetColorContexts(count, contexts, &actual))) {
		for (UINT i = 0; i < actual && i < count; i++) {
			WICColorContextType type;
			if (FAILED(contexts[i]->GetType(&type))) {
				continue;
			}
			if (type == WICColorContextProfile && *profile == NULL) {
				UINT size = 0;
				if (SUCCEEDED(contexts[i]->GetProfileBytes(0, NULL, &size)) && size >= 128 && size <= 64 * 1024 * 1024) {
					byte* buffer = allocator(size);
					if (buffer != NULL) {
						if (SUCCEEDED(contexts[i]->GetProfileBytes(size, buffer, &size))) {
							*profile = buffer;
							*profileSize = size;
						} else {
							deallocator(buffer);
						}
					}
				}
			} else if (type == WICColorContextExifColorSpace) {
				UINT value = 0;
				if (SUCCEEDED(contexts[i]->GetExifColorSpace(&value))) {
					*exifColorSpace = value;
				}
			}
		}
	}
	for (UINT i = 0; i < created; i++) {
		contexts[i]->Release();
	}
	// WIC reports "uncalibrated" (65535) for Adobe RGB marked with the interoperability index "R03"
	if (*profile == NULL && *exifColorSpace != 2) {
		unsigned int colorSpace = GetExifColorSpaceFromMetadata(piBitmapFrame);
		if (colorSpace != 0) {
			*exifColorSpace = colorSpace;
		}
	}
}

// Loads the given image file with WIC. Returns NULL if loading fails. Memory is allocated and deallocated by the
// given function pointers be decouple from CRT version.
// The pixels are not color managed: *profile receives the embedded ICC profile (allocated with allocator, NULL if none,
// size in *profileSize), *exifColorSpace the EXIF color space (1 = sRGB, 2 = Adobe RGB, 0 if none).
__declspec(dllexport) byte* __stdcall LoadImageWithWIC(LPCWSTR fileName, Allocator* allocator, Deallocator* deallocator,
	unsigned int* width, unsigned int* height, byte** profile, unsigned int* profileSize, unsigned int* exifColorSpace) {

	IWICImagingFactory *piImagingFactory = NULL;
	IWICBitmapDecoder *piDecoder = NULL;
	IWICBitmapFrameDecode *piBitmapFrame = NULL;
	UINT frameCount = 0;
	HRESULT hr = S_OK;
	*profile = NULL;
	*profileSize = 0;
	*exifColorSpace = 0;

	IFS(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (LPVOID*) &piImagingFactory));
	IFS(piImagingFactory->CreateDecoderFromFilename(fileName, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &piDecoder));
	IFS(piDecoder->GetFrameCount(&frameCount));

	byte* bitmapBuffer = NULL;

	if (frameCount > 0) {
		IFS(piDecoder->GetFrame(0, &piBitmapFrame));
		if (SUCCEEDED(hr)) {
			piBitmapFrame->GetSize(width, height);
			if (*width <= MAX_IMAGE_DIMENSION && *height <= MAX_IMAGE_DIMENSION) {
				if ((double)*width * *height <= MAX_IMAGE_PIXELS) {
					bitmapBuffer = allocator((size_t)*width * *height * 4);
					if (bitmapBuffer != NULL) {
						hr = CopyWICBitmapToBuffer(piBitmapFrame, bitmapBuffer);
						if (!SUCCEEDED(hr)) {
							deallocator(bitmapBuffer);
							bitmapBuffer = NULL;
						} else {
							GetColorContext(piImagingFactory, piBitmapFrame, allocator, deallocator, profile, profileSize, exifColorSpace);
						}
					}
				}
			}
			piBitmapFrame->Release();
			piBitmapFrame = NULL;
		}
	}

	RELEASE_INTERFACE(piDecoder);
	RELEASE_INTERFACE(piImagingFactory);

	return bitmapBuffer;
}

static HRESULT CopyWICBitmapToBuffer(IWICBitmapSource *piBitmapSource, byte* targetBuffer) {
	HRESULT hr = S_OK;
	UINT width = 0;
	UINT height = 0;
	IWICImagingFactory *piImagingFactory = NULL;
	IWICFormatConverter *piFormatConverter = NULL;

	IFS(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (LPVOID*) &piImagingFactory));
	IFS(piImagingFactory->CreateFormatConverter(&piFormatConverter));
	IFS(piFormatConverter->Initialize(piBitmapSource, GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom));
	IFS(piFormatConverter->GetSize(&width, &height));

	if (SUCCEEDED(hr)) {
		// CopyPixels takes the buffer size as UINT, so images with 4 GiB or more must be copied in bands
		UINT stride = width * 4;
		const UINT maxBandBytes = 256 * 1024 * 1024;
		UINT bandHeight = max(1u, maxBandBytes / stride);
		for (UINT y = 0; y < height && SUCCEEDED(hr); y += bandHeight) {
			UINT h = min(bandHeight, height - y);
			WICRect rc = { 0, (int)y, (int)width, (int)h };
			hr = piFormatConverter->CopyPixels(&rc, stride, stride * h, targetBuffer + (size_t)y * stride);
		}
	}

	RELEASE_INTERFACE(piFormatConverter);
	RELEASE_INTERFACE(piImagingFactory);

	return hr;
}


 
