#pragma once

#include <memory>
#include <vector>

// Lookup tables of the high quality resampling filter between the 8 bit values of an image and the linear light
// values it filters (0..4095, 12 bit scale). One table per channel, in the channel order of the DIBs: B, G, R.
// The default are the tables of the sRGB tone curve (see GetSRGB()). Images kept in the color space
// of a matrix/TRC profile with other tone curves (e.g. Adobe RGB, ProPhoto RGB, linear) get tables built from the
// curves of their profile (ICCProfileTransform::GetToneCurveLUT()), so their pixels need not be re-encoded.
// Immutable, shared by all images and threads using it.
struct CToneCurveLUT {
	// 8 bit value -> linear 0..4095, as float (for _mm256_i32gather_ps). Exact, not rounded.
	float ToLinear[3][256];
	// Linear 0..4095 (rounded) -> 8 bit value, as 32 bit integer (for _mm256_i32gather_epi32)
	unsigned int FromLinear[3][4096];

	// The tables of the sRGB tone curve (ToLinear computed with the sRGB formula, FromLinear: LinRGB12_sRGB8 of LookupTables.h)
	static const CToneCurveLUT* GetSRGB();
	// pLUT, or the sRGB tables if pLUT is NULL
	static const CToneCurveLUT* Get(const CToneCurveLUT* pLUT) { return (pLUT != NULL) ? pLUT : GetSRGB(); }

	// 16 bit value -> linear 0..4095 (65536 floats per channel, exact), for the 16 bit copy of the pixels
	// (CJPEGImage::SetPrecisePixels()). Built from the tone curves of the profile when 16 bit copies are kept
	// (ICCProfileTransform::KeepPrecisePixels()), empty otherwise and for GetSRGB().
	std::vector<float> ToLinear16[3];
	// The 16 bit table of channel c (B, G, R): ToLinear16[c], or the table of the sRGB tone curve if it is empty
	const float* GetToLinear16(int c) const { return ToLinear16[c].empty() ? GetSRGB16ToLinear() : ToLinear16[c].data(); }

	// 16 bit value of the sRGB tone curve -> linear 0..4095 (65536 floats, exact)
	static const float* GetSRGB16ToLinear();
};

// Passed as number of channels for the source pixels of the resampler instead of 3 or 4, for the high precision copy of
// the pixels (see CJPEGImage::SetPrecisePixels()). Like 3 and 4, it is the number of bytes per pixel; rows are padded to
// 4 bytes.
// 16 bit B, G, R, encoded with the tone curves of the image profile (decoded with CToneCurveLUT::GetToLinear16()), or
// with the sRGB tone curve of the wide gamut working space (CJPEGImage::PRECISE_WORKING_SPACE_BGR16)
const int CHANNELS_BGR16 = 6;
// 32 bit float B, G, R, linear light in the linear working space (ICCProfileTransform::GetLinearWorkingProfile()),
// 0..1 for colors inside its gamut (values outside are kept)
const int CHANNELS_BGRF32 = 12;

// NULL means the sRGB tone curve
typedef std::shared_ptr<const CToneCurveLUT> ToneCurveLUTPtr;
