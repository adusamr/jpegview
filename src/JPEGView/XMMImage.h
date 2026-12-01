#pragma once

#include "ImageProcessingTypes.h"
#include "ToneCurveLUT.h"

// Represents an image with line interleaving and padding rows to 2^x bytes (16 for SSE, 32 for AVX) optimal for
// SIMD processing. Each pixel has 16 bits per channel, channel order is B, G, R, x stands for padding:
// BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBxxx
// GGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGxxx
// RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRxxx
// BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBxxx
// GGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGxxx
// RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRxxx
class CXMMImage
{
public:
	// padding is in pixels (not bytes)
	CXMMImage(int nWidth, int nHeight, int padding);
	CXMMImage(int nWidth, int nHeight, bool bPadHeight, int padding); // padding is in pixels (not bytes), width is always padded, height only when bPadHeight is true
	// As above. With bAvoidCacheAliasing, the line size is additionally chosen such that the rows read together by the
	// vertical filter map to different cache sets (see Init()). Then GetPaddedWidth() can exceed the padded width.
	CXMMImage(int nWidth, int nHeight, bool bPadHeight, int padding, bool bAvoidCacheAliasing);
	// convert from section of 24 or 32 bpp DIB, from first to (and including) last column and row
	// padding is in pixels(not bytes). pToneCurve: tables 8 bit -> linear, NULL for the sRGB tone curve
	CXMMImage(int nWidth, int nHeight, int nFirstX, int nLastX, int nFirstY, int nLastY, const void* pDIB, int nChannels, int padding,
		const CToneCurveLUT* pToneCurve = NULL);
	~CXMMImage(void);

	// Pointer to aligned memory of 16 bpp image
//	void * AlignedPtr() { return m_pMemory; }
	void * AlignedPtr() const { return m_pMemory; }

	// Converts GetWidth() pixels of a 24 or 32 bpp DIB line (pSrcLine points to the first pixel to convert) into
	// line nLine of this image (8 bit -> linear 12 bit scale, as float, with the tables of pToneCurve, the sRGB tone curve
	// if NULL). The padding columns read by the filter (up to the next multiple of 'padding') are set to zero.
	// nChannels can also be CHANNELS_BGR16: 16 bit pixels with the sRGB tone curve (pToneCurve is not used then).
	void ConvertLine(int nLine, const uint8* pSrcLine, int nChannels, int padding, const CToneCurveLUT* pToneCurve = NULL);
	// Same as ConvertLine(), AVX2 implementation (same results)
	void ConvertLine_AVX(int nLine, const uint8* pSrcLine, int nChannels, int padding, const CToneCurveLUT* pToneCurve = NULL);

	// Pointer to the first channel of line nLine, the other two channels follow at GetPaddedWidth() floats distance
	float* GetLine(int nLine) const { return (float*)m_pMemory + (size_t)nLine * 3 * m_nPaddedWidth; }

	// Geometry
	int GetWidth() const { return m_nWidth; }
	int GetHeight() const { return m_nHeight; }
	int GetPaddedWidth() const { return m_nPaddedWidth; }
	int GetPaddedHeight() const { return m_nPaddedHeight; }

	// Generate a BGRA (32 bit) DIB and return it, caller gets ownership of returned object
	void* ConvertToDIBRGBA() const;

	// The memory of the image is NOT initialized to zero. The padding columns (from GetWidth() to GetPaddedWidth() - 1)
	// are read by the filters, this sets them to zero. Done by the constructor converting a DIB, other users that
	// do not write the padding columns themselves must call this.
	void ZeroPaddingColumns();

private:
	int GetLineSize() const { return m_nPaddedWidth*4; }	// [GF] i16 -> f32
	int GetMemSize() const { return GetLineSize()*3*m_nPaddedHeight; }
	void Init(int nWidth, int nHeight, bool bPadHeight, int padding, bool bAvoidCacheAliasing = false);
	void ConvertPixels(float* pDst, const uint8* pSrc, int nChannels, int nFirst, int nEnd, const CToneCurveLUT* pTables) const;
	void ZeroLinePadding(float* pDst, int padding) const;

	void* m_pMemory;
	int m_nWidth, m_nHeight;
	int m_nPaddedWidth; // in pixels
	int m_nPaddedHeight; // in pixels
};
