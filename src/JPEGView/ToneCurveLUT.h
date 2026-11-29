#pragma once

#include <memory>

// Lookup tables of the high quality resampling filter between the 8 bit values of an image and the linear light
// values it filters (0..4095, 12 bit scale). One table per channel, in the channel order of the DIBs: B, G, R.
// The default are the tables of the sRGB tone curve (LookupTables.h, see GetSRGB()). Images kept in the color space
// of a matrix/TRC profile with other tone curves (e.g. Adobe RGB, ProPhoto RGB, linear) get tables built from the
// curves of their profile (ICCProfileTransform::GetToneCurveLUT()), so their pixels need not be re-encoded.
// Immutable, shared by all images and threads using it.
struct CToneCurveLUT {
	// 8 bit value -> linear 0..4095, as float (for _mm256_i32gather_ps). Not rounded for the tables of a profile.
	float ToLinear[3][256];
	// Linear 0..4095 (rounded) -> 8 bit value, as 32 bit integer (for _mm256_i32gather_epi32)
	unsigned int FromLinear[3][4096];

	// The tables of the sRGB tone curve (same values as sRGB8_LinRGB12 and LinRGB12_sRGB8 of LookupTables.h)
	static const CToneCurveLUT* GetSRGB();
	// pLUT, or the sRGB tables if pLUT is NULL
	static const CToneCurveLUT* Get(const CToneCurveLUT* pLUT) { return (pLUT != NULL) ? pLUT : GetSRGB(); }
};

// NULL means the sRGB tone curve
typedef std::shared_ptr<const CToneCurveLUT> ToneCurveLUTPtr;
