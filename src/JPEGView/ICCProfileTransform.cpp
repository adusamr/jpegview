#include "stdafx.h"

#include "ICCProfileTransform.h"
#include "SettingsProvider.h"
#include "ProcessingThreadPool.h"
#include "BasicProcessing.h"
#include "NLS.h"
#include <vector>
#include <mutex>
#include <math.h>


#ifndef WINXP

// This define is necessary for 32-bit builds to work, for some reason
#define CMS_DLL
#include "lcms2.h"
#define TYPE_LabA_8 (COLORSPACE_SH(PT_Lab)|EXTRA_SH(1)|CHANNELS_SH(3)|BYTES_SH(1))


void* ICCProfileTransform::sRGBProfile = NULL;

namespace {
	ICCProfilePtr GetRGBEquivalentOfGrayProfile(const void* profile, unsigned int size); // see below
}

namespace {
	bool HasOutputLookupTables(cmsHPROFILE hProfile); // defined below
}

void* ICCProfileTransform::CreateTransform(const void* profile, unsigned int size, PixelFormat format)
{
	if (profile == NULL || size == 0) {
		return NULL; // No ICC Profile
	}

	// Gray profiles are applied as RGB profiles to the gray pixels, which the decoders deliver as RGB
	ICCProfilePtr rgbEquivalent = GetRGBEquivalentOfGrayProfile(profile, size);
	if (rgbEquivalent != NULL) {
		profile = rgbEquivalent->data();
		size = (unsigned int)rgbEquivalent->size();
	}

	if ((format == FORMAT_BGRA || format == FORMAT_RGBA || format == FORMAT_BGR || format == FORMAT_RGB) && CaptureProfile(profile, size)) {
		return NULL; // pixels stay in the embedded color space, they are converted to the display when painted
	}

	if (sRGBProfile == NULL) {
		try {
			sRGBProfile = cmsCreate_sRGBProfile();
		} catch (...) {}
	}

	if (sRGBProfile == NULL) {
		return NULL; // lcms2.dll not found or out of memory
	}

	cmsHPROFILE hInProfile = cmsOpenProfileFromMem(profile, size);
	if (hInProfile == NULL) {
		return NULL; // Invalid profile
	}

	// Create transform from embedded profile to sRGB
	cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_COPY_ALPHA;
	cmsUInt32Number inFormat, outFormat;
	switch (format) {
		case FORMAT_BGRA:
			inFormat = TYPE_BGRA_8;
			outFormat = TYPE_BGRA_8;
			break;
		case FORMAT_RGBA:
			inFormat = TYPE_RGBA_8;
			outFormat = TYPE_BGRA_8;
			break;
		case FORMAT_BGR:
			inFormat = TYPE_BGR_8;
			outFormat = TYPE_BGR_8;
			break;
		case FORMAT_RGB:
			inFormat = TYPE_RGB_8;
			outFormat = TYPE_BGR_8;
			break;
		default:
			cmsCloseProfile(hInProfile);
			return NULL;
	}
	cmsHTRANSFORM transform = cmsCreateTransform(hInProfile, inFormat, sRGBProfile, outFormat, INTENT_RELATIVE_COLORIMETRIC, flags);
	cmsCloseProfile(hInProfile);
	return transform;
}

bool ICCProfileTransform::DoTransform(void* transform, const void* inputBuffer, void* outputBuffer, unsigned int width, unsigned int height, unsigned int stride)
{
	unsigned int numPixels = width * height;
	if (transform == NULL || inputBuffer == NULL || outputBuffer == NULL || numPixels == 0 || !CSettingsProvider::This().UseImageColorProfiles())
		return false;
	cmsUInt32Number inFormat = cmsGetTransformInputFormat(transform);
	int nchannels;
	switch (inFormat) {
		case TYPE_BGRA_8:
		case TYPE_RGBA_8:
		case TYPE_LabA_8:
		case TYPE_CMYK_8:
		case TYPE_CMYK_8_REV:
			nchannels = 4;
			break;
		case TYPE_BGR_8:
		case TYPE_RGB_8:
		case TYPE_Lab_8:
			nchannels = 3;
			break;
		default:
			return false;
	}
	// Only differs from the input for CMYK to BGR transforms (see CreateWideGamutTransform())
	cmsUInt32Number outFormat = cmsGetTransformOutputFormat(transform);
	int nOutChannels = T_CHANNELS(outFormat) + T_EXTRA(outFormat);
	if (T_BYTES(outFormat) != 1 || (nOutChannels != 3 && nOutChannels != 4))
		return false;
	if (stride == 0)
		stride = width * nchannels;
	unsigned int nOutStride = Helpers::DoPadding(width * nOutChannels, 4);
	cmsDoTransformLineStride(transform, inputBuffer, outputBuffer, width, height, stride, nOutStride, stride * height, nOutStride * height);
	return true;
}

void ICCProfileTransform::DeleteTransform(void* transform)
{
	if (transform != NULL)
		cmsDeleteTransform(transform);
}

void* ICCProfileTransform::CreateLabTransform(PixelFormat format) {
	cmsHTRANSFORM transform = NULL;
	cmsHPROFILE hLabProfile = NULL;
	try {
		hLabProfile = cmsCreateLab4Profile(cmsD50_xyY());
		if (sRGBProfile == NULL) {
			sRGBProfile = cmsCreate_sRGBProfile();
		}
	} catch (...) {}

	if (hLabProfile == NULL || sRGBProfile == NULL)
		return NULL; // Could not create profile

	// Create transform from CIELAB D50 (Photoshop "Lab mode") to sRGB
	cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_COPY_ALPHA;
	cmsUInt32Number inFormat, outFormat;
	switch (format) {
		case FORMAT_Lab:
			inFormat = TYPE_Lab_8;
			outFormat = TYPE_BGR_8;
			break;
		case FORMAT_LabA:
			inFormat = TYPE_LabA_8;
			outFormat = TYPE_BGRA_8;
			break;
		default:
			cmsCloseProfile(hLabProfile);
			return NULL;
	}
	transform = cmsCreateTransform(hLabProfile, inFormat, sRGBProfile, outFormat, INTENT_RELATIVE_COLORIMETRIC, flags);
	cmsCloseProfile(hLabProfile);
	return transform;
}

///////////////////////////////////////////////////////////////////////////////////
// Display color profile
///////////////////////////////////////////////////////////////////////////////////

namespace {

	// Applies the display transform to a strip of a 32 bpp DIB, executed in parallel on the processing thread pool
	class CDisplayTransformRequest : public CProcessingRequest {
	public:
		CDisplayTransformRequest(cmsHTRANSFORM transform, const void* pSource, void* pTarget, CSize size)
			: CProcessingRequest(pSource, size, pTarget, size, CPoint(0, 0), size) {
			Transform = transform;
		}

		virtual bool ProcessStrip(int offsetY, int sizeY) {
			// 32 bpp DIBs have no row padding, so a strip is one contiguous run of pixels
			size_t nOffset = (size_t)offsetY * SourceSize.cx * 4;
			cmsDoTransform(Transform, (const unsigned char*)SourcePixels + nOffset, (unsigned char*)TargetPixels + nOffset, (cmsUInt32Number)SourceSize.cx * sizeY);
			return true;
		}

	private:
		cmsHTRANSFORM Transform;
	};

	// Minimal declarations of the DisplayConfig API (Windows 7+). The SDK only declares them for WINVER >= 0x0601
	// and JPEGView must still start on systems without these functions, so they are loaded dynamically.
	struct JV_DISPLAYCONFIG_PATH_SOURCE_INFO { LUID adapterId; UINT32 id; UINT32 modeInfoIdx; UINT32 statusFlags; };
	struct JV_DISPLAYCONFIG_PATH_TARGET_INFO {
		LUID adapterId; UINT32 id; UINT32 modeInfoIdx; UINT32 outputTechnology; UINT32 rotation; UINT32 scaling;
		UINT32 refreshRateNumerator; UINT32 refreshRateDenominator; UINT32 scanLineOrdering; BOOL targetAvailable; UINT32 statusFlags;
	};
	struct JV_DISPLAYCONFIG_PATH_INFO { JV_DISPLAYCONFIG_PATH_SOURCE_INFO sourceInfo; JV_DISPLAYCONFIG_PATH_TARGET_INFO targetInfo; UINT32 flags; };
	struct JV_DISPLAYCONFIG_DEVICE_INFO_HEADER { UINT32 type; UINT32 size; LUID adapterId; UINT32 id; };
	struct JV_DISPLAYCONFIG_SOURCE_DEVICE_NAME { JV_DISPLAYCONFIG_DEVICE_INFO_HEADER header; WCHAR viewGdiDeviceName[32]; };
	struct JV_DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO { JV_DISPLAYCONFIG_DEVICE_INFO_HEADER header; UINT32 value; UINT32 colorEncoding; UINT32 bitsPerColorChannel; };
	static_assert(sizeof(JV_DISPLAYCONFIG_PATH_INFO) == 72, "DISPLAYCONFIG_PATH_INFO layout mismatch");
	const int JV_DISPLAYCONFIG_MODE_INFO_SIZE = 64; // sizeof(DISPLAYCONFIG_MODE_INFO), modes are not interpreted
	const UINT32 JV_QDC_ONLY_ACTIVE_PATHS = 0x00000002;
	const UINT32 JV_DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME = 1;
	const UINT32 JV_DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO = 9;
	const UINT32 JV_ADVANCED_COLOR_ENABLED = 0x2;

	typedef LONG (WINAPI *GetDisplayConfigBufferSizesFn)(UINT32, UINT32*, UINT32*);
	typedef LONG (WINAPI *QueryDisplayConfigFn)(UINT32, UINT32*, void*, UINT32*, void*, void*);
	typedef LONG (WINAPI *DisplayConfigGetDeviceInfoFn)(JV_DISPLAYCONFIG_DEVICE_INFO_HEADER*);

	// Returns true if Windows itself color manages this monitor (HDR or Windows 11 "Automatically manage color for apps").
	// In this case the desktop compositor already converts sRGB content to the display, an additional
	// transform by JPEGView would apply the correction twice.
	bool IsAdvancedColorActive(LPCTSTR sGdiDeviceName) {
		HMODULE hUser32 = ::GetModuleHandle(_T("user32.dll"));
		if (hUser32 == NULL) return false;
		GetDisplayConfigBufferSizesFn pGetBufferSizes = (GetDisplayConfigBufferSizesFn)::GetProcAddress(hUser32, "GetDisplayConfigBufferSizes");
		QueryDisplayConfigFn pQueryDisplayConfig = (QueryDisplayConfigFn)::GetProcAddress(hUser32, "QueryDisplayConfig");
		DisplayConfigGetDeviceInfoFn pGetDeviceInfo = (DisplayConfigGetDeviceInfoFn)::GetProcAddress(hUser32, "DisplayConfigGetDeviceInfo");
		if (pGetBufferSizes == NULL || pQueryDisplayConfig == NULL || pGetDeviceInfo == NULL) return false;

		std::vector<JV_DISPLAYCONFIG_PATH_INFO> paths;
		std::vector<UINT64> modes; // UINT64 for correct alignment of the mode info structures
		UINT32 nPaths = 0, nModes = 0;
		LONG result;
		do {
			if (pGetBufferSizes(JV_QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) != ERROR_SUCCESS) return false;
			paths.resize(max(nPaths, 1u));
			modes.resize(max(nModes, 1u) * JV_DISPLAYCONFIG_MODE_INFO_SIZE / sizeof(UINT64));
			result = pQueryDisplayConfig(JV_QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data(), &nModes, modes.data(), NULL);
		} while (result == ERROR_INSUFFICIENT_BUFFER);
		if (result != ERROR_SUCCESS) return false;

		CT2CW sDeviceName(sGdiDeviceName);
		for (UINT32 i = 0; i < nPaths; i++) {
			JV_DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName;
			memset(&sourceName, 0, sizeof(sourceName));
			sourceName.header.type = JV_DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
			sourceName.header.size = sizeof(sourceName);
			sourceName.header.adapterId = paths[i].sourceInfo.adapterId;
			sourceName.header.id = paths[i].sourceInfo.id;
			if (pGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS || _wcsicmp(sourceName.viewGdiDeviceName, sDeviceName) != 0) {
				continue;
			}
			JV_DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO colorInfo;
			memset(&colorInfo, 0, sizeof(colorInfo));
			colorInfo.header.type = JV_DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
			colorInfo.header.size = sizeof(colorInfo);
			colorInfo.header.adapterId = paths[i].targetInfo.adapterId;
			colorInfo.header.id = paths[i].targetInfo.id;
			if (pGetDeviceInfo(&colorInfo.header) == ERROR_SUCCESS && (colorInfo.value & JV_ADVANCED_COLOR_ENABLED) != 0) {
				return true;
			}
		}
		return false;
	}

	// WCS functions of mscms.dll, loaded when used
	typedef BOOL (WINAPI *WcsGetUsePerUserProfilesFn)(LPCWSTR, DWORD, PBOOL);
	typedef BOOL (WINAPI *WcsGetDefaultColorProfileSizeFn)(int, LPCWSTR, int, int, DWORD, PDWORD);
	const DWORD JV_CLASS_MONITOR = 0x6D6E7472; // 'mntr'
	const int JV_WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE = 0;
	const int JV_WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER = 1;
	const int JV_CPT_ICC = 0;
	const int JV_CPST_NONE = 4;

	// False if no color profile is assigned to the monitor of this display output in the Windows color management settings
	// (for the current user or system wide, as Windows uses them). GetICMProfile() cannot tell: for a monitor without
	// profile it returns the sRGB profile of Windows ("sRGB Color Space Profile.icm"). True if it cannot be determined.
	bool HasAssignedMonitorProfile(LPCTSTR sGdiDeviceName) {
		HMODULE hMscms = ::LoadLibraryEx(_T("mscms.dll"), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (hMscms == NULL) return true;
		WcsGetUsePerUserProfilesFn pGetUsePerUserProfiles = (WcsGetUsePerUserProfilesFn)::GetProcAddress(hMscms, "WcsGetUsePerUserProfiles");
		WcsGetDefaultColorProfileSizeFn pGetDefaultProfileSize = (WcsGetDefaultColorProfileSizeFn)::GetProcAddress(hMscms, "WcsGetDefaultColorProfileSize");
		bool bMonitorFound = false;
		bool bProfile = false;
		if (pGetUsePerUserProfiles != NULL && pGetDefaultProfileSize != NULL) {
			for (DWORD i = 0; !bProfile; i++) {
				DISPLAY_DEVICE monitor;
				memset(&monitor, 0, sizeof(monitor));
				monitor.cb = sizeof(monitor);
				if (!::EnumDisplayDevices(sGdiDeviceName, i, &monitor, 0)) break;
				if ((monitor.StateFlags & DISPLAY_DEVICE_ACTIVE) == 0) continue;
				bMonitorFound = true;
				// the WCS name of a monitor is the DeviceKey (registry key of its driver)
				BOOL bPerUser = FALSE;
				if (!pGetUsePerUserProfiles(monitor.DeviceKey, JV_CLASS_MONITOR, &bPerUser)) bPerUser = FALSE;
				DWORD nSize = 0;
				bProfile = pGetDefaultProfileSize(bPerUser ? JV_WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER : JV_WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE,
					monitor.DeviceKey, JV_CPT_ICC, JV_CPST_NONE, 0, &nSize) && nSize > sizeof(WCHAR);
			}
		}
		::FreeLibrary(hMscms);
		return bProfile || !bMonitorFound;
	}

	// Gets the file name of the ICC profile assigned to the monitor in the Windows color management settings.
	// False if no profile is assigned (see HasAssignedMonitorProfile()).
	bool GetSystemMonitorProfile(LPCTSTR sGdiDeviceName, CString& sProfilePath) {
		if (!HasAssignedMonitorProfile(sGdiDeviceName)) return false;
		HDC hDC = ::CreateDC(_T("DISPLAY"), sGdiDeviceName, NULL, NULL);
		if (hDC == NULL) return false;
		std::vector<TCHAR> buffer(MAX_PATH + 1);
		DWORD nLen = MAX_PATH;
		BOOL bOk = ::GetICMProfile(hDC, &nLen, buffer.data());
		if (!bOk && nLen > MAX_PATH) {
			buffer.resize(nLen + 1);
			bOk = ::GetICMProfile(hDC, &nLen, buffer.data());
		}
		::DeleteDC(hDC);
		if (!bOk) return false;
		sProfilePath = buffer.data();
		return !sProfilePath.IsEmpty();
	}

	// Reads the profile file (Unicode file names are supported, unlike cmsOpenProfileFromFile())
	bool ReadProfileFile(LPCTSTR sFileName, std::vector<unsigned char>& data) {
		data.clear();
		HANDLE hFile = ::CreateFile(sFileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (hFile == INVALID_HANDLE_VALUE) return false;
		LARGE_INTEGER fileSize;
		if (::GetFileSizeEx(hFile, &fileSize) && fileSize.QuadPart > 128 && fileSize.QuadPart < 64 * 1024 * 1024) {
			data.resize((size_t)fileSize.QuadPart);
			DWORD nRead = 0;
			if (!::ReadFile(hFile, data.data(), (DWORD)data.size(), &nRead, NULL) || nRead != data.size()) {
				data.clear();
			}
		}
		::CloseHandle(hFile);
		return !data.empty();
	}

	// Profile of the image currently being loaded on this thread, see ICCProfileTransform::CaptureProfile()
	thread_local ICCProfilePtr t_capturedProfile;
	// Color source of the image currently being loaded on this thread, see ICCProfileTransform::SetColorSource()
	thread_local ICCProfileTransform::CColorSource t_colorSource;

	CString GetProfileDisplayName(cmsHPROFILE hProfile, const CString& sPath) {
		wchar_t description[256] = { 0 };
		if (cmsGetProfileInfo(hProfile, cmsInfoDescription, "en", "US", description, sizeof(description)) > 0 /* size in bytes */ && description[0] != 0) {
			return CString(description);
		}
		return sPath.Mid(sPath.ReverseFind(_T('\\')) + 1);
	}

	// Creates a matrix/shaper RGB profile and returns it serialized as ICC profile, empty on failure.
	// Takes ownership of curve.
	std::vector<unsigned char> CreateRGBProfileData(const cmsCIExyY& whitePoint, const cmsCIExyYTRIPLE& primaries, cmsToneCurve* curve, const wchar_t* sDescription) {
		std::vector<unsigned char> data;
		if (curve == NULL) {
			return data;
		}
		cmsToneCurve* curves[3] = { curve, curve, curve };
		cmsHPROFILE hProfile = cmsCreateRGBProfile(&whitePoint, &primaries, curves);
		cmsFreeToneCurve(curve);
		if (hProfile == NULL) {
			return data;
		}
		cmsMLU* pDescription = cmsMLUalloc(NULL, 1);
		if (pDescription != NULL) {
			cmsMLUsetWide(pDescription, "en", "US", sDescription);
			cmsWriteTag(hProfile, cmsSigProfileDescriptionTag, pDescription);
			cmsMLUfree(pDescription);
		}
		cmsUInt32Number nSize = 0;
		if (cmsSaveProfileToMem(hProfile, NULL, &nSize) && nSize > 128) {
			data.resize(nSize);
			if (!cmsSaveProfileToMem(hProfile, data.data(), &nSize)) {
				data.clear();
			}
		}
		cmsCloseProfile(hProfile);
		return data;
	}

	cmsToneCurve* CreateSRGBToneCurve() {
		const cmsFloat64Number params[5] = { 2.4, 1.0 / 1.055, 0.055 / 1.055, 1.0 / 12.92, 0.04045 };
		return cmsBuildParametricToneCurve(NULL, 4, params);
	}

	cmsToneCurve* CreateGammaToneCurve(double dGamma) {
		const cmsFloat64Number params[1] = { dGamma };
		return cmsBuildParametricToneCurve(NULL, 1, params);
	}

	const cmsCIExyY cD65 = { 0.3127, 0.3290, 1.0 };

	// Working space for CMYK and Lab images (see ICCProfileTransform::CreateWideGamutTransform()): Rec. 2020 primaries,
	// that contain the gamut of print processes and practically all real surface colors, with the sRGB tone curve
	// to keep 8 bit quantization steps small. Created once, the same pointer is shared by all images using it.
	ICCProfilePtr GetWideGamutProfile() {
		static const ICCProfilePtr s_profile = []() -> ICCProfilePtr {
			try {
				const cmsCIExyYTRIPLE rec2020 = { { 0.708, 0.292, 1.0 }, { 0.170, 0.797, 1.0 }, { 0.131, 0.046, 1.0 } };
				std::vector<unsigned char> data = CreateRGBProfileData(cD65, rec2020, CreateSRGBToneCurve(), L"JPEGView working space (Rec. 2020 primaries, sRGB tone curve)");
				if (!data.empty()) {
					return std::make_shared<const std::vector<unsigned char>>(std::move(data));
				}
			} catch (...) {} // lcms2.dll not found
			return ICCProfilePtr();
		}();
		return s_profile;
	}

	// Linear working space of the 32 bit float copies of the pixels (see ICCProfileTransform::GetLinearWorkingProfile()):
	// Rec. 2020 primaries, D65, linear tone curve
	ICCProfilePtr GetLinearProfile() {
		static const ICCProfilePtr s_profile = []() -> ICCProfilePtr {
			try {
				const cmsCIExyYTRIPLE rec2020 = { { 0.708, 0.292, 1.0 }, { 0.170, 0.797, 1.0 }, { 0.131, 0.046, 1.0 } };
				std::vector<unsigned char> data = CreateRGBProfileData(cD65, rec2020, CreateGammaToneCurve(1.0), L"JPEGView linear working space (Rec. 2020 primaries, linear)");
				if (!data.empty()) {
					return std::make_shared<const std::vector<unsigned char>>(std::move(data));
				}
			} catch (...) {} // lcms2.dll not found
			return ICCProfilePtr();
		}();
		return s_profile;
	}

	// True if the tone curve gives the same linear values as the sRGB tone curve for all 8 bit input values, within
	// one step of the 12 bit scale of the linear values the resampling code works with (see CToneCurveLUT)
	bool IsSRGBToneCurve(const cmsToneCurve* curve) {
		for (int i = 0; i < 256; i++) {
			double v = i / 255.0;
			double dSRGB = (v <= 0.04045) ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
			if (fabs(cmsEvalToneCurveFloat(curve, (cmsFloat32Number)v) - dSRGB) > 1.0 / 4095) {
				return false;
			}
		}
		return true;
	}

	// Checks if the profile is a matrix/TRC RGB profile (colorants and one tone curve per channel, no lookup tables).
	// Returns 0 if not, 1 if all its tone curves are the sRGB tone curve, 2 if one of them differs from the sRGB tone curve.
	int GetMatrixShaperToneCurveType(cmsHPROFILE hProfile) {
		if (cmsGetColorSpace(hProfile) != cmsSigRgbData || !cmsIsMatrixShaper(hProfile)) {
			return 0;
		}
		// lcms uses the lookup tables instead of the matrix if the profile has both, they may describe other colors
		if (cmsIsTag(hProfile, cmsSigAToB0Tag) || cmsIsTag(hProfile, cmsSigAToB1Tag) || cmsIsTag(hProfile, cmsSigAToB2Tag) ||
			cmsIsTag(hProfile, cmsSigDToB0Tag) || cmsIsTag(hProfile, cmsSigDToB1Tag) || cmsIsTag(hProfile, cmsSigDToB2Tag)) {
			return 0;
		}
		const cmsTagSignature trcs[3] = { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag };
		int nType = 1;
		for (int i = 0; i < 3; i++) {
			const cmsToneCurve* curve = (const cmsToneCurve*)cmsReadTag(hProfile, trcs[i]);
			if (curve == NULL) {
				return 0;
			}
			if (!IsSRGBToneCurve(curve)) {
				nType = 2;
			}
		}
		return nType;
	}


	// Creates a matrix/TRC profile with the colorants, white point, chromatic adaptation, version and device class of
	// the given matrix/TRC profile, but with the given tone curve (takes ownership of curve) for all channels. So it has
	// the same gamut, only the encoding differs. sSuffix is appended to the description.
	// Returns the profile (to be closed by the caller), NULL on failure. It is not saved as ICC data: that would round
	// the colorants to s15Fixed16 numbers, which changes the colors of profiles created in memory (the sRGB profile of
	// lcms2 for images without embedded profile): near-zero display channels of saturated colors by up to 2 levels, as
	// display tone curves are steep near black. Colorants read from ICC data are already s15Fixed16 numbers.
	cmsHPROFILE CreateToneCurveVariant(cmsHPROFILE hProfile, cmsToneCurve* curve, LPCTSTR sSuffix) {
		cmsHPROFILE hNew = cmsCreateProfilePlaceholder(NULL);
		if (curve != NULL && hNew != NULL) {
			cmsSetProfileVersion(hNew, cmsGetProfileVersion(hProfile));
			cmsSetDeviceClass(hNew, cmsGetDeviceClass(hProfile));
			cmsSetColorSpace(hNew, cmsSigRgbData);
			cmsSetPCS(hNew, cmsSigXYZData);
			cmsSetHeaderRenderingIntent(hNew, INTENT_RELATIVE_COLORIMETRIC);
			bool bOk = true;
			const cmsTagSignature colorants[3] = { cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag };
			const cmsTagSignature trcs[3] = { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag };
			for (int i = 0; i < 3 && bOk; i++) {
				void* pColorant = cmsReadTag(hProfile, colorants[i]);
				bOk = pColorant != NULL && cmsWriteTag(hNew, colorants[i], pColorant) && cmsWriteTag(hNew, trcs[i], curve);
			}
			void* pWhitePoint = cmsReadTag(hProfile, cmsSigMediaWhitePointTag);
			if (bOk) {
				bOk = cmsWriteTag(hNew, cmsSigMediaWhitePointTag, (pWhitePoint != NULL) ? pWhitePoint : (void*)cmsD50_XYZ());
			}
			void* pAdaptation = cmsReadTag(hProfile, cmsSigChromaticAdaptationTag);
			if (bOk && pAdaptation != NULL) {
				bOk = cmsWriteTag(hNew, cmsSigChromaticAdaptationTag, pAdaptation);
			}
			if (bOk) {
				CString sDescription = GetProfileDisplayName(hProfile, CString());
				sDescription += sSuffix;
				cmsMLU* pDescription = cmsMLUalloc(NULL, 1);
				if (pDescription != NULL) {
					cmsMLUsetWide(pDescription, "en", "US", CT2CW(sDescription));
					cmsWriteTag(hNew, cmsSigProfileDescriptionTag, pDescription);
					cmsMLUfree(pDescription);
				}
			}
			if (!bOk) {
				cmsCloseProfile(hNew);
				hNew = NULL;
			}
		} else if (hNew != NULL) {
			cmsCloseProfile(hNew);
			hNew = NULL;
		}
		if (curve != NULL) cmsFreeToneCurve(curve);
		return hNew;
	}

	inline float Clamp01(float f) {
		return (f > 0.0f) ? ((f < 1.0f) ? f : 1.0f) : 0.0f; // also NaN -> 0
	}

	// Builds the tables of the resampling filter (see CToneCurveLUT) from the tone curves of a matrix/TRC profile whose
	// curves differ from the sRGB tone curve. Returns NULL for other profiles or if the tables cannot be built.
	ToneCurveLUTPtr CreateToneCurveLUT(cmsHPROFILE hProfile) {
		if (GetMatrixShaperToneCurveType(hProfile) != 2) {
			return ToneCurveLUTPtr();
		}
		std::shared_ptr<CToneCurveLUT> lut = std::make_shared<CToneCurveLUT>();
		const cmsTagSignature trcs[3] = { cmsSigBlueTRCTag, cmsSigGreenTRCTag, cmsSigRedTRCTag }; // order of the DIB channels
		for (int c = 0; c < 3; c++) {
			const cmsToneCurve* curve = (const cmsToneCurve*)cmsReadTag(hProfile, trcs[c]);
			cmsToneCurve* reversed = (curve == NULL) ? NULL : cmsReverseToneCurve(curve);
			if (reversed == NULL) {
				return ToneCurveLUTPtr();
			}
			// 8 bit -> linear: not rounded, the filter works in floating point
			for (int i = 0; i < 256; i++) {
				lut->ToLinear[c][i] = Clamp01(cmsEvalToneCurveFloat(curve, i / 255.0f)) * 4095.0f;
			}
			// linear (12 bit steps) -> 8 bit: rounded to the nearest 8 bit value of the inverse curve
			for (int i = 0; i < 4096; i++) {
				lut->FromLinear[c][i] = (unsigned int)(Clamp01(cmsEvalToneCurveFloat(reversed, i / 4095.0f)) * 255.0f + 0.5f);
			}
			// 16 bit -> linear, for the 16 bit copy of the pixels (only needed if such copies are kept)
			if (ICCProfileTransform::KeepPrecisePixels()) {
				lut->ToLinear16[c].resize(65536);
				for (int i = 0; i < 65536; i++) {
					lut->ToLinear16[c][i] = Clamp01(cmsEvalToneCurveFloat(curve, i / 65535.0f)) * 4095.0f;
				}
			}
			cmsFreeToneCurve(reversed);
		}
		return lut;
	}

	// Cache for ICCProfileTransform::GetToneCurveLUT(), so that the frames of an animation and images with the same
	// profile share the tables. The last entry is the most recently used one.
	std::mutex s_toneCurveCacheMutex;
	std::vector<std::pair<ICCProfilePtr, ToneCurveLUTPtr>> s_toneCurveCache; // profile -> tables, NULL if not needed
	const size_t TONE_CURVE_CACHE_SIZE = 8;

	// Gray profiles: all decoders deliver the pixels of grayscale images as RGB with R = G = B. An RGB profile with the
	// tone curve of the gray profile on all channels and primaries whose sum is the white point converts these pixels
	// exactly like the gray profile converts the gray values. So images with a gray profile are handled like images with
	// an RGB profile: kept with the image, converted to sRGB or to the display, resampled with their tone curve.
	// Gray profiles with lookup tables (AToB tags) are not handled. Cached, so that the frames of an animation and
	// images with the same gray profile get the same RGB profile.
	std::mutex s_grayCacheMutex;
	std::vector<std::pair<std::vector<unsigned char>, ICCProfilePtr>> s_grayCache; // gray profile -> RGB profile, empty if not usable
	const size_t GRAY_CACHE_SIZE = 4;

	ICCProfilePtr GetRGBEquivalentOfGrayProfile(const void* profile, unsigned int size) {
		const unsigned char* pBytes = (const unsigned char*)profile;
		if (pBytes == NULL || size < 128 || memcmp(pBytes + 16, "GRAY", 4) != 0) { // data color space in the header
			return ICCProfilePtr();
		}
		{
			std::lock_guard<std::mutex> lock(s_grayCacheMutex);
			for (size_t i = 0; i < s_grayCache.size(); i++) {
				if (s_grayCache[i].first.size() == size && memcmp(s_grayCache[i].first.data(), pBytes, size) == 0) {
					return s_grayCache[i].second;
				}
			}
		}
		ICCProfilePtr rgbProfile;
		try {
			cmsHPROFILE hGray = cmsOpenProfileFromMem(profile, size);
			if (hGray != NULL) {
				bool bLookupTables = cmsIsTag(hGray, cmsSigAToB0Tag) || cmsIsTag(hGray, cmsSigAToB1Tag) || cmsIsTag(hGray, cmsSigAToB2Tag);
				const cmsToneCurve* curve = (cmsGetColorSpace(hGray) == cmsSigGrayData && !bLookupTables) ?
					(const cmsToneCurve*)cmsReadTag(hGray, cmsSigGrayTRCTag) : NULL;
				if (curve != NULL) {
					const cmsCIExyYTRIPLE srgbPrimaries = { { 0.64, 0.33, 1.0 }, { 0.30, 0.60, 1.0 }, { 0.15, 0.06, 1.0 } };
					CString sDescription = GetProfileDisplayName(hGray, CString()) + _T(" (gray profile as RGB)");
					std::vector<unsigned char> data = CreateRGBProfileData(cD65, srgbPrimaries, cmsDupToneCurve(curve), CT2CW(sDescription));
					if (!data.empty()) {
						rgbProfile = std::make_shared<const std::vector<unsigned char>>(std::move(data));
					}
				}
				cmsCloseProfile(hGray);
			}
		} catch (...) {
			rgbProfile.reset(); // lcms2.dll not found
		}
		std::lock_guard<std::mutex> lock(s_grayCacheMutex);
		if (s_grayCache.size() >= GRAY_CACHE_SIZE) {
			s_grayCache.erase(s_grayCache.begin());
		}
		s_grayCache.push_back(std::make_pair(std::vector<unsigned char>(pBytes, pBytes + size), rgbProfile));
		return rgbProfile;
	}
}

///////////////////////////////////////////////////////////////////////////////////
// Embedded profiles kept with the image (not converted to sRGB when loading)
///////////////////////////////////////////////////////////////////////////////////

bool ICCProfileTransform::KeepEmbeddedColorSpace() {
	static volatile int s_nKeep = -1; // evaluated once, the settings do not change at runtime
	if (s_nKeep < 0) {
		// Also with DisplayColorProfile=false (display treated as sRGB): the images are then converted to sRGB when
		// painted, or by the resampler in floating point (PreciseDisplayColors=true) as on a monitor with a profile
		bool bKeep = CSettingsProvider::This().UseImageColorProfiles() && IsAvailable();
		s_nKeep = bKeep ? 1 : 0;
	}
	return s_nKeep == 1;
}

void ICCProfileTransform::ResetCapturedProfile() {
	t_capturedProfile.reset();
	t_colorSource = CColorSource();
}

void ICCProfileTransform::SetColorSource(EColorSource eSource, const CString& sProfileName, const CString& sDetails) {
	t_colorSource.Source = eSource;
	t_colorSource.ProfileName = sProfileName;
	t_colorSource.Details = sDetails;
}

ICCProfileTransform::CColorSource ICCProfileTransform::GetColorSource() {
	return t_colorSource;
}

ICCProfilePtr ICCProfileTransform::GetCapturedProfile() {
	return t_capturedProfile;
}

void ICCProfileTransform::SetCapturedProfile(const ICCProfilePtr& profile) {
	t_capturedProfile = profile;
}

bool ICCProfileTransform::CaptureProfile(const void* profile, unsigned int size) {
	if (!KeepEmbeddedColorSpace() || profile == NULL || size < 128) {
		return false;
	}
	ICCProfilePtr rgbEquivalent = GetRGBEquivalentOfGrayProfile(profile, size); // gray profiles are kept as RGB profiles
	if (rgbEquivalent != NULL) {
		profile = rgbEquivalent->data();
		size = (unsigned int)rgbEquivalent->size();
	}
	bool bCapture = false;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile, size);
		if (hProfile != NULL) {
			// all RGB profiles, sRGB profiles too: they are applied like other profiles
			bCapture = cmsGetColorSpace(hProfile) == cmsSigRgbData;
			if (bCapture) {
				// make sure lcms can use the profile, else convert as before (or show unconverted)
				cmsHPROFILE hSRGB = cmsCreate_sRGBProfile();
				cmsHTRANSFORM hTest = (hSRGB == NULL) ? NULL : cmsCreateTransform(hProfile, TYPE_BGRA_8, hSRGB, TYPE_BGRA_8, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
				bCapture = hTest != NULL;
				if (hTest != NULL) cmsDeleteTransform(hTest);
				if (hSRGB != NULL) cmsCloseProfile(hSRGB);
			}
			cmsCloseProfile(hProfile);
		}
	} catch (...) {
		bCapture = false;
	}
	if (bCapture) {
		const unsigned char* pBytes = (const unsigned char*)profile;
		t_capturedProfile = std::make_shared<const std::vector<unsigned char>>(pBytes, pBytes + size);
	}
	// Color source for the About dialog, unless the decoder set another one (e.g. nclx, the profile is generated)
	if (t_colorSource.Source == COLOR_SOURCE_NONE && bCapture) {
		SetColorSource(COLOR_SOURCE_ICC);
	}
	return bCapture;
}

bool ICCProfileTransform::IsRGBProfile(const void* profile, unsigned int size) {
	if (profile == NULL || size < 128) return false;
	bool bRGB = false;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile, size);
		if (hProfile != NULL) {
			bRGB = cmsGetColorSpace(hProfile) == cmsSigRgbData;
			cmsCloseProfile(hProfile);
		}
		if (!bRGB) {
			bRGB = GetRGBEquivalentOfGrayProfile(profile, size) != NULL; // gray profiles handled as RGB profiles
		}
	} catch (...) {}
	return bRGB;
}

bool ICCProfileTransform::IsAvailable() {
	static volatile int s_nAvailable = -1; // lcms2.dll is checked once
	if (s_nAvailable < 0) {
		bool bAvailable = false;
		try {
			cmsHPROFILE hTest = cmsCreate_sRGBProfile();
			bAvailable = hTest != NULL;
			if (hTest != NULL) cmsCloseProfile(hTest);
		} catch (...) {
			bAvailable = false;
		}
		s_nAvailable = bAvailable ? 1 : 0;
	}
	return s_nAvailable == 1;
}

bool ICCProfileTransform::ConvertToSRGB(const ICCProfilePtr& profile, void* pixels, int width, int height, int bytesPerPixel) {
	if (profile == NULL || profile->empty() || pixels == NULL || width <= 0 || height <= 0 || (bytesPerPixel != 3 && bytesPerPixel != 4)) {
		return false;
	}
	bool bOk = false;
	try {
		cmsHPROFILE hIn = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
		cmsHPROFILE hOut = cmsCreate_sRGBProfile();
		if (hIn != NULL && hOut != NULL) {
			cmsUInt32Number format = (bytesPerPixel == 4) ? TYPE_BGRA_8 : TYPE_BGR_8;
			cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | ((bytesPerPixel == 4) ? cmsFLAGS_COPY_ALPHA : 0);
			cmsHTRANSFORM transform = cmsCreateTransform(hIn, format, hOut, format, INTENT_RELATIVE_COLORIMETRIC, flags);
			if (transform != NULL) {
				cmsUInt32Number stride = (bytesPerPixel == 4) ? width * 4 : Helpers::DoPadding(width * 3, 4);
				cmsDoTransformLineStride(transform, pixels, pixels, width, height, stride, stride, stride * height, stride * height);
				cmsDeleteTransform(transform);
				bOk = true;
			}
		}
		if (hIn != NULL) cmsCloseProfile(hIn);
		if (hOut != NULL) cmsCloseProfile(hOut);
	} catch (...) {}
	return bOk;
}

ToneCurveLUTPtr ICCProfileTransform::GetToneCurveLUT(const ICCProfilePtr& profile) {
	if (profile == NULL || profile->empty()) {
		return ToneCurveLUTPtr();
	}
	{
		std::lock_guard<std::mutex> lock(s_toneCurveCacheMutex);
		for (size_t i = 0; i < s_toneCurveCache.size(); i++) {
			if (s_toneCurveCache[i].first == profile || *s_toneCurveCache[i].first == *profile) {
				std::pair<ICCProfilePtr, ToneCurveLUTPtr> entry = s_toneCurveCache[i];
				s_toneCurveCache.erase(s_toneCurveCache.begin() + i);
				s_toneCurveCache.push_back(entry);
				return entry.second;
			}
		}
	}
	ToneCurveLUTPtr lut;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
		if (hProfile != NULL) {
			lut = CreateToneCurveLUT(hProfile);
			cmsCloseProfile(hProfile);
		}
	} catch (...) {
		lut.reset();
	}
	std::lock_guard<std::mutex> lock(s_toneCurveCacheMutex);
	if (s_toneCurveCache.size() >= TONE_CURVE_CACHE_SIZE) {
		s_toneCurveCache.erase(s_toneCurveCache.begin());
	}
	s_toneCurveCache.push_back(std::make_pair(profile, lut));
	return lut;
}

std::vector<unsigned char> ICCProfileTransform::CreateProfileFromChromaticities(double dWhiteX, double dWhiteY, double dRedX, double dRedY,
	double dGreenX, double dGreenY, double dBlueX, double dBlueY, double dGamma, const wchar_t* sDescription) {
	std::vector<unsigned char> data;
	try {
		const cmsCIExyY whitePoint = { dWhiteX, dWhiteY, 1.0 };
		const cmsCIExyYTRIPLE primaries = { { dRedX, dRedY, 1.0 }, { dGreenX, dGreenY, 1.0 }, { dBlueX, dBlueY, 1.0 } };
		data = CreateRGBProfileData(whitePoint, primaries, (dGamma > 0.0) ? CreateGammaToneCurve(dGamma) : CreateSRGBToneCurve(), sDescription);
	} catch (...) {
		data.clear(); // lcms2.dll not found
	}
	return data;
}

ICCProfilePtr ICCProfileTransform::GetAdobeRGBProfile() {
	static const ICCProfilePtr s_profile = []() -> ICCProfilePtr {
		try {
			// Adobe RGB (1998): primaries and D65 white point of the specification, gamma 563/256 (2.19921875)
			const cmsCIExyYTRIPLE adobeRGB = { { 0.6400, 0.3300, 1.0 }, { 0.2100, 0.7100, 1.0 }, { 0.1500, 0.0600, 1.0 } };
			std::vector<unsigned char> data = CreateRGBProfileData(cD65, adobeRGB, CreateGammaToneCurve(563.0 / 256.0),
				L"Adobe RGB (1998) compatible (from EXIF color space)");
			if (!data.empty()) {
				return std::make_shared<const std::vector<unsigned char>>(std::move(data));
			}
		} catch (...) {} // lcms2.dll not found
		return ICCProfilePtr();
	}();
	return s_profile;
}

CString ICCProfileTransform::GetProfileName(const void* profile, unsigned int size) {
	CString sName;
	if (profile == NULL || size < 128) return sName;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile, size);
		if (hProfile != NULL) {
			sName = GetProfileDisplayName(hProfile, CString());
			cmsCloseProfile(hProfile);
		}
	} catch (...) {}
	return sName;
}

ICCProfileTransform::EProfileModel ICCProfileTransform::GetProfileModel(const ICCProfilePtr& profile) {
	EProfileModel eModel = PROFILE_MODEL_NONE;
	if (profile == NULL || profile->empty()) return eModel;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
		if (hProfile != NULL) {
			switch (GetMatrixShaperToneCurveType(hProfile)) {
				case 1: eModel = PROFILE_MODEL_MATRIX_SRGB_CURVE; break;
				case 2: eModel = PROFILE_MODEL_MATRIX_OTHER_CURVE; break;
				default: eModel = PROFILE_MODEL_LUT; break;
			}
			cmsCloseProfile(hProfile);
		}
	} catch (...) {}
	return eModel;
}

CString ICCProfileTransform::GetProfileName(const ICCProfilePtr& profile) {
	CString sName;
	if (profile == NULL || profile->empty()) return sName;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
		if (hProfile != NULL) {
			sName = GetProfileDisplayName(hProfile, CString());
			cmsCloseProfile(hProfile);
		}
	} catch (...) {}
	return sName;
}

bool ICCProfileTransform::IsCMYKProfile(const void* profile, unsigned int size) {
	if (profile == NULL || size < 128) return false;
	bool bCMYK = false;
	try {
		cmsHPROFILE hProfile = cmsOpenProfileFromMem(profile, size);
		if (hProfile != NULL) {
			bCMYK = cmsGetColorSpace(hProfile) == cmsSigCmykData;
			cmsCloseProfile(hProfile);
		}
	} catch (...) {}
	return bCMYK;
}

namespace {
	// Output of CreateToRGBTransform(): B, G, R (B, G, R, A for FORMAT_LabA) with 8 bit, or for the high precision copy
	// of the pixels (see ICCProfileTransform::DoPreciseWideGamutTransform()) with 16 bit or 32 bit float
	enum EToRGBOutput { TO_RGB_8_BIT, TO_RGB_16_BIT, TO_RGB_FLOAT };

	// Transform from CMYK (embedded profile) or Lab to BGR(A) in the RGB profile outProfile, sRGB if empty
	// (see ICCProfileTransform::CreateWideGamutTransform())
	cmsHTRANSFORM CreateToRGBTransform(const void* profile, unsigned int size, ICCProfileTransform::PixelFormat format, const ICCProfilePtr& outProfile,
		EToRGBOutput eOutput = TO_RGB_8_BIT) {
		cmsHTRANSFORM transform = NULL;
		try {
			cmsUInt32Number inFormat, outFormat;
			cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION;
			cmsHPROFILE hIn = NULL;
			switch (format) {
				case ICCProfileTransform::FORMAT_CMYK:
				case ICCProfileTransform::FORMAT_CMYK_INVERTED:
				case ICCProfileTransform::FORMAT_CMYK_16:
					if (profile == NULL || size < 128) return NULL;
					hIn = cmsOpenProfileFromMem(profile, size);
					if (hIn != NULL && cmsGetColorSpace(hIn) != cmsSigCmykData) {
						cmsCloseProfile(hIn);
						return NULL;
					}
					inFormat = (format == ICCProfileTransform::FORMAT_CMYK) ? TYPE_CMYK_8 :
						(format == ICCProfileTransform::FORMAT_CMYK_16) ? TYPE_CMYK_16 : TYPE_CMYK_8_REV;
					outFormat = TYPE_BGR_8;
					break;
				case ICCProfileTransform::FORMAT_Lab:
					hIn = cmsCreateLab4Profile(cmsD50_xyY());
					inFormat = TYPE_Lab_8;
					outFormat = TYPE_BGR_8;
					break;
				case ICCProfileTransform::FORMAT_LabA:
					hIn = cmsCreateLab4Profile(cmsD50_xyY());
					inFormat = TYPE_LabA_8;
					outFormat = TYPE_BGRA_8;
					flags |= cmsFLAGS_COPY_ALPHA;
					break;
				default:
					return NULL;
			}
			if (eOutput != TO_RGB_8_BIT) {
				// cmsFLAGS_NOCACHE: used on several threads in parallel. cmsFLAGS_NOOPTIMIZE: every pixel is evaluated
				// with the profiles instead of interpolated in a precalculated table, whose error would show with the
				// precision of the output (CMYK test image: 2% instead of 22% of the colors 1 or more levels off in sRGB,
				// 43% with cmsFLAGS_HIGHRESPRECALC). About 5 to 8 times slower per pixel, but done in parallel.
				// With float output lcms2 never uses such a table (its optimizations skip float transforms), and the
				// values outside of 0..1 are kept.
				// Lab with alpha: the alpha channel is copied (cmsFLAGS_COPY_ALPHA, 8 bit to 16 bit, or to float 0..1)
				const bool bAlpha = format == ICCProfileTransform::FORMAT_LabA;
				if (eOutput == TO_RGB_FLOAT) {
					outFormat = bAlpha ? TYPE_BGRA_FLT : TYPE_BGR_FLT;
				} else {
					outFormat = bAlpha ? TYPE_BGRA_16 : TYPE_BGR_16;
				}
				flags |= cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE;
			}
			cmsHPROFILE hOut = (outProfile == NULL) ? cmsCreate_sRGBProfile() :
				cmsOpenProfileFromMem(outProfile->data(), (cmsUInt32Number)outProfile->size());
			if (hIn != NULL && hOut != NULL) {
				transform = cmsCreateTransform(hIn, inFormat, hOut, outFormat, INTENT_RELATIVE_COLORIMETRIC, flags);
			}
			if (hIn != NULL) cmsCloseProfile(hIn);
			if (hOut != NULL) cmsCloseProfile(hOut);
		} catch (...) {
			transform = NULL;
		}
		return transform;
	}
}

void* ICCProfileTransform::CreateCMYKToSRGBTransform(const void* profile, unsigned int size, PixelFormat format) {
	if (format != FORMAT_CMYK && format != FORMAT_CMYK_INVERTED) {
		return NULL;
	}
	return CreateToRGBTransform(profile, size, format, ICCProfilePtr());
}

void* ICCProfileTransform::CreateWideGamutTransform(const void* profile, unsigned int size, PixelFormat format) {
	if (!KeepEmbeddedColorSpace()) {
		return NULL;
	}
	ICCProfilePtr wideGamutProfile = GetWideGamutProfile();
	return (wideGamutProfile == NULL) ? NULL : CreateToRGBTransform(profile, size, format, wideGamutProfile);
}

bool ICCProfileTransform::KeepPrecisePixels() {
	static volatile int s_nKeep = -1; // evaluated once, the settings do not change at runtime
	if (s_nKeep < 0) {
		s_nKeep = (KeepEmbeddedColorSpace() && CSettingsProvider::This().PreciseDisplayColors()) ? 1 : 0;
	}
	return s_nKeep == 1;
}

bool ICCProfileTransform::UseLinearFloatWorkingSpace() {
	static volatile int s_nUse = -1; // evaluated once, the settings do not change at runtime
	if (s_nUse < 0) {
		s_nUse = (KeepPrecisePixels() && CSettingsProvider::This().LinearFloatWorkingSpace()) ? 1 : 0;
	}
	return s_nUse == 1;
}

void* ICCProfileTransform::DoPreciseWideGamutTransform(const void* profile, unsigned int size, PixelFormat format,
	const void* inputBuffer, void* outputBuffer, unsigned int width, unsigned int height, unsigned int stride) {
	if (!KeepPrecisePixels() || inputBuffer == NULL || width == 0 || height == 0 ||
		(format != FORMAT_CMYK && format != FORMAT_CMYK_INVERTED && format != FORMAT_CMYK_16 && format != FORMAT_Lab && format != FORMAT_LabA) ||
		((outputBuffer == NULL) != (format == FORMAT_LabA))) {
		return NULL;
	}
	// Float: to the linear working space, the 8 bit pixels are encoded with the sRGB tone curve of the wide gamut working
	// space, which has the same primaries. 16 bit: to the wide gamut working space.
	const bool bFloat = UseLinearFloatWorkingSpace();
	ICCProfilePtr outProfile = bFloat ? GetLinearProfile() : GetWideGamutProfile();
	if (outProfile == NULL) {
		return NULL;
	}
	// lcms2 has no float transform from inverted 8 bit CMYK (TYPE_CMYK_8_REV, creating it fails): the values are inverted
	// below, in pieces of lines, and converted as FORMAT_CMYK
	const bool bInvertCMYK = bFloat && format == FORMAT_CMYK_INVERTED;
	cmsHTRANSFORM transform = CreateToRGBTransform(profile, size, bInvertCMYK ? FORMAT_CMYK : format, outProfile, bFloat ? TO_RGB_FLOAT : TO_RGB_16_BIT);
	if (transform == NULL) {
		return NULL;
	}
	// B, G, R, or B, G, R, A for Lab with alpha: float with 12 or 16 bytes per pixel (no padding needed), 16 bit with
	// 6 bytes per pixel (lines padded to 4 bytes) or 8 bytes per pixel
	const bool bAlpha = format == FORMAT_LabA;
	const size_t nPreciseStride = bFloat ? (size_t)width * (bAlpha ? 16 : 12) :
		(bAlpha ? (size_t)width * 8 : (size_t)Helpers::DoPadding(width * 6, 4));
	uint8* pPrecise = new(std::nothrow) uint8[nPreciseStride * height];
	if (pPrecise != NULL) {
		if (!bFloat) {
			memset(pPrecise, 0, nPreciseStride * height); // padding
		}
		if (stride == 0) {
			stride = width * ((format == FORMAT_Lab) ? 3 : (format == FORMAT_CMYK_16) ? 8 : 4);
		}
		// in parallel, in ranges of lines
		const uint8* pInput = (const uint8*)inputBuffer;
		CBasicProcessing::ProcessInParallel(width, height, [=](int nFirstLine, int nEndLine) {
			if (!bInvertCMYK) {
				cmsDoTransformLineStride(transform, pInput + (size_t)nFirstLine * stride, pPrecise + (size_t)nFirstLine * nPreciseStride,
					width, nEndLine - nFirstLine, stride, (cmsUInt32Number)nPreciseStride, 0, 0);
				return;
			}
			const unsigned int PIECE = 1024; // pixels
			uint8 cmyk[4 * PIECE];
			for (int y = nFirstLine; y < nEndLine; y++) {
				const uint8* pLine = pInput + (size_t)y * stride;
				uint8* pOutLine = pPrecise + (size_t)y * nPreciseStride;
				for (unsigned int x = 0; x < width; x += PIECE) {
					unsigned int n = (width - x < PIECE) ? width - x : PIECE;
					for (unsigned int i = 0; i < 4 * n; i++) {
						cmyk[i] = (uint8)(255 - pLine[4 * (size_t)x + i]);
					}
					cmsDoTransform(transform, cmyk, pOutLine + (size_t)x * 12, n);
				}
			}
		});
		if (outputBuffer != NULL) {
			if (bFloat) {
				CBasicProcessing::ConvertLinearFloatTo8Bit(width, height, pPrecise, outputBuffer, false);
			} else {
				CBasicProcessing::Convert48bppTo8Bit(width, height, pPrecise, outputBuffer, 3);
			}
		}
	}
	cmsDeleteTransform(transform);
	return pPrecise;
}

ICCProfilePtr ICCProfileTransform::GetLinearWorkingProfile() {
	return GetLinearProfile();
}

ICCProfilePtr ICCProfileTransform::GetWideGamutWorkingProfile() {
	return GetWideGamutProfile();
}

bool ICCProfileTransform::NeedsWorkingSpaceConversion(const ICCProfilePtr& profile) {
	if (!KeepPrecisePixels() || profile == NULL || profile->empty()) {
		return false;
	}
	switch (GetProfileModel(profile)) {
		case PROFILE_MODEL_LUT:
			return true;
		case PROFILE_MODEL_MATRIX_OTHER_CURVE:
			return GetToneCurveLUT(profile) == NULL; // the tone curves cannot be inverted
		default:
			return false;
	}
}

void* ICCProfileTransform::ConvertToWorkingSpace(const ICCProfilePtr& profile, const void* pixels, int width, int height, int nBytesPerPixel, bool bLinearFloat) {
	ICCProfilePtr workingProfile = bLinearFloat ? GetLinearProfile() : GetWideGamutProfile();
	if (profile == NULL || profile->empty() || workingProfile == NULL || pixels == NULL || width <= 0 || height <= 0 ||
		(nBytesPerPixel != 3 && nBytesPerPixel != 4 && nBytesPerPixel != 6)) {
		return NULL;
	}
	uint8* pResult = NULL;
	try {
		cmsHPROFILE hIn = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
		cmsHPROFILE hOut = cmsOpenProfileFromMem(workingProfile->data(), (cmsUInt32Number)workingProfile->size());
		cmsHTRANSFORM transform = NULL;
		if (hIn != NULL && hOut != NULL) {
			// Same intent and black point compensation as the conversion to the display. cmsFLAGS_NOCACHE: used on several
			// threads in parallel. cmsFLAGS_NOOPTIMIZE: the pipeline is evaluated as it is, in floating point.
			// Float: float input and output, so lcms2 evaluates the profiles in floating point for every pixel and the linear
			// values are not clipped (with integer input or output it would clip).
			// 16 bit: integer input and output, with cmsFLAGS_NOOPTIMIZE lcms2 still evaluates every pixel in floating point
			// (as DoPreciseWideGamutTransform()), clipped and rounded to 16 bit once.
			const cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE;
			if (bLinearFloat) {
				transform = cmsCreateTransform(hIn, TYPE_BGR_FLT, hOut, TYPE_BGR_FLT, INTENT_RELATIVE_COLORIMETRIC, flags);
			} else {
				cmsUInt32Number inFormat = (nBytesPerPixel == 6) ? TYPE_BGR_16 : (nBytesPerPixel == 4) ? TYPE_BGRA_8 : TYPE_BGR_8;
				transform = cmsCreateTransform(hIn, inFormat, hOut, TYPE_BGR_16, INTENT_RELATIVE_COLORIMETRIC, flags);
			}
		}
		if (hIn != NULL) cmsCloseProfile(hIn);
		if (hOut != NULL) cmsCloseProfile(hOut);
		if (transform != NULL) {
			const size_t nInStride = (size_t)Helpers::DoPadding(width * nBytesPerPixel, 4);
			const size_t nOutStride = bLinearFloat ? (size_t)width * 12 : (size_t)Helpers::DoPadding(width * 6, 4);
			pResult = new(std::nothrow) uint8[nOutStride * height];
			if (pResult != NULL && !bLinearFloat) {
				memset(pResult, 0, nOutStride * height); // padding
				const uint8* pIn = (const uint8*)pixels;
				uint8* pOut = pResult;
				CBasicProcessing::ProcessInParallel(width, height, [=](int nFirstLine, int nEndLine) {
					cmsDoTransformLineStride(transform, pIn + (size_t)nFirstLine * nInStride, pOut + (size_t)nFirstLine * nOutStride,
						(cmsUInt32Number)width, (cmsUInt32Number)(nEndLine - nFirstLine), (cmsUInt32Number)nInStride, (cmsUInt32Number)nOutStride, 0, 0);
				});
			} else if (pResult != NULL) {
				const uint8* pIn = (const uint8*)pixels;
				uint8* pOut = pResult;
				CBasicProcessing::ProcessInParallel(width, height, [=](int nFirstLine, int nEndLine) {
					for (int y = nFirstLine; y < nEndLine; y++) {
						// the stored values to float 0..1 (B, G, R), in the output line, converted in place
						float* pLine = (float*)(pOut + (size_t)y * nOutStride);
						const uint8* pSrc = pIn + (size_t)y * nInStride;
						if (nBytesPerPixel == 6) {
							const uint16* pSrc16 = (const uint16*)pSrc;
							for (int x = 0; x < width * 3; x++) {
								pLine[x] = pSrc16[x] * (1.0f / 65535.0f);
							}
						} else {
							for (int x = 0; x < width; x++, pSrc += nBytesPerPixel) {
								pLine[3 * x] = pSrc[0] * (1.0f / 255.0f);
								pLine[3 * x + 1] = pSrc[1] * (1.0f / 255.0f);
								pLine[3 * x + 2] = pSrc[2] * (1.0f / 255.0f);
							}
						}
						cmsDoTransform(transform, pLine, pLine, (cmsUInt32Number)width);
					}
				});
			}
			cmsDeleteTransform(transform);
		}
	} catch (...) {
		delete[] pResult;
		pResult = NULL;
	}
	return pResult;
}

bool ICCProfileTransform::CaptureWideGamutProfile() {
	if (!KeepEmbeddedColorSpace()) {
		return false;
	}
	ICCProfilePtr wideGamutProfile = GetWideGamutProfile();
	if (wideGamutProfile == NULL) {
		return false;
	}
	t_capturedProfile = wideGamutProfile;
	return true;
}

namespace {
	enum ECICPCurve { CICP_CURVE_SRGB, CICP_CURVE_GAMMA22, CICP_CURVE_GAMMA28, CICP_CURVE_LINEAR };

	// How CICP code points are handled (see ICCProfileTransform::CreateProfileFromCICP())
	enum ECICPKind {
		CICP_SRGB, // sRGB: no profile needed
		CICP_PROFILE, // converted with a profile made from the primaries, white point and tone curve
		CICP_HDR, // HDR transfer function (PQ, HLG): not supported, shown as sRGB
		CICP_NOT_SUPPORTED // rarely used values: not supported, shown as sRGB
	};

	struct CICPColorSpace {
		ECICPKind Kind;
		ECICPCurve Curve;
		const wchar_t* CurveName;
		cmsCIExyY WhitePoint;
		cmsCIExyYTRIPLE Primaries;
		const wchar_t* PrimariesName;
	};

	CICPColorSpace GetCICPColorSpace(int colorPrimaries, int transferCharacteristics) {
		CICPColorSpace cs;
		cs.Kind = CICP_NOT_SUPPORTED;
		cs.Curve = CICP_CURVE_SRGB;
		cs.CurveName = L"sRGB";
		cs.WhitePoint = cD65;
		cs.Primaries = { { 0.640, 0.330, 1.0 }, { 0.300, 0.600, 1.0 }, { 0.150, 0.060, 1.0 } };
		cs.PrimariesName = L"BT.709";

		// Transfer characteristics. The BT.709 family (camera OETFs) is treated as sRGB, as other image viewers and
		// browsers do in practice, so the common 1/1/x (BT.709) tagged images look exactly as before.
		switch (transferCharacteristics) {
			case 0: // unknown
			case 1: // BT.709
			case 2: // unspecified
			case 6: // BT.601
			case 13: // sRGB (IEC 61966-2-1)
			case 14: // BT.2020 10 bit
			case 15: // BT.2020 12 bit
				break;
			case 4: // BT.470 System M
				cs.Curve = CICP_CURVE_GAMMA22; cs.CurveName = L"gamma 2.2";
				break;
			case 5: // BT.470 System B, G
				cs.Curve = CICP_CURVE_GAMMA28; cs.CurveName = L"gamma 2.8";
				break;
			case 8:
				cs.Curve = CICP_CURVE_LINEAR; cs.CurveName = L"linear";
				break;
			default:
				// HDR (PQ, HLG) and rarely used transfer functions: not handled, shown as sRGB
				cs.Kind = (transferCharacteristics == 16 || transferCharacteristics == 18) ? CICP_HDR : CICP_NOT_SUPPORTED;
				return cs;
		}

		// Color primaries and white point
		switch (colorPrimaries) {
			case 0: // unknown
			case 1: // BT.709, sRGB
			case 2: // unspecified
				cs.Kind = (cs.Curve == CICP_CURVE_SRGB) ? CICP_SRGB : CICP_PROFILE;
				return cs;
			case 4: // BT.470 System M
				cs.Primaries = { { 0.670, 0.330, 1.0 }, { 0.210, 0.710, 1.0 }, { 0.140, 0.080, 1.0 } };
				cs.WhitePoint = { 0.310, 0.316, 1.0 }; // illuminant C
				cs.PrimariesName = L"BT.470 M";
				break;
			case 5: // BT.470 System B, G
				cs.Primaries = { { 0.640, 0.330, 1.0 }, { 0.290, 0.600, 1.0 }, { 0.150, 0.060, 1.0 } };
				cs.PrimariesName = L"BT.470 BG";
				break;
			case 6: // BT.601
			case 7: // SMPTE 240M
				cs.Primaries = { { 0.630, 0.340, 1.0 }, { 0.310, 0.595, 1.0 }, { 0.155, 0.070, 1.0 } };
				cs.PrimariesName = L"BT.601";
				break;
			case 9: // BT.2020, BT.2100
				cs.Primaries = { { 0.708, 0.292, 1.0 }, { 0.170, 0.797, 1.0 }, { 0.131, 0.046, 1.0 } };
				cs.PrimariesName = L"BT.2020";
				break;
			case 11: // SMPTE RP 431-2 (DCI-P3)
				cs.Primaries = { { 0.680, 0.320, 1.0 }, { 0.265, 0.690, 1.0 }, { 0.150, 0.060, 1.0 } };
				cs.WhitePoint = { 0.314, 0.351, 1.0 };
				cs.PrimariesName = L"DCI-P3";
				break;
			case 12: // SMPTE EG 432-1 (Display P3)
				cs.Primaries = { { 0.680, 0.320, 1.0 }, { 0.265, 0.690, 1.0 }, { 0.150, 0.060, 1.0 } };
				cs.PrimariesName = L"Display P3";
				break;
			case 22: // EBU Tech. 3213-E
				cs.Primaries = { { 0.630, 0.340, 1.0 }, { 0.295, 0.605, 1.0 }, { 0.155, 0.077, 1.0 } };
				cs.PrimariesName = L"EBU 3213-E";
				break;
			default:
				return cs; // generic film, XYZ and unknown values: not handled, shown as sRGB
		}
		cs.Kind = CICP_PROFILE;
		return cs;
	}
}

std::vector<unsigned char> ICCProfileTransform::CreateProfileFromCICP(int colorPrimaries, int transferCharacteristics, bool* pbSRGB) {
	std::vector<unsigned char> data;
	CICPColorSpace cs = GetCICPColorSpace(colorPrimaries, transferCharacteristics);
	if (pbSRGB != NULL) {
		*pbSRGB = cs.Kind == CICP_SRGB;
	}
	if (cs.Kind != CICP_PROFILE) {
		return data; // sRGB: nothing to do; HDR and rarely used values: not handled, shown as sRGB
	}
	try {
		cmsToneCurve* curve = NULL;
		switch (cs.Curve) {
			case CICP_CURVE_SRGB: curve = CreateSRGBToneCurve(); break;
			case CICP_CURVE_GAMMA22: curve = CreateGammaToneCurve(2.2); break;
			case CICP_CURVE_GAMMA28: curve = CreateGammaToneCurve(2.8); break;
			case CICP_CURVE_LINEAR: curve = CreateGammaToneCurve(1.0); break;
		}
		CString sDescription;
		sDescription.Format(_T("%ls, %ls tone curve (CICP %d/%d)"), cs.PrimariesName, cs.CurveName, colorPrimaries, transferCharacteristics);
		data = CreateRGBProfileData(cs.WhitePoint, cs.Primaries, curve, CT2CW(sDescription));
	} catch (...) {
		data.clear(); // lcms2.dll not found
	}
	return data;
}

CString ICCProfileTransform::DescribeCICP(int colorPrimaries, int transferCharacteristics, int matrixCoefficients, int fullRange, bool bUsed) {
	CICPColorSpace cs = GetCICPColorSpace(colorPrimaries, transferCharacteristics);
	CString sText;
	if (cs.Kind == CICP_HDR) {
		sText.Format(CNLS::GetString(_T("HDR transfer function %s not supported, treated as sRGB")), transferCharacteristics == 16 ? _T("PQ") : _T("HLG"));
	} else if (cs.Kind == CICP_NOT_SUPPORTED || !bUsed) {
		sText = CNLS::GetString(_T("not supported, treated as sRGB"));
	} else if (cs.Kind == CICP_SRGB) {
		sText = _T("sRGB");
	} else {
		sText.Format(CNLS::GetString(_T("%s, %s tone curve")), (LPCTSTR)CString(cs.PrimariesName), (LPCTSTR)CString(cs.CurveName));
	}
	CString sValue;
	sValue.Format(CNLS::GetString(_T("primaries %d, transfer %d")), colorPrimaries, transferCharacteristics);
	sText += _T(", ") + sValue;
	if (matrixCoefficients >= 0) {
		sValue.Format(CNLS::GetString(_T("matrix %d")), matrixCoefficients);
		sText += _T(", ") + sValue;
	}
	if (fullRange >= 0) {
		sText += CString(_T(", ")) + CNLS::GetString(fullRange != 0 ? _T("full range") : _T("limited range"));
	}
	return sText;
}

CString ICCProfileTransform::DescribeRenderingIntent(int nIntent) {
	static const LPCTSTR sIntents[4] = { _T("perceptual"), _T("relative colorimetric"), _T("saturation"), _T("absolute colorimetric") };
	CString sText;
	if (nIntent >= 0 && nIntent < 4) {
		sText.Format(CNLS::GetString(_T("rendering intent %s")), CNLS::GetString(sIntents[nIntent]));
	} else {
		CString sNumber;
		sNumber.Format(_T("%d"), nIntent);
		sText.Format(CNLS::GetString(_T("rendering intent %s")), (LPCTSTR)sNumber);
	}
	return sText;
}

///////////////////////////////////////////////////////////////////////////////////
// CDisplayColorProfile
///////////////////////////////////////////////////////////////////////////////////

void* CDisplayColorProfile::sm_transform = NULL;
std::vector<unsigned char> CDisplayColorProfile::sm_displayProfile;
bool CDisplayColorProfile::sm_bEnabled = false;
CDisplayColorProfile::ESRGBReason CDisplayColorProfile::sm_eSRGBReason = CDisplayColorProfile::SRGB_NoProfile;
std::vector<CDisplayColorProfile::EmbeddedTransform> CDisplayColorProfile::sm_embeddedTransforms;
HMONITOR CDisplayColorProfile::sm_hMonitor = NULL;
bool CDisplayColorProfile::sm_bValid = false;
unsigned int CDisplayColorProfile::sm_nTransformGeneration = 1;
CString CDisplayColorProfile::sm_sProfileName;
bool CDisplayColorProfile::sm_bProfileLUT = false;

bool CDisplayColorProfile::Update(HWND hWnd) {
	HMONITOR hMonitor = ::MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
	if (sm_bValid && hMonitor == sm_hMonitor) {
		return false;
	}
	bool bWasActive = sm_transform != NULL;
	CString sOldProfileName = sm_sProfileName;

	DeleteDisplayTransform();
	sm_hMonitor = hMonitor;
	sm_bValid = true;
	CreateDisplayTransform(hMonitor);
	sm_nTransformGeneration++;
	UpdateRenderState();

	return bWasActive != (sm_transform != NULL) || sOldProfileName != sm_sProfileName;
}

void CDisplayColorProfile::Invalidate() {
	sm_bValid = false;
}

bool CDisplayColorProfile::IsActive() {
	return sm_transform != NULL;
}

void* CDisplayColorProfile::GetTransform(const ICCProfilePtr& profile) {
	if (profile == NULL || profile->empty()) {
		return sm_transform; // image pixels are sRGB
	}
	if (!sm_bEnabled) {
		return NULL;
	}
	for (size_t i = 0; i < sm_embeddedTransforms.size(); i++) {
		const ICCProfilePtr& cached = sm_embeddedTransforms[i].profile;
		if (cached == profile || *cached == *profile) {
			return sm_embeddedTransforms[i].transform;
		}
	}

	// Embedded profile to display profile, or to sRGB if the display is sRGB (or color managed by Windows)
	cmsHTRANSFORM transform = NULL;
	try {
		cmsHPROFILE hIn = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
		cmsHPROFILE hOut = sm_displayProfile.empty() ? cmsCreate_sRGBProfile() :
			cmsOpenProfileFromMem(sm_displayProfile.data(), (cmsUInt32Number)sm_displayProfile.size());
		if (hIn != NULL && hOut != NULL) {
			// cmsFLAGS_NOCACHE: the transform is used on several threads in parallel.
			// cmsFLAGS_HIGHRESPRECALC: see CreateDisplayTransform()
			cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_COPY_ALPHA | cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
			transform = cmsCreateTransform(hIn, TYPE_BGRA_8, hOut, TYPE_BGRA_8, INTENT_RELATIVE_COLORIMETRIC, flags);
		}
		if (hIn != NULL) cmsCloseProfile(hIn);
		if (hOut != NULL) cmsCloseProfile(hOut);
	} catch (...) {
		transform = NULL;
	}

	const size_t cnMaxCachedTransforms = 8;
	if (sm_embeddedTransforms.size() >= cnMaxCachedTransforms) {
		if (sm_embeddedTransforms.front().transform != NULL) {
			cmsDeleteTransform(sm_embeddedTransforms.front().transform);
		}
		sm_embeddedTransforms.erase(sm_embeddedTransforms.begin());
		sm_nTransformGeneration++; // a deleted transform must not be mistaken for a new one at the same address
	}
	EmbeddedTransform entry;
	entry.profile = profile;
	entry.transform = transform; // also cache failures to not retry on every paint
	sm_embeddedTransforms.push_back(entry);
	return transform;
}

bool CDisplayColorProfile::Apply(void* transform, const void* pSource, void* pTarget, int nWidth, int nHeight) {
	if (transform == NULL || pSource == NULL || pTarget == NULL || nWidth <= 0 || nHeight <= 0) {
		return false;
	}
	CDisplayTransformRequest request(transform, pSource, pTarget, CSize(nWidth, nHeight));
	return CProcessingThreadPool::This().Process(&request);
}

void CDisplayColorProfile::DeleteDisplayTransform() {
	if (sm_transform != NULL) {
		cmsDeleteTransform(sm_transform);
		sm_transform = NULL;
	}
	for (size_t i = 0; i < sm_embeddedTransforms.size(); i++) {
		if (sm_embeddedTransforms[i].transform != NULL) {
			cmsDeleteTransform(sm_embeddedTransforms[i].transform);
		}
	}
	sm_embeddedTransforms.clear();
	sm_displayProfile.clear();
	sm_bEnabled = false;
	sm_eSRGBReason = SRGB_NoProfile;
	sm_sProfileName.Empty();
	sm_bProfileLUT = false;
}

void CDisplayColorProfile::CreateDisplayTransform(HMONITOR hMonitor) {
	if (!ICCProfileTransform::IsAvailable()) {
		return; // lcms2.dll not found: no color management
	}
	// From here on the display is treated as sRGB unless a usable display profile is found:
	// images with embedded profiles are then converted to sRGB when painted
	sm_bEnabled = true;
	if (!CSettingsProvider::This().UseDisplayColorProfile()) {
		sm_eSRGBReason = SRGB_SettingOff; // DisplayColorProfile=false
		return;
	}

	MONITORINFOEX monitorInfo;
	memset(&monitorInfo, 0, sizeof(monitorInfo));
	monitorInfo.cbSize = sizeof(monitorInfo);
	if (hMonitor == NULL || !::GetMonitorInfo(hMonitor, &monitorInfo)) {
		return;
	}
	if (IsAdvancedColorActive(monitorInfo.szDevice)) {
		// Windows color manages this display (HDR or Auto Color Management): it expects sRGB and converts it to the
		// display itself, so a display profile - also one set in the INI file - would correct the colors twice
		sm_eSRGBReason = SRGB_AdvancedColor;
		return;
	}

	// Profile file set with DisplayColorProfile=path: <file name>, else (DisplayColorProfile=true) the profile assigned to
	// the monitor in Windows
	CString sProfilePath = CSettingsProvider::This().DisplayColorProfilePath();
	if (sProfilePath.IsEmpty() && !GetSystemMonitorProfile(monitorInfo.szDevice, sProfilePath)) {
		return;
	}

	std::vector<unsigned char> profileData;
	if (!ReadProfileFile(sProfilePath, profileData)) {
		return; // profile not found
	}
	cmsHPROFILE hDisplayProfile = NULL;
	cmsHPROFILE hSRGBProfile = NULL;
	try {
		hDisplayProfile = cmsOpenProfileFromMem(profileData.data(), (cmsUInt32Number)profileData.size());
		if (hDisplayProfile == NULL) {
			return; // invalid profile
		}
		if (cmsGetColorSpace(hDisplayProfile) != cmsSigRgbData) {
			// not usable as display profile (sRGB profiles are used like other profiles)
			cmsCloseProfile(hDisplayProfile);
			return;
		}
		hSRGBProfile = cmsCreate_sRGBProfile();
		if (hSRGBProfile != NULL) {
			// cmsFLAGS_NOCACHE: the transform is used on several threads in parallel.
			// cmsFLAGS_HIGHRESPRECALC: for 8 bit pixels lcms2 replaces the conversion by a precalculated table if a profile
			// has lookup tables; this flag makes it 49 instead of 33 points per axis, which about halves its error (e.g.
			// up to 4 instead of 7 levels for a display profile with lookup tables), at the same speed per pixel. It has
			// no effect for matrix/TRC profiles, which lcms2 converts with its matrix-shaper code instead.
			cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_COPY_ALPHA | cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
			sm_transform = cmsCreateTransform(hSRGBProfile, TYPE_BGRA_8, hDisplayProfile, TYPE_BGRA_8, INTENT_RELATIVE_COLORIMETRIC, flags);
			if (sm_transform != NULL) {
				sm_sProfileName = GetProfileDisplayName(hDisplayProfile, sProfilePath);
				sm_bProfileLUT = GetMatrixShaperToneCurveType(hDisplayProfile) == 0 || HasOutputLookupTables(hDisplayProfile);
				sm_displayProfile.swap(profileData);
			}
			cmsCloseProfile(hSRGBProfile);
		}
		cmsCloseProfile(hDisplayProfile);
	} catch (...) {
		// lcms2.dll not found
		sm_transform = NULL;
		sm_bEnabled = false;
	}
}

///////////////////////////////////////////////////////////////////////////////////
// CDisplayRenderTransform, CDisplayColorProfile::GetRenderTransform()
///////////////////////////////////////////////////////////////////////////////////

CDisplayRenderTransform::~CDisplayRenderTransform() {
	if (m_transform != NULL) {
		cmsDeleteTransform(m_transform);
	}
}

// 0..1 to 0..255, rounded and clamped like lcms2 does for 8 bit output (_cmsQuickSaturateByte())
static inline unsigned char FloatToByte(float fValue) {
	float f = fValue * 255.0f + 0.5f;
	if (!(f > 0.0f)) return 0; // also NaN
	if (f >= 255.0f) return 255;
	return (unsigned char)(int)f;
}

void CDisplayRenderTransform::SetMatrixShaper(const double matrix[9], const double offset[3], const std::vector<float> curves[3]) {
	for (int i = 0; i < 9; i++) {
		m_matrix[i] = (float)matrix[i];
	}
	for (int i = 0; i < 3; i++) {
		m_offset[i] = (float)offset[i];
		m_curves[i] = curves[i];
	}
	m_bMatrixShaper = true;
}

void CDisplayRenderTransform::ConvertMatrixShaper(const float rgb[3], float display[3]) const {
	const float fIntervals = (float)MATRIX_SHAPER_CURVE_INTERVALS;
	for (int c = 0; c < 3; c++) {
		const float* m = m_matrix + 3 * c;
		float v = m[0] * rgb[0] + m[1] * rgb[1] + m[2] * rgb[2] + m_offset[c];
		v = (v > 0.0f) ? ((v < 1.0f) ? v : 1.0f) : 0.0f; // also NaN -> 0
		float u = sqrtf(v) * fIntervals;
		int k = (int)u;
		if (k >= MATRIX_SHAPER_CURVE_INTERVALS) {
			k = MATRIX_SHAPER_CURVE_INTERVALS - 1;
		}
		const float* t = m_curves[c].data() + k;
		display[c] = t[0] + (t[1] - t[0]) * (u - (float)k);
	}
}

void CDisplayRenderTransform::Convert(float* pSource, unsigned char* pTarget, int nPixels) const {
	if (nPixels <= 0) {
		return;
	}
	if (m_bMatrixShaper) {
		for (int i = 0; i < nPixels; i++) {
			float rgb[3] = { pSource[2], pSource[1], pSource[0] };
			float display[3];
			ConvertMatrixShaper(rgb, display);
			pTarget[0] = FloatToByte(display[2]);
			pTarget[1] = FloatToByte(display[1]);
			pTarget[2] = FloatToByte(display[0]);
			pTarget[3] = 0xFF;
			pSource += 3;
			pTarget += 4;
		}
		return;
	}
	if (m_bEncodeSRGB) {
		for (int i = 0; i < nPixels * 3; i++) {
			float v = pSource[i];
			pSource[i] = (v <= 0.0031308f) ? 12.92f * v : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
		}
	}
	// In place: input and output have the same format, each pixel is read before it is written
	cmsDoTransform(m_transform, pSource, pSource, (cmsUInt32Number)nPixels);
	for (int i = 0; i < nPixels; i++) {
		pTarget[0] = FloatToByte(pSource[0]);
		pTarget[1] = FloatToByte(pSource[1]);
		pTarget[2] = FloatToByte(pSource[2]);
		pTarget[3] = 0xFF;
		pSource += 3;
		pTarget += 4;
	}
}

namespace {
	// State of the display for CDisplayColorProfile::GetRenderTransform(), which can be called from any thread.
	// Written by CDisplayColorProfile::UpdateRenderState() on the UI thread, everything protected by s_renderMutex.
	std::mutex s_renderMutex;
	bool s_bRenderStateValid = false;
	bool s_bRenderEnabled = false; // display color management is on (CDisplayColorProfile::sm_bEnabled)
	std::shared_ptr<const std::vector<unsigned char>> s_renderDisplayProfile; // empty if the display is treated as sRGB
	// Cache of the created transforms (also failed attempts, as empty pointer), cleared when the display changes
	std::vector<std::pair<ICCProfilePtr, DisplayRenderTransformPtr>> s_renderTransforms;
	const size_t RENDER_TRANSFORM_CACHE_SIZE = 8;

	bool Invert3x3(const double m[3][3], double inv[3][3]) {
		double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
			m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
		if (fabs(det) < 1e-12) {
			return false;
		}
		inv[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
		inv[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
		inv[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
		inv[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
		inv[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
		inv[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
		inv[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
		inv[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
		inv[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
		return true;
	}

	bool HasOutputLookupTables(cmsHPROFILE hProfile) {
		return cmsIsTag(hProfile, cmsSigBToA0Tag) || cmsIsTag(hProfile, cmsSigBToA1Tag) || cmsIsTag(hProfile, cmsSigBToA2Tag) ||
			cmsIsTag(hProfile, cmsSigBToD0Tag) || cmsIsTag(hProfile, cmsSigBToD1Tag) || cmsIsTag(hProfile, cmsSigBToD2Tag);
	}

	// Sets the matrix/TRC fast path of a render transform (see CDisplayRenderTransform::SetMatrixShaper()) if hIn (the
	// resampler output: matrix/TRC profile with linear tone curves) and the display profile hOut are matrix/TRC profiles.
	// It is computed as lcms2 computes the transform with relative colorimetric intent and black point compensation:
	// colorant matrices, black point compensation as in ComputeBlackPointCompensation() (cmscnvrt.c) with the black
	// points detected by lcms2, cmsReverseToneCurve() of the display tone curves. The result is checked against the lcms2
	// transform (reference, float BGR to float BGR) on a grid of colors; the fast path is not set if they differ by more
	// than CDisplayRenderTransform::MatrixShaperTolerance(). The outcome is kept in the transform (SetMatrixShaperStatus()).
	void SetMatrixShaper(CDisplayRenderTransform* pTransform, cmsHTRANSFORM reference, cmsHPROFILE hIn, cmsHPROFILE hOut) {
		const cmsTagSignature colorants[3] = { cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag };
		const cmsTagSignature trcs[3] = { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag };
		if (GetMatrixShaperToneCurveType(hOut) == 0 || HasOutputLookupTables(hOut)) {
			pTransform->SetMatrixShaperStatus(CDisplayRenderTransform::MatrixShaperDisplayProfileLUT, -1.0f);
			return;
		}
		pTransform->SetMatrixShaperStatus(CDisplayRenderTransform::MatrixShaperNotPossible, -1.0f); // until the check below
		if (GetMatrixShaperToneCurveType(hIn) == 0) {
			return;
		}
		double source[3][3], display[3][3]; // rows X, Y, Z, columns R, G, B
		for (int c = 0; c < 3; c++) {
			const cmsToneCurve* curve = (const cmsToneCurve*)cmsReadTag(hIn, trcs[c]);
			const cmsCIEXYZ* pIn = (const cmsCIEXYZ*)cmsReadTag(hIn, colorants[c]);
			const cmsCIEXYZ* pOut = (const cmsCIEXYZ*)cmsReadTag(hOut, colorants[c]);
			if (curve == NULL || !cmsIsToneCurveLinear(curve) || pIn == NULL || pOut == NULL) {
				return;
			}
			source[0][c] = pIn->X; source[1][c] = pIn->Y; source[2][c] = pIn->Z;
			display[0][c] = pOut->X; display[1][c] = pOut->Y; display[2][c] = pOut->Z;
		}
		double inverse[3][3];
		if (!Invert3x3(display, inverse)) {
			return;
		}
		cmsCIEXYZ blackIn = { 0, 0, 0 }, blackOut = { 0, 0, 0 };
		cmsDetectBlackPoint(&blackIn, hIn, INTENT_RELATIVE_COLORIMETRIC, 0);
		cmsDetectDestinationBlackPoint(&blackOut, hOut, INTENT_RELATIVE_COLORIMETRIC, 0);
		double scale[3] = { 1.0, 1.0, 1.0 }, shift[3] = { 0.0, 0.0, 0.0 };
		if (blackIn.X != blackOut.X || blackIn.Y != blackOut.Y || blackIn.Z != blackOut.Z) {
			const cmsCIEXYZ* pWhite = cmsD50_XYZ();
			const double in[3] = { blackIn.X, blackIn.Y, blackIn.Z }, out[3] = { blackOut.X, blackOut.Y, blackOut.Z };
			const double white[3] = { pWhite->X, pWhite->Y, pWhite->Z };
			for (int k = 0; k < 3; k++) {
				double t = in[k] - white[k];
				scale[k] = (out[k] - white[k]) / t;
				shift[k] = -white[k] * (out[k] - in[k]) / t;
			}
		}
		double matrix[9], offset[3];
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) {
				double sum = 0.0;
				for (int k = 0; k < 3; k++) {
					sum += inverse[r][k] * scale[k] * source[k][c];
				}
				matrix[3 * r + c] = sum;
			}
			offset[r] = inverse[r][0] * shift[0] + inverse[r][1] * shift[1] + inverse[r][2] * shift[2];
		}
		const int N = CDisplayRenderTransform::MATRIX_SHAPER_CURVE_INTERVALS;
		std::vector<float> curves[3];
		for (int c = 0; c < 3; c++) {
			const cmsToneCurve* curve = (const cmsToneCurve*)cmsReadTag(hOut, trcs[c]);
			cmsToneCurve* inverseCurve = (curve == NULL) ? NULL : cmsReverseToneCurve(curve);
			if (inverseCurve == NULL) {
				return;
			}
			curves[c].resize(N + 1);
			for (int i = 0; i <= N; i++) {
				double x = (double)i / N;
				curves[c][i] = cmsEvalToneCurveFloat(inverseCurve, (cmsFloat32Number)(x * x));
			}
			cmsFreeToneCurve(inverseCurve);
		}

		// check against lcms2
		CDisplayRenderTransform test(NULL, false);
		test.SetMatrixShaper(matrix, offset, curves);
		const float values[] = { 0.0f, 0.0001f, 0.0005f, 0.002f, 0.005f, 0.01f, 0.02f, 0.05f, 0.1f, 0.18f, 0.3f, 0.5f, 0.7f, 0.85f, 1.0f };
		const int nValues = sizeof(values) / sizeof(values[0]);
		std::vector<float> samples;
		for (int r = 0; r < nValues; r++) {
			for (int g = 0; g < nValues; g++) {
				for (int b = 0; b < nValues; b++) {
					samples.push_back(values[b]);
					samples.push_back(values[g]);
					samples.push_back(values[r]);
				}
			}
		}
		int nSamples = (int)samples.size() / 3;
		std::vector<float> expected(samples.size());
		cmsDoTransform(reference, samples.data(), expected.data(), (cmsUInt32Number)nSamples);
		float fMaxDifference = 0.0f;
		for (int i = 0; i < nSamples; i++) {
			const float* bgr = &samples[3 * i];
			float rgb[3] = { bgr[2], bgr[1], bgr[0] }, result[3];
			test.ConvertMatrixShaper(rgb, result);
			for (int c = 0; c < 3; c++) {
				float e = Clamp01(expected[3 * i + 2 - c]);
				float fDifference = fabsf(e - result[c]);
				if (!(fDifference <= fMaxDifference)) {
					fMaxDifference = (fDifference == fDifference) ? fDifference : 1.0f; // NaN: largest possible difference
				}
			}
		}
		if (fMaxDifference > CDisplayRenderTransform::MatrixShaperTolerance()) {
			// differs from lcms2 by more than about a quarter of an 8 bit step
			pTransform->SetMatrixShaperStatus(CDisplayRenderTransform::MatrixShaperCheckFailed, fMaxDifference);
			return;
		}
		pTransform->SetMatrixShaper(matrix, offset, curves);
		pTransform->SetMatrixShaperStatus(CDisplayRenderTransform::MatrixShaperUsed, fMaxDifference);
	}

	bool IsSameProfile(const ICCProfilePtr& profile1, const ICCProfilePtr& profile2) {
		bool bEmpty1 = profile1 == NULL || profile1->empty();
		bool bEmpty2 = profile2 == NULL || profile2->empty();
		if (bEmpty1 || bEmpty2) {
			return bEmpty1 == bEmpty2;
		}
		return profile1 == profile2 || *profile1 == *profile2;
	}

	// Creates the transform from the linear light output of the resampler (in the color space of the given profile,
	// sRGB if empty) to the given display profile (sRGB if empty)
	DisplayRenderTransformPtr CreateRenderTransform(const ICCProfilePtr& profile, const std::shared_ptr<const std::vector<unsigned char>>& displayProfile) {
		cmsHPROFILE hSource = NULL;
		cmsHPROFILE hIn = NULL;
		cmsHPROFILE hOut = NULL;
		cmsHTRANSFORM transform = NULL;
		bool bEncodeSRGB = false;
		const bool bLinearWorkingSpace = profile != NULL && !profile->empty() && IsSameProfile(profile, GetLinearProfile());
		DisplayRenderTransformPtr result;
		try {
			if (profile == NULL || profile->empty()) {
				hSource = cmsCreate_sRGBProfile();
			} else {
				hSource = cmsOpenProfileFromMem(profile->data(), (cmsUInt32Number)profile->size());
			}
			if (hSource != NULL) {
				// The resampler decodes the pixels of matrix/TRC profiles with their own tone curves (sRGB tables for profiles
				// with the sRGB tone curve, else ICCProfileTransform::GetToneCurveLUT()), so its output is linear light: it is
				// converted with the same profile with a linear tone curve.
				// The linear working space of the float copies of the pixels is linear already.
				int nToneCurveType = GetMatrixShaperToneCurveType(hSource);
				if (bLinearWorkingSpace) {
					hIn = hSource;
					hSource = NULL;
				} else if (nToneCurveType == 1 || (nToneCurveType == 2 && ICCProfileTransform::GetToneCurveLUT(profile) != NULL)) {
					hIn = CreateToneCurveVariant(hSource, CreateGammaToneCurve(1.0), _T(" (linear)"));
				}
				if (hIn == NULL) {
					// Profile with lookup tables: the output is encoded with the sRGB tone curve again (in floating point)
					// and converted with the profile itself
					hIn = hSource;
					hSource = NULL;
					bEncodeSRGB = true;
				}
			}
			hOut = (displayProfile == NULL || displayProfile->empty()) ? cmsCreate_sRGBProfile() :
				cmsOpenProfileFromMem(displayProfile->data(), (cmsUInt32Number)displayProfile->size());
			if (hIn != NULL && hOut != NULL) {
				// Same intent and flags as the transforms applied when painting (see CDisplayColorProfile::GetTransform()).
				// cmsFLAGS_NOCACHE: the transform is used on several threads in parallel.
				// Float output, Convert() rounds to 8 bit.
				cmsUInt32Number flags = cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOCACHE;
				transform = cmsCreateTransform(hIn, TYPE_BGR_FLT, hOut, TYPE_BGR_FLT, INTENT_RELATIVE_COLORIMETRIC, flags);
			}
			if (transform != NULL) {
				CDisplayRenderTransform* pTransform = new CDisplayRenderTransform(transform, bEncodeSRGB);
				cmsHTRANSFORM reference = transform;
				transform = NULL; // owned by pTransform
				result.reset(pTransform);
				bool bSRGBImage = profile == NULL || profile->empty();
				bool bSRGBDisplay = displayProfile == NULL || displayProfile->empty();
				if (bSRGBImage && bSRGBDisplay) {
					pTransform->SetSRGBToSRGB(); // linear sRGB to sRGB: only the sRGB tone curve (identity matrix)
				}
				if (bLinearWorkingSpace) {
					pTransform->SetLinearWorkingSpace();
				}
				if (!bSRGBImage && IsSameProfile(profile, GetWideGamutProfile())) {
					pTransform->SetWideGamutWorkingSpace();
				}
				if (!bEncodeSRGB) {
					// matrix/TRC to matrix/TRC (the usual case): fast path, lcms2 evaluates float transforms exactly
					SetMatrixShaper(pTransform, reference, hIn, hOut);
				} else {
					pTransform->SetMatrixShaperStatus(CDisplayRenderTransform::MatrixShaperImageProfileLUT, -1.0f);
				}
			}
		} catch (...) {
			if (transform != NULL) cmsDeleteTransform(transform);
			result.reset();
		}
		if (hSource != NULL) cmsCloseProfile(hSource);
		if (hIn != NULL) cmsCloseProfile(hIn);
		if (hOut != NULL) cmsCloseProfile(hOut);
		return result;
	}
}

void CDisplayColorProfile::UpdateRenderState() {
	std::lock_guard<std::mutex> lock(s_renderMutex);
	bool bSameDisplayProfile = sm_displayProfile.empty() ? (s_renderDisplayProfile == NULL) :
		(s_renderDisplayProfile != NULL && *s_renderDisplayProfile == sm_displayProfile);
	if (s_bRenderStateValid && s_bRenderEnabled == sm_bEnabled && bSameDisplayProfile) {
		return; // nothing changed (e.g. reactivation of the application), keep the transforms - the images need not be resampled again
	}
	s_bRenderStateValid = true;
	s_bRenderEnabled = sm_bEnabled;
	if (sm_displayProfile.empty()) {
		s_renderDisplayProfile.reset();
	} else {
		s_renderDisplayProfile = std::make_shared<const std::vector<unsigned char>>(sm_displayProfile);
	}
	s_renderTransforms.clear(); // transforms still used by an image stay alive until it is resampled
}

DisplayRenderTransformPtr CDisplayColorProfile::GetRenderTransform(const ICCProfilePtr& profile) {
	std::shared_ptr<const std::vector<unsigned char>> displayProfile;
	{
		std::lock_guard<std::mutex> lock(s_renderMutex);
		if (!s_bRenderStateValid || !s_bRenderEnabled) {
			return DisplayRenderTransformPtr();
		}
		// Also for sRGB images on a display treated as sRGB: the transform then only encodes the resampled linear values
		// with the sRGB tone curve, in floating point, instead of the 12 bit table of the resampler
		for (size_t i = 0; i < s_renderTransforms.size(); i++) {
			if (IsSameProfile(s_renderTransforms[i].first, profile)) {
				return s_renderTransforms[i].second;
			}
		}
		displayProfile = s_renderDisplayProfile;
	}

	// Creating the transform takes some time, it is done without holding the lock
	DisplayRenderTransformPtr transform = CreateRenderTransform(profile, displayProfile);

	std::lock_guard<std::mutex> lock(s_renderMutex);
	if (s_renderDisplayProfile != displayProfile) {
		return transform; // the display changed meanwhile, the transform is not cached
	}
	for (size_t i = 0; i < s_renderTransforms.size(); i++) {
		if (IsSameProfile(s_renderTransforms[i].first, profile)) {
			return s_renderTransforms[i].second; // created by another thread meanwhile, all images shall use the same one
		}
	}
	if (s_renderTransforms.size() >= RENDER_TRANSFORM_CACHE_SIZE) {
		s_renderTransforms.erase(s_renderTransforms.begin());
	}
	s_renderTransforms.push_back(std::make_pair(profile, transform));
	return transform;
}

#else

// stub out lcms2 methods in an elegant way in XP build, as per suggestion https://github.com/sylikc/jpegview/commit/4b62f07e2a147a04a5014a5711d159670162e799#commitcomment-102738193

void* ICCProfileTransform::CreateTransform(const void* /* profile */, unsigned int /* size */, PixelFormat /* format */) {
	return NULL;
}

bool ICCProfileTransform::DoTransform(void* /* transform */, const void* /* inputBuffer */, void* /* outputBuffer */, unsigned int /* width */, unsigned int /* height */, unsigned int /* stride */) {
	return false;
}

void ICCProfileTransform::DeleteTransform(void* /* transform */) { }

void* ICCProfileTransform::CreateLabTransform(PixelFormat /* format */) {
	return NULL;
}

bool ICCProfileTransform::KeepEmbeddedColorSpace() { return false; }
void ICCProfileTransform::ResetCapturedProfile() { }
void ICCProfileTransform::SetColorSource(EColorSource /* eSource */, const CString& /* sProfileName */, const CString& /* sDetails */) { }
ICCProfileTransform::CColorSource ICCProfileTransform::GetColorSource() { return CColorSource(); }
ICCProfilePtr ICCProfileTransform::GetCapturedProfile() { return ICCProfilePtr(); }
void ICCProfileTransform::SetCapturedProfile(const ICCProfilePtr& /* profile */) { }
bool ICCProfileTransform::CaptureProfile(const void* /* profile */, unsigned int /* size */) { return false; }
bool ICCProfileTransform::IsRGBProfile(const void* /* profile */, unsigned int /* size */) { return false; }
bool ICCProfileTransform::IsAvailable() { return false; }
bool ICCProfileTransform::ConvertToSRGB(const ICCProfilePtr& /* profile */, void* /* pixels */, int /* width */, int /* height */, int /* bytesPerPixel */) { return false; }
ToneCurveLUTPtr ICCProfileTransform::GetToneCurveLUT(const ICCProfilePtr& /* profile */) { return ToneCurveLUTPtr(); }
std::vector<unsigned char> ICCProfileTransform::CreateProfileFromChromaticities(double, double, double, double, double, double, double, double, double, const wchar_t*) { return std::vector<unsigned char>(); }
ICCProfilePtr ICCProfileTransform::GetAdobeRGBProfile() { return ICCProfilePtr(); }
CString ICCProfileTransform::GetProfileName(const ICCProfilePtr& /* profile */) { return CString(); }
CString ICCProfileTransform::GetProfileName(const void* /* profile */, unsigned int /* size */) { return CString(); }
ICCProfileTransform::EProfileModel ICCProfileTransform::GetProfileModel(const ICCProfilePtr& /* profile */) { return PROFILE_MODEL_NONE; }
bool ICCProfileTransform::IsCMYKProfile(const void* /* profile */, unsigned int /* size */) { return false; }
void* ICCProfileTransform::CreateWideGamutTransform(const void* /* profile */, unsigned int /* size */, PixelFormat /* format */) { return NULL; }
void* ICCProfileTransform::CreateCMYKToSRGBTransform(const void* /* profile */, unsigned int /* size */, PixelFormat /* format */) { return NULL; }
bool ICCProfileTransform::CaptureWideGamutProfile() { return false; }
bool ICCProfileTransform::KeepPrecisePixels() { return false; }
bool ICCProfileTransform::UseLinearFloatWorkingSpace() { return false; }
ICCProfilePtr ICCProfileTransform::GetLinearWorkingProfile() { return ICCProfilePtr(); }
ICCProfilePtr ICCProfileTransform::GetWideGamutWorkingProfile() { return ICCProfilePtr(); }
bool ICCProfileTransform::NeedsWorkingSpaceConversion(const ICCProfilePtr& /* profile */) { return false; }
void* ICCProfileTransform::ConvertToWorkingSpace(const ICCProfilePtr& /* profile */, const void* /* pixels */, int /* width */, int /* height */, int /* nBytesPerPixel */, bool /* bLinearFloat */) { return NULL; }
void* ICCProfileTransform::DoPreciseWideGamutTransform(const void* /* profile */, unsigned int /* size */, PixelFormat /* format */,
	const void* /* inputBuffer */, void* /* outputBuffer */, unsigned int /* width */, unsigned int /* height */, unsigned int /* stride */) { return NULL; }
std::vector<unsigned char> ICCProfileTransform::CreateProfileFromCICP(int /* colorPrimaries */, int /* transferCharacteristics */, bool* pbSRGB) {
	if (pbSRGB != NULL) *pbSRGB = false;
	return std::vector<unsigned char>();
}
CString ICCProfileTransform::DescribeCICP(int /* colorPrimaries */, int /* transferCharacteristics */, int /* matrixCoefficients */, int /* fullRange */, bool /* bUsed */) {
	return CString();
}
CString ICCProfileTransform::DescribeRenderingIntent(int /* nIntent */) { return CString(); }

void* CDisplayColorProfile::sm_transform = NULL;
std::vector<unsigned char> CDisplayColorProfile::sm_displayProfile;
bool CDisplayColorProfile::sm_bEnabled = false;
CDisplayColorProfile::ESRGBReason CDisplayColorProfile::sm_eSRGBReason = CDisplayColorProfile::SRGB_NoProfile;
std::vector<CDisplayColorProfile::EmbeddedTransform> CDisplayColorProfile::sm_embeddedTransforms;
HMONITOR CDisplayColorProfile::sm_hMonitor = NULL;
bool CDisplayColorProfile::sm_bValid = false;
unsigned int CDisplayColorProfile::sm_nTransformGeneration = 1;
CString CDisplayColorProfile::sm_sProfileName;
bool CDisplayColorProfile::sm_bProfileLUT = false;

bool CDisplayColorProfile::Update(HWND /* hWnd */) { return false; }
void CDisplayColorProfile::Invalidate() { }
bool CDisplayColorProfile::IsActive() { return false; }
void* CDisplayColorProfile::GetTransform(const ICCProfilePtr& /* profile */) { return NULL; }
bool CDisplayColorProfile::Apply(void* /* transform */, const void* /* pSource */, void* /* pTarget */, int /* nWidth */, int /* nHeight */) { return false; }
void CDisplayColorProfile::DeleteDisplayTransform() { }
void CDisplayColorProfile::CreateDisplayTransform(HMONITOR /* hMonitor */) { }
void CDisplayColorProfile::UpdateRenderState() { }
DisplayRenderTransformPtr CDisplayColorProfile::GetRenderTransform(const ICCProfilePtr& /* profile */) { return DisplayRenderTransformPtr(); }
CDisplayRenderTransform::~CDisplayRenderTransform() { }
void CDisplayRenderTransform::Convert(float* /* pSource */, unsigned char* /* pTarget */, int /* nPixels */) const { }
void CDisplayRenderTransform::SetMatrixShaper(const double* /* matrix */, const double* /* offset */, const std::vector<float>* /* curves */) { }
void CDisplayRenderTransform::ConvertMatrixShaper(const float* /* rgb */, float* /* display */) const { }

#endif

///////////////////////////////////////////////////////////////////////////////////
// CDisplayColorDIBCache
///////////////////////////////////////////////////////////////////////////////////

CDisplayColorDIBCache::CDisplayColorDIBCache() {
	m_pSourceDIB = NULL;
	m_size = CSize(0, 0);
	m_nDIBGeneration = 0;
	m_nTransformGeneration = 0;
	m_pTransform = NULL;
	m_pConverted = NULL;
	m_nAllocatedPixels = 0;
}

CDisplayColorDIBCache::~CDisplayColorDIBCache() {
	Clear();
}

void CDisplayColorDIBCache::Clear() {
	delete[] m_pConverted;
	m_pConverted = NULL;
	m_nAllocatedPixels = 0;
	m_pSourceDIB = NULL;
}

void* CDisplayColorDIBCache::Convert(void* pDIB, CSize dibSize, unsigned int nDIBGeneration, const ICCProfilePtr& profile) {
	void* transform = (pDIB == NULL) ? NULL : CDisplayColorProfile::GetTransform(profile);
	if (transform == NULL || dibSize.cx <= 0 || dibSize.cy <= 0) {
		if (m_pConverted != NULL) Clear();
		return pDIB;
	}
	unsigned int nTransformGeneration = CDisplayColorProfile::TransformGeneration();
	if (m_pConverted != NULL && pDIB == m_pSourceDIB && dibSize == m_size && transform == m_pTransform &&
		nDIBGeneration == m_nDIBGeneration && nTransformGeneration == m_nTransformGeneration) {
		return m_pConverted; // up to date
	}

	int nPixels = dibSize.cx * dibSize.cy;
	if (m_pConverted == NULL || nPixels > m_nAllocatedPixels) {
		delete[] m_pConverted;
		m_pConverted = new(std::nothrow) unsigned int[nPixels];
		m_nAllocatedPixels = (m_pConverted == NULL) ? 0 : nPixels;
	}
	if (m_pConverted == NULL || !CDisplayColorProfile::Apply(transform, pDIB, m_pConverted, dibSize.cx, dibSize.cy)) {
		Clear();
		return pDIB; // out of memory or transform failed - show unconverted pixels
	}
	m_pSourceDIB = pDIB;
	m_size = dibSize;
	m_nDIBGeneration = nDIBGeneration;
	m_nTransformGeneration = nTransformGeneration;
	m_pTransform = transform;
	return m_pConverted;
}
