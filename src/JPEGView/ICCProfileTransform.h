#pragma once

#include <memory>
#include <vector>
#include "ToneCurveLUT.h"

// Raw bytes of an RGB ICC profile embedded in an image. Shared between an image, its thumbnails and the loader.
typedef std::shared_ptr<const std::vector<unsigned char>> ICCProfilePtr;

class ICCProfileTransform
{
public:
	enum PixelFormat {
		FORMAT_BGRA,
		FORMAT_RGBA,
		FORMAT_BGR,
		FORMAT_RGB,
		FORMAT_Lab,
		FORMAT_LabA,
		FORMAT_CMYK, // 4 bytes C, M, Y, K, 0 = no ink
		FORMAT_CMYK_INVERTED, // 4 bytes C, M, Y, K, 255 = no ink (Adobe CMYK JPEGs)
		FORMAT_CMYK_16, // 8 bytes C, M, Y, K with 16 bits each, 0 = no ink (only for DoPreciseWideGamutTransform())
	};

	// Create a transform from given ICC Profile to standard sRGB color space.
	// If KeepEmbeddedColorSpace() is true and the profile is an RGB profile (sRGB too), no transform is created:
	// the profile is stored in the per thread capture slot (see GetCapturedProfile()) and NULL is returned,
	// so the pixels stay in the color space of the embedded profile.
	// Gray profiles (with a tone curve) are applied as an RGB profile with the same tone curve on all channels: the
	// decoders deliver gray pixels as RGB with R = G = B, which this converts exactly like the gray profile.
	static void* CreateTransform(
		const void* profile, // pointer to ICC profile
		unsigned int size, // size of ICC profile in bytes
		PixelFormat format // format of input pixels
	);

	// Apply color transform to image. Returns true on success, false otherwise.
	static bool DoTransform(
		void* transform, // ICCP transform
		const void* inputBuffer, // 4-byte BGRA or RGBA input depending on transform pixel format
		void* outputBuffer, // 4-byte BGRA output
		unsigned int width, // width of image in pixels
		unsigned int height, // height of image in pixels
		unsigned int stride=0 // number of bytes per row of pixels in the input, only needed if not equal to width * 4
	);

	// Free memory associated with the given transform
	static void DeleteTransform(void* transform);

	static void* CreateLabTransform(PixelFormat format);

	// Create a transform from a color space that can hold colors outside of sRGB, but cannot be kept with the image
	// (only RGB profiles can be applied when painting), to the wide gamut working space (see CaptureWideGamutProfile()).
	// format is FORMAT_CMYK or FORMAT_CMYK_INVERTED (profile is the embedded CMYK profile, output BGR)
	// or FORMAT_Lab / FORMAT_LabA (CIELAB D50, profile is ignored, output BGR / BGRA).
	// Returns NULL if KeepEmbeddedColorSpace() is false or the transform cannot be created - then convert to sRGB as before.
	static void* CreateWideGamutTransform(const void* profile, unsigned int size, PixelFormat format);

	// Create a transform from CMYK with the given CMYK profile to sRGB (BGR output), for images whose colors are not
	// kept in the wide gamut working space (CreateWideGamutTransform() returns NULL). format is FORMAT_CMYK or
	// FORMAT_CMYK_INVERTED. Returns NULL if the profile is not a usable CMYK profile.
	static void* CreateCMYKToSRGBTransform(const void* profile, unsigned int size, PixelFormat format);

	// Stores the profile of the wide gamut working space in the capture slot (see GetCapturedProfile()).
	// To be called after pixels were successfully converted with a transform from CreateWideGamutTransform().
	// The working space has the Rec. 2020 primaries and the sRGB tone curve, it is only used for these images.
	static bool CaptureWideGamutProfile();

	// True if images converted to the wide gamut working space also keep a high precision copy of their pixels for the
	// floating point conversion to the display (KeepEmbeddedColorSpace() and PreciseDisplayColors=true, see
	// CJPEGImage::SetPrecisePixels()): with 8 bit, one level of the wide gamut space is a big step in sRGB.
	static bool KeepPrecisePixels();

	// True if the high precision copy of the pixels of images converted to a working space (CMYK and Lab images, see
	// DoPreciseWideGamutTransform(), and images whose profile cannot be decoded with tone curves, see
	// ConvertToWorkingSpace()) is 32 bit float linear light in the linear working space (LinearFloatWorkingSpace=true,
	// values outside of 0..1 kept), false if it is 16 bit in the wide gamut working space. Only with KeepPrecisePixels().
	static bool UseLinearFloatWorkingSpace();

	// Same as DoTransform() with a transform from CreateWideGamutTransform() (format FORMAT_CMYK, FORMAT_CMYK_INVERTED
	// or FORMAT_Lab, from the same profile; or FORMAT_CMYK_16, 16 bit CMYK with the 16 bit values, for which there is
	// no 8 bit transform), but every pixel evaluated in floating point (no precalculated table), multithreaded, for the
	// high precision copy of the pixels. Returns it for CJPEGImage::SetPrecisePixels() (allocated with new uint8[]) in
	// the format CJPEGImage::WorkingSpacePreciseFormat() gives: with UseLinearFloatWorkingSpace() 32 bit float B, G, R in
	// the linear working space (12 bytes per pixel), else 16 bit B, G, R in the wide gamut working space (lines padded to
	// 4 bytes). Writes the 8 bit pixels in the wide gamut working space, rounded from it, to outputBuffer (B, G, R, lines
	// padded to 4 bytes). Returns NULL without writing to outputBuffer if KeepPrecisePixels() is false or the conversion
	// is not possible: then convert with DoTransform() as before.
	// FORMAT_LabA: returns B, G, R, A, lines not padded (float: 16 bytes per pixel, alpha 0..1, for
	// Helpers::BlendAlphaToLinearFloat(); 16 bit: 8 bytes per pixel, for Helpers::BlendAlphaToBGR48()), and outputBuffer
	// must be NULL (no 8 bit output: the caller rounds it with CBasicProcessing::ConvertLinearFloatTo8Bit() or
	// CBasicProcessing::ConvertBGRA16To8Bit() for the 8 bit pixels, then blends both with the background).
	static void* DoPreciseWideGamutTransform(const void* profile, unsigned int size, PixelFormat format,
		const void* inputBuffer, void* outputBuffer, unsigned int width, unsigned int height, unsigned int stride = 0);

	// Linear working space of the 32 bit float copy of the pixels (CJPEGImage::SetPrecisePixels()): Rec. 2020 primaries,
	// D65, linear tone curve. Values outside of 0..1 are kept in the float copy, so no colors are clipped.
	static ICCProfilePtr GetLinearWorkingProfile();

	// Wide gamut working space of CMYK and Lab images (Rec. 2020 primaries, D65, sRGB tone curve, see
	// CreateWideGamutTransform()), also of the 16 bit copies made by ConvertToWorkingSpace()
	static ICCProfilePtr GetWideGamutWorkingProfile();

	// True if the pixels of an image with this profile cannot be decoded to linear light with tone curves (profile with
	// lookup tables, or tone curves that cannot be inverted), so that with KeepPrecisePixels() they are converted to a
	// working space when loaded, for the high precision copy (see ConvertToWorkingSpace()).
	static bool NeedsWorkingSpaceConversion(const ICCProfilePtr& profile);

	// Converts pixels from the profile with lcms2, every pixel evaluated in floating point (no precalculated table),
	// multithreaded. bLinearFloat: to the linear working space (GetLinearWorkingProfile()), returns 32 bit float B, G, R
	// per pixel (CJPEGImage::PRECISE_LINEAR_FLOAT); else to the wide gamut working space (GetWideGamutWorkingProfile()),
	// returns 16 bit B, G, R per pixel, lines padded to 4 bytes (CJPEGImage::PRECISE_WORKING_SPACE_BGR16).
	// pixels: nBytesPerPixel = 3 (BGR), 4 (BGRA) or 6 (16 bit BGR), lines padded to 4 bytes. The result is allocated with
	// new uint8[] for CJPEGImage::SetPrecisePixels(), NULL if not possible.
	static void* ConvertToWorkingSpace(const ICCProfilePtr& profile, const void* pixels, int width, int height, int nBytesPerPixel, bool bLinearFloat);

	// Creates an RGB ICC profile for the color primaries and transfer characteristics given as CICP code points
	// (ITU-T H.273, e.g. nclx boxes of HEIF/AVIF images or cICP chunks of PNG images). Returns an empty vector if no
	// conversion is needed (sRGB, then *pbSRGB is set to true if given) or possible (unsupported primaries, HDR transfer
	// functions like PQ and HLG, *pbSRGB is set to false).
	static std::vector<unsigned char> CreateProfileFromCICP(int colorPrimaries, int transferCharacteristics, bool* pbSRGB = NULL);

	// Describes CICP code points for the About dialog (CColorSource::Details): what JPEGView recognizes them as (as
	// CreateProfileFromCICP() handles them), then the code points, e.g. "sRGB, primaries 1, transfer 13, matrix 0, full range".
	// matrixCoefficients, fullRange: -1 if not known. bUsed: false if the decoder does not use them although they are
	// supported (a cICP chunk of a PNG image that is not full range RGB), they are then described as not supported.
	static CString DescribeCICP(int colorPrimaries, int transferCharacteristics, int matrixCoefficients, int fullRange, bool bUsed = true);

	// "rendering intent perceptual" etc. for the About dialog (CColorSource::Details), nIntent as in ICC profiles
	// (0 perceptual, 1 relative colorimetric, 2 saturation, 3 absolute colorimetric), e.g. of a PNG sRGB chunk
	static CString DescribeRenderingIntent(int nIntent);

	// True if CICP primaries and transfer characteristics are both unknown or unspecified (0 or 2): no color information
	static bool IsUnspecifiedCICP(int colorPrimaries, int transferCharacteristics) {
		return (colorPrimaries == 0 || colorPrimaries == 2) && (transferCharacteristics == 0 || transferCharacteristics == 2);
	}

	// Creates an RGB ICC profile from the chromaticities (white point and primaries, CIE xy) and the gamma (exponent of
	// the decoding function, e.g. 2.2) of PNG gAMA and cHRM chunks. Returns an empty vector if lcms2 is not available.
	static std::vector<unsigned char> CreateProfileFromChromaticities(double dWhiteX, double dWhiteY, double dRedX, double dRedY,
		double dGreenX, double dGreenY, double dBlueX, double dBlueY, double dGamma, const wchar_t* sDescription);

	// Profile of the Adobe RGB (1998) color space, for camera JPEGs that mark it in their EXIF data instead of
	// embedding a profile (see CEXIFReader::IsAdobeRGB()). Empty if lcms2 is not available.
	static ICCProfilePtr GetAdobeRGBProfile();

	// True if the profile is usable and a CMYK profile
	static bool IsCMYKProfile(const void* profile, unsigned int size);

	// True if images with an embedded RGB profile keep their pixels in the color space of that profile instead of
	// being converted to sRGB when loaded. They are converted directly to the display profile when painted, so colors
	// outside of sRGB are not clipped on wide gamut monitors, and to sRGB when saved, copied or printed.
	// This is the case when ImageColorProfile=true and lcms2.dll is available, whatever DisplayColorProfile is
	// (with DisplayColorProfile=false the display is treated as sRGB, see CDisplayColorProfile).
	static bool KeepEmbeddedColorSpace();

	// Per thread slot for the embedded profile of the image being loaded (see CreateTransform()).
	// The image loader clears it before decoding an image and attaches the captured profile to the image afterwards.
	static void ResetCapturedProfile();
	static ICCProfilePtr GetCapturedProfile();
	static void SetCapturedProfile(const ICCProfilePtr& profile);

	// Stores the profile in the capture slot if KeepEmbeddedColorSpace() is true and it is a usable RGB profile (sRGB too).
	// Returns true if the profile was captured, i.e. the pixels must not be converted to sRGB.
	static bool CaptureProfile(const void* profile, unsigned int size);

	// True if the profile is usable and an RGB profile, or a gray profile handled as RGB profile (see CreateTransform()),
	// i.e. not CMYK or Lab
	static bool IsRGBProfile(const void* profile, unsigned int size);

	// True if lcms2 (lcms2.dll) can be used. Embedded profiles are then applied by JPEGView itself instead of GDI+.
	static bool IsAvailable();

	// Converts pixels in place from the given embedded profile to sRGB, used when pixels leave JPEGView
	// (saving, clipboard, printing). bytesPerPixel is 3 (BGR, rows padded to 4 bytes) or 4 (BGRA).
	// Does nothing and returns false if profile is empty.
	static bool ConvertToSRGB(const ICCProfilePtr& profile, void* pixels, int width, int height, int bytesPerPixel);

	// The high quality resampling filter converts the pixels to linear light with lookup tables (see CToneCurveLUT), by
	// default those of the sRGB tone curve. For pixels kept in the color space of a matrix/TRC profile whose tone curves
	// differ from the sRGB curve (e.g. Adobe RGB with gamma 2.2, ProPhoto RGB with gamma 1.8, linear), this returns
	// tables built from the profile's own curves, so the pixels are filtered in linear light without being re-encoded.
	// Returns NULL (sRGB tables) for profiles with the sRGB tone curve, profiles with lookup tables (their tone curve
	// cannot be separated from the color conversion) and if the tables cannot be created. Cached, thread safe.
	static ToneCurveLUTPtr GetToneCurveLUT(const ICCProfilePtr& profile);

	// Name (description) of the profile, empty if none
	static CString GetProfileName(const ICCProfilePtr& profile);
	static CString GetProfileName(const void* profile, unsigned int size);

	// How a profile describes the colors (shown in the About dialog)
	enum EProfileModel {
		PROFILE_MODEL_NONE, // no profile, or not usable
		PROFILE_MODEL_MATRIX_SRGB_CURVE, // matrix/TRC with the sRGB tone curve
		PROFILE_MODEL_MATRIX_OTHER_CURVE, // matrix/TRC with another tone curve
		PROFILE_MODEL_LUT // lookup tables
	};
	static EProfileModel GetProfileModel(const ICCProfilePtr& profile);

	// Where the color information of the image being loaded came from (shown in the About dialog). Per thread slot
	// set by the decoders, like the captured profile: the image loader attaches it to the image (CJPEGImage::SetColorSource())
	// and ResetCapturedProfile() clears it.
	// Sources given by values instead of an ICC profile have Details (see CColorSource). Images marked as sRGB this way
	// have no profile: their pixels are sRGB, like images without color information.
	enum EColorSource {
		COLOR_SOURCE_NONE, // no color information: sRGB
		COLOR_SOURCE_ICC, // embedded ICC profile
		COLOR_SOURCE_NCLX, // nclx color information (HEIF/AVIF), Details from DescribeCICP()
		COLOR_SOURCE_BITSTREAM_CICP, // CICP values of the compressed image data (AV1 sequence header, HEVC VUI) of a HEIF/AVIF image without nclx box, Details from DescribeCICP()
		COLOR_SOURCE_CICP, // cICP chunk (PNG), Details from DescribeCICP()
		COLOR_SOURCE_PNG_SRGB, // sRGB chunk (PNG), Details: "sRGB" and the rendering intent
		COLOR_SOURCE_GAMA_CHRM, // gAMA and cHRM chunks (PNG), also if treated as sRGB (gamma 2.2), Details: e.g. "gamma 1.80"
		COLOR_SOURCE_JXL_ENCODING, // color encoding of a JPEG XL image (enum values instead of an ICC profile), Details
		COLOR_SOURCE_EXIF_ADOBE_RGB, // Adobe RGB marked in the EXIF data
		COLOR_SOURCE_CMYK, // CMYK with profile, converted to the wide gamut working space (ProfileName: the CMYK profile)
		COLOR_SOURCE_LAB, // Lab, converted to the wide gamut working space
		COLOR_SOURCE_CAMERA, // camera colors of a RAW file, converted to the wide gamut working space
		COLOR_SOURCE_JXL_ORIGINAL, // lossy JPEG XL, decoded from its original ICC profile (ProfileName) to the wide gamut working space
		COLOR_SOURCE_GDIPLUS // converted to sRGB by GDI+ color management when loaded
	};
	struct CColorSource {
		EColorSource Source = COLOR_SOURCE_NONE;
		CString ProfileName;
		// What JPEGView recognizes color information given by values as, then the values read from the image, e.g.
		// "sRGB, primaries 1, transfer 13, matrix 0, full range" (sources given by values, see EColorSource)
		CString Details;
	};
	// Sets the color source of the image being loaded. A captured embedded profile sets COLOR_SOURCE_ICC if no source is
	// set yet (see CaptureProfile()).
	static void SetColorSource(EColorSource eSource, const CString& sProfileName = CString(), const CString& sDetails = CString());
	static CColorSource GetColorSource();

	// Causes of reduced color accuracy with PreciseDisplayColors=true: the image is shown with less precision than this
	// setting gives, or its colors were converted to 8 bit sRGB when loaded. Bit flags, several causes can apply. Shown as
	// red warning on the image and in the About dialog (see CJPEGImage::GetAccuracyLoss()).
	enum EAccuracyLoss {
		ACCURACY_LOSS_NONE = 0,
		ACCURACY_LOSS_OUT_OF_MEMORY_LOADING = 1 << 0, // no memory for the high precision copy of the pixels, or for the 16 bit values to create it from
		ACCURACY_LOSS_OUT_OF_MEMORY_ROTATING = 1 << 1, // the high precision copy was dropped by a rotation by 90 degrees (CJPEGImage::Rotate())
		ACCURACY_LOSS_OUT_OF_MEMORY_MIRRORING = 1 << 2, // ... by mirroring (CJPEGImage::Mirror())
		ACCURACY_LOSS_OUT_OF_MEMORY_CROPPING = 1 << 3, // ... by cropping (CJPEGImage::Crop())
		ACCURACY_LOSS_TOO_LARGE_FOR_16_BIT = 1 << 4, // too large to be read with 16 bits per channel (WIC reads at most 4 GB at once)
		ACCURACY_LOSS_WORKING_SPACE_CONVERSION = 1 << 5, // lcms2 could not create the conversion to the working space
		ACCURACY_LOSS_DISPLAY_CONVERSION = 1 << 6, // lcms2 could not create the floating point conversion to the display
		ACCURACY_LOSS_NO_LCMS = 1 << 7, // lcms2.dll not found: no color management (see IsAvailable())
		ACCURACY_LOSS_ANIMATED_PNG = 1 << 8, // animated PNG with 16 bits per channel, read with 8 bits
		ACCURACY_LOSS_GDIPLUS_8_BIT = 1 << 9, // more than 8 bits per channel, read with 8 bits by GDI+
		ACCURACY_LOSS_WIC_8_BIT = 1 << 10, // more than 8 bits per channel, read with 8 bits by WIC
		ACCURACY_LOSS_GDIPLUS_COLOR_MANAGEMENT = 1 << 11, // converted to 8 bit sRGB by GDI+ color management (COLOR_SOURCE_GDIPLUS)
		ACCURACY_LOSS_PROFILE_UNUSABLE = 1 << 12 // the embedded profile cannot be used, the pixels are shown as sRGB (see CreateTransform())
	};
	// Adds causes for the image being loaded on this thread. Per thread slot like the color source: the image loader
	// attaches the causes to the image (CJPEGImage::AddAccuracyLoss()) and ResetCapturedProfile() clears them.
	static void AddAccuracyLoss(unsigned int nLoss);
	static unsigned int GetAccuracyLoss();

private:
	static void* sRGBProfile;
};


// Converts the floating point output of the high quality resampling filter directly to the display, so the resampled
// image is rounded to 8 bit only once (PreciseDisplayColors=true, see CDisplayColorProfile::GetRenderTransform()).
// Also converts the 1:1 view, from the 8 bit pixels decoded with exact tables (CBasicProcessing::CopyToDisplay()).
// Immutable and thread safe, shared by all images using it.
class CDisplayRenderTransform
{
public:
	// Takes ownership of the lcms2 transform (float BGR input and output).
	// bEncodeSRGB: the input of the transform is encoded with the sRGB tone curve, not linear light (see Convert())
	CDisplayRenderTransform(void* transform, bool bEncodeSRGB) : m_transform(transform), m_bEncodeSRGB(bEncodeSRGB), m_bMatrixShaper(false),
		m_bSRGBToSRGB(false), m_bLinearWorkingSpace(false), m_bWideGamutWorkingSpace(false), m_eMatrixShaperStatus(MatrixShaperNotPossible),
		m_fMatrixShaperMaxDifference(-1.0f) {}
	~CDisplayRenderTransform();

	// Number of intervals of the tone curve tables of the matrix/TRC fast path
	static const int MATRIX_SHAPER_CURVE_INTERVALS = 4096;

	// Largest difference of the fast path to the lcms2 transform (display values 0..1, about a quarter of an 8 bit step)
	// for which the fast path is used
	static float MatrixShaperTolerance() { return 0.001f; }

	// Whether the fast path is used, and why not (shown in the About dialog)
	enum EMatrixShaperStatus {
		MatrixShaperUsed, // fast path, it matches the lcms2 transform within MatrixShaperTolerance()
		MatrixShaperCheckFailed, // lcms2: the fast path differs from it by more than MatrixShaperTolerance()
		MatrixShaperImageProfileLUT, // lcms2: the image profile has lookup tables
		MatrixShaperDisplayProfileLUT, // lcms2: the display profile is not a matrix/TRC profile or has lookup tables
		MatrixShaperNotPossible // lcms2: the colorant matrix or a tone curve of the profiles cannot be inverted
	};
	// Set when the transform is created. fMaxDifference: largest difference to lcms2 found by the check of the fast path
	// (see MatrixShaperMaxDifference())
	void SetMatrixShaperStatus(EMatrixShaperStatus eStatus, float fMaxDifference) {
		m_eMatrixShaperStatus = eStatus;
		m_fMatrixShaperMaxDifference = fMaxDifference;
	}
	EMatrixShaperStatus MatrixShaperStatus() const { return m_eMatrixShaperStatus; }
	// Largest difference of the fast path to the lcms2 transform on the colors it was checked with (display values 0..1),
	// for MatrixShaperUsed and MatrixShaperCheckFailed; -1 if the check was not done
	float MatrixShaperMaxDifference() const { return m_fMatrixShaperMaxDifference; }

	// Set when the transform is created: the image is sRGB and the display is treated as sRGB, so the transform only
	// encodes the linear values with the sRGB tone curve. The 8 bit pixels of the image are then shown unchanged at 1:1.
	void SetSRGBToSRGB() { m_bSRGBToSRGB = true; }
	bool IsSRGBToSRGB() const { return m_bSRGBToSRGB; }

	// Set when the transform is created: it converts from the linear working space of the 32 bit float copies of the
	// pixels (ICCProfileTransform::GetLinearWorkingProfile(), see CJPEGImage::SetPrecisePixels())
	void SetLinearWorkingSpace() { m_bLinearWorkingSpace = true; }
	bool IsLinearWorkingSpace() const { return m_bLinearWorkingSpace; }

	// Set when the transform is created: it converts from the wide gamut working space
	// (ICCProfileTransform::GetWideGamutWorkingProfile()), the color space of CMYK and Lab images and of the 16 bit
	// copies CJPEGImage::PRECISE_WORKING_SPACE_BGR16
	void SetWideGamutWorkingSpace() { m_bWideGamutWorkingSpace = true; }
	bool IsWideGamutWorkingSpace() const { return m_bWideGamutWorkingSpace; }

	// True if the image profile has lookup tables: the resampled values are encoded with the sRGB tone curve again before
	// the transform (see the constructor)
	bool IsEncodeSRGB() const { return m_bEncodeSRGB; }

	// Matrix/TRC fast path, used by Convert() instead of the lcms2 transform (which evaluates every pixel exactly in
	// floating point, many times slower): display RGB (linear) = matrix * image RGB (linear) + offset, then the inverse
	// tone curves of the display. matrix: 3 x 3, row major, rows and columns in the order R, G, B. curves: R, G, B, each
	// with MATRIX_SHAPER_CURVE_INTERVALS + 1 values of the inverse tone curve at x = (i / MATRIX_SHAPER_CURVE_INTERVALS)^2,
	// so that the steep part near black is sampled densely.
	void SetMatrixShaper(const double matrix[9], const double offset[3], const std::vector<float> curves[3]);
	bool HasMatrixShaper() const { return m_bMatrixShaper; }

	// Converts nPixels pixels. pSource holds 3 floats per pixel in the order B, G, R: linear light in [0, 1] (clamped by
	// the caller, except for the linear working space: values outside of 0..1 there), in the color space of the image with
	// its tone curve removed. pTarget receives nPixels 32 bpp BGRA
	// display pixels with opaque alpha. The values in pSource are destroyed (used as scratch memory).
	void Convert(float* pSource, unsigned char* pTarget, int nPixels) const;

	// The fast path for one pixel: rgb (R, G, B, linear light) to display values in [0, 1] (R, G, B)
	void ConvertMatrixShaper(const float rgb[3], float display[3]) const;

private:
	CDisplayRenderTransform(const CDisplayRenderTransform&);
	CDisplayRenderTransform& operator=(const CDisplayRenderTransform&);

	void* m_transform;
	bool m_bEncodeSRGB; // profile with lookup tables: the linear values are encoded with the sRGB tone curve before the transform
	bool m_bMatrixShaper; // fast path set (SetMatrixShaper())
	bool m_bSRGBToSRGB; // see IsSRGBToSRGB()
	bool m_bLinearWorkingSpace; // see IsLinearWorkingSpace()
	bool m_bWideGamutWorkingSpace; // see IsWideGamutWorkingSpace()
	EMatrixShaperStatus m_eMatrixShaperStatus;
	float m_fMatrixShaperMaxDifference;
	float m_matrix[9];
	float m_offset[3];
	std::vector<float> m_curves[3];
};

typedef std::shared_ptr<const CDisplayRenderTransform> DisplayRenderTransformPtr;

// Color management for the display: converts the final, sRGB encoded 32 bpp BGRA DIBs that are painted
// to the screen into the color space of the monitor the window is currently shown on.
// All decoded and processed image data stays in sRGB, only the pixels blitted to the screen are converted,
// so saving, copying to the clipboard and printing are not affected.
// The monitor profile is either taken from the Windows color management settings (INI: DisplayColorProfile=true)
// or from an ICC profile file given in the INI file (DisplayColorProfile=path: <file name>). The display is treated as
// sRGB with DisplayColorProfile=false, when Windows color manages the monitor itself (HDR or "Automatically manage color
// for apps", also with a profile file in the INI file) and when no usable display profile is found: images with
// embedded profiles are then converted to sRGB.
// All methods must be called from the UI thread.
class CDisplayColorProfile
{
public:
	// Checks the monitor the window is on and (re)creates the display transform if needed.
	// Returns true if the window moved to a monitor with a different color transform since the last call,
	// i.e. if the image must be repainted.
	static bool Update(HWND hWnd);

	// Forces re-reading of the monitor profiles on next Update(), e.g. after display settings changed
	static void Invalidate();

	// True if a (non identity) display transform for sRGB images is currently active
	static bool IsActive();

	// True if display color management is on (lcms2.dll is available). The display is treated as sRGB if no display
	// profile is used (ActiveProfileName() is then empty, SRGBReason() tells why).
	static bool IsEnabled() { return sm_bEnabled; }

	// Why the display is treated as sRGB, if it is (shown in the About dialog)
	enum ESRGBReason {
		SRGB_NoProfile, // no usable display profile: none assigned to the monitor, or the profile file not usable
		SRGB_SettingOff, // DisplayColorProfile=false
		SRGB_AdvancedColor // Windows color manages the monitor (HDR or "Automatically manage color for apps")
	};
	static ESRGBReason SRGBReason() { return sm_eSRGBReason; }

	// Gets the transform from the given embedded image profile to the display, or the sRGB to display transform
	// if profile is empty. Returns NULL if no conversion is needed or possible. The transform stays valid until
	// TransformGeneration() changes.
	static void* GetTransform(const ICCProfilePtr& profile);

	// Changes each time the display transform changes
	static unsigned int TransformGeneration() { return sm_nTransformGeneration; }

	// File name or description of the currently used display profile, empty if none
	static const CString& ActiveProfileName() { return sm_sProfileName; }

	// True if the display profile in use has lookup tables (not a matrix/TRC profile), see ActiveProfileName()
	static bool IsActiveProfileLUT() { return sm_bProfileLUT; }

	// Converts width x height 32 bpp BGRA pixels with the given transform (see GetTransform()), using the processing thread pool.
	// pSource and pTarget may be identical. Returns false if transform is NULL.
	static bool Apply(void* transform, const void* pSource, void* pTarget, int nWidth, int nHeight);

	// Gets the transform the high quality resampling filter uses to convert the resampled image directly to the display
	// (PreciseDisplayColors=true), also used for the 1:1 view (see CBasicProcessing::CopyToDisplay()).
	// profile is the embedded profile of the image, empty if its pixels are sRGB.
	// Returns an empty pointer if display color management is off (see IsEnabled()) or if the transform cannot be created.
	// For sRGB images on a display treated as sRGB the transform only encodes the resampled values with the sRGB tone curve
	// (see CDisplayRenderTransform::IsSRGBToSRGB()), so they are rounded to 8 bit once as well. The same pointer is
	// returned until the display transform changes.
	// Thread safe, unlike the other methods: also called by the image loading thread (resampling of read ahead images).
	// Returns an empty pointer before the first call of Update().
	static DisplayRenderTransformPtr GetRenderTransform(const ICCProfilePtr& profile);
	// True if GetRenderTransform() creates transforms: display color management is on and Update() was called. An empty
	// pointer from it then means that lcms2 could not create the transform. Thread safe.
	static bool CanRender();

private:
	static void DeleteDisplayTransform();
	static void CreateDisplayTransform(HMONITOR hMonitor);
	// Publishes the current display state for GetRenderTransform() (called by Update())
	static void UpdateRenderState();

	static void* sm_transform; // sRGB to display, NULL if not needed
	static std::vector<unsigned char> sm_displayProfile; // empty if the display is sRGB (or treated as sRGB)
	static bool sm_bEnabled; // display color management is on (see IsEnabled())
	static ESRGBReason sm_eSRGBReason;
	struct EmbeddedTransform { ICCProfilePtr profile; void* transform; };
	static std::vector<EmbeddedTransform> sm_embeddedTransforms; // cache of embedded profile to display transforms
	static HMONITOR sm_hMonitor;
	static bool sm_bValid;
	static unsigned int sm_nTransformGeneration;
	static CString sm_sProfileName;
	static bool sm_bProfileLUT;
};

// Holds the display color converted copy of a DIB, so that the (costly) conversion is only done
// when the DIB content, its size or the display transform changes - not on every repaint.
// Use one instance per painted DIB source (e.g. main image, zoom navigator thumbnail).
class CDisplayColorDIBCache
{
public:
	CDisplayColorDIBCache();
	~CDisplayColorDIBCache();

	// Returns the DIB to paint: pDIB itself if no display transform is needed, else the converted copy.
	// nDIBGeneration must change whenever the content of pDIB changes (see CJPEGImage::DIBGeneration()).
	// profile is the embedded profile of the image if its pixels are not sRGB (see CJPEGImage::GetICCProfile()).
	void* Convert(void* pDIB, CSize dibSize, unsigned int nDIBGeneration, const ICCProfilePtr& profile);

	// Frees the cached copy
	void Clear();

private:
	void* m_pSourceDIB;
	CSize m_size;
	unsigned int m_nDIBGeneration;
	unsigned int m_nTransformGeneration;
	void* m_pTransform;
	unsigned int* m_pConverted;
	int m_nAllocatedPixels;
};
