#include "StdAfx.h"
#include "AboutDlg.h"
#include "NLS.h"
#include "SettingsProvider.h"
#include "Helpers.h"
#include "HelpersGUI.h"
#include "JPEGImage.h"
#include "MainDlg.h"
#include "ICCProfileTransform.h"
#include "Shlwapi.h" // PathFindExtension()

//////////////////////////////////////////////////////////////////////////////////////////////
// Helpers
//////////////////////////////////////////////////////////////////////////////////////////////

static LPCTSTR GetSIMDModeString() {
	Helpers::CPUType cpuType = CSettingsProvider::This().AlgorithmImplementation();
	return (cpuType == Helpers::CPU_AVX2) ? _T("256-bit AVX2") : _T("128-bit SSE2");
}

static CString GetReadmeFileName() {
	// Check if there is a localized version of the readme.html file
	CString sReadmeFileName = CNLS::GetLocalizedFileName(_T(""), _T("readme"), _T("html"), CSettingsProvider::This().Language());
	if (::GetFileAttributes(CString(CSettingsProvider::This().GetEXEPath()) + sReadmeFileName) == INVALID_FILE_ATTRIBUTES) {
		sReadmeFileName = _T("readme.html");
	}
	return sReadmeFileName;
}

// Name of an image format for the About dialog
static CString GetImageFormatName(EImageFormat eFormat) {
	switch (eFormat) {
		case IF_JPEG: return _T("JPEG");
		case IF_WindowsBMP: return _T("BMP");
		case IF_PNG: return _T("PNG");
		case IF_GIF: return _T("GIF");
		case IF_TIFF: return _T("TIFF");
		case IF_WEBP: return _T("WebP");
		case IF_JXL: return _T("JPEG XL");
		case IF_HEIF: return _T("HEIF");
		case IF_AVIF: return _T("AVIF");
		case IF_QOI: return _T("QOI");
		case IF_PSD: return _T("PSD");
		case IF_ICO: return _T("ICO");
		case IF_TGA: return _T("TGA");
		case IF_CameraRAW: return CNLS::GetString(_T("Camera RAW"));
		case IF_JPEG_Embedded: return CNLS::GetString(_T("JPEG preview of a camera RAW file"));
		case IF_WIC: return CNLS::GetString(_T("Windows Imaging Component (WIC)"));
		case IF_CLIPBOARD: return CNLS::GetString(_T("Clipboard"));
		default: return CNLS::GetString(_T("unknown"));
	}
}

static CString FormatString(LPCTSTR sFormatKey, LPCTSTR sArg1, LPCTSTR sArg2 = NULL) {
	CString s;
	if (sArg2 == NULL) {
		s.Format(CNLS::GetString(sFormatKey), sArg1);
	} else {
		s.Format(CNLS::GetString(sFormatKey), sArg1, sArg2);
	}
	return s;
}

static void AddLine(CString& sText, LPCTSTR sKey, const CString& sValue) {
	sText += CString(CNLS::GetString(sKey)) + _T(": ") + sValue + _T("\n");
}

// "converted to 16-bit (or 8-bit) Rec.2020 working space" sources (see ICCProfileTransform::EColorSource)
static CString GetWorkingSpaceSourceText(LPCTSTR sFormat16, LPCTSTR sFormat8, bool b16Bit, LPCTSTR sProfileName) {
	return FormatString(b16Bit ? sFormat16 : sFormat8, sProfileName);
}

// File size as Windows shows it in the file properties, e.g. "97.7 KB (100,140 bytes)", empty if not known
static CString GetFileSizeText(LPCTSTR sFileName) {
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (sFileName == NULL || !::GetFileAttributesEx(sFileName, GetFileExInfoStandard, &data) ||
		(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		return CString();
	}
	ULONGLONG nSize = ((ULONGLONG)data.nFileSizeHigh << 32) | data.nFileSizeLow;
	// three significant digits, the others cut off as in the file properties (StrFormatByteSizeEx() is not declared
	// with WINVER 0x0501), else rounded
	TCHAR sShort[64] = { 0 };
	typedef HRESULT(WINAPI* StrFormatByteSizeExFunc)(ULONGLONG ull, int flags, PWSTR pszBuf, UINT cchBuf);
	const int SFBS_TRUNCATE_UNDISPLAYED_DECIMAL_DIGITS = 0x0002;
	HMODULE hShlwapi = ::GetModuleHandle(_T("shlwapi.dll"));
	StrFormatByteSizeExFunc pStrFormatByteSizeEx = (hShlwapi == NULL) ? NULL : (StrFormatByteSizeExFunc)::GetProcAddress(hShlwapi, "StrFormatByteSizeEx");
	if (pStrFormatByteSizeEx == NULL || FAILED(pStrFormatByteSizeEx(nSize, SFBS_TRUNCATE_UNDISPLAYED_DECIMAL_DIGITS, sShort, 64))) {
		::StrFormatByteSizeW((LONGLONG)nSize, sShort, 64);
	}
	// the bytes with the thousands separator of the user locale
	CString sBytes;
	sBytes.Format(_T("%I64u"), nSize);
	TCHAR sThousand[8] = _T(","), sDecimal[8] = _T(".");
	::GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, sThousand, 8);
	::GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, sDecimal, 8);
	NUMBERFMT format = { 0, 0, 3, sDecimal, sThousand, 1 };
	TCHAR sGrouped[64];
	if (::GetNumberFormat(LOCALE_USER_DEFAULT, 0, sBytes, &format, sGrouped, 64) > 0) {
		sBytes = sGrouped;
	}
	return FormatString(_T("%s (%s bytes)"), sShort, sBytes);
}

// Width and height, e.g. "100 x 200"
static CString GetDimensionsText(CSize size) {
	CString s;
	s.Format(_T("%d x %d"), size.cx, size.cy);
	return s;
}

// "8-bit image", "16-bit image", "10-bit image loaded as 16-bit image" or "16-bit image loaded as 8-bit image": the bits
// per channel in the file and of the pixels the colors are calculated from (the 8 bit pixels or the 16 bit copy)
static CString GetImageBitsText(int nFileBits, int nLoadedBits) {
	CString sFileBits, sLoadedBits;
	sFileBits.Format(_T("%d"), nFileBits);
	sLoadedBits.Format(_T("%d"), nLoadedBits);
	return (nFileBits == nLoadedBits) ? FormatString(_T("%s-bit image"), sFileBits) :
		FormatString(_T("%s-bit image loaded as %s-bit image"), sFileBits, sLoadedBits);
}

// How the colors of the current view are calculated from the pixels of the image file, the steps separated by commas:
// - precise: converted to the display in floating point by the high quality resampler or at 100% (PreciseDisplayColors=true,
//   see CJPEGImage::GetDisplayRenderTransform()), from the 16 bit or float copy of the pixels or from the 8 bit pixels
//   decoded to linear light
// - not precise: the 8 bit pixels, resampled in linear light with high quality (encoded again to 8 bit), not resampled or
//   resampled with low quality, then converted to the display in 8 bit when painted (if not sRGB to sRGB)
// bWorkingSpace: the image was converted to the Rec.2020 working space when loaded (CMYK, Lab, camera RAW, the ICC
// profile of the original of lossy JPEG XL images).
static CString GetProcessingText(CJPEGImage* pImage, const CDisplayRenderTransform* pTransform, bool bPaintConversion, bool bWorkingSpace) {
	CString sText;
	auto Add = [&sText](const CString& sStep) {
		if (!sText.IsEmpty()) {
			sText += _T(", ");
		}
		sText += sStep;
	};
	CJPEGImage::EViewKind eView = pImage->GetViewKind();
	bool bImageCurve = pImage->HasProfileToneCurve();
	if (pTransform != NULL) {
		bool bPrecisePixels = pImage->DIBUsesPrecisePixels();
		CJPEGImage::EPreciseFormat ePreciseFormat = pImage->GetPreciseFormat();
		if (bPrecisePixels && ePreciseFormat == CJPEGImage::PRECISE_LINEAR_FLOAT) {
			Add(CNLS::GetString(_T("image to linear space conversion")));
		} else if (bPrecisePixels && (ePreciseFormat == CJPEGImage::PRECISE_WORKING_SPACE_BGR16 || bWorkingSpace)) {
			Add(CNLS::GetString(_T("image to 16-bit Rec. 2020 with sRGB curve conversion")));
			Add(CNLS::GetString(_T("sRGB curve decoding")));
		} else if (bWorkingSpace) {
			// no 16 bit copy of the pixels
			Add(CNLS::GetString(_T("image to 8-bit Rec. 2020 with sRGB curve conversion")));
			Add(CNLS::GetString(_T("sRGB curve decoding")));
		} else {
			Add(GetImageBitsText(pImage->GetSourceBitDepth(), bPrecisePixels ? 16 : 8));
			// an image profile with lookup tables: decoded as if sRGB-encoded (see CDisplayRenderTransform::IsEncodeSRGB())
			Add(CNLS::GetString((bImageCurve && !pTransform->IsEncodeSRGB()) ? _T("image curve decoding") : _T("sRGB curve decoding")));
		}
		Add(CNLS::GetString((eView == CJPEGImage::VIEW_ONE_TO_ONE) ? _T("no resampling") : _T("high quality resampling")));
		Add(CNLS::GetString((pTransform->MatrixShaperStatus() == CDisplayRenderTransform::MatrixShaperUsed) ?
			_T("linear space to display conversion (fast path)") : _T("linear space to display conversion (Little CMS float)")));
	} else {
		Add(bWorkingSpace ? CString(CNLS::GetString(_T("image to 8-bit Rec. 2020 with sRGB curve conversion"))) : GetImageBitsText(pImage->GetSourceBitDepth(), 8));
		switch (eView) {
			case CJPEGImage::VIEW_ONE_TO_ONE:
				Add(CNLS::GetString(_T("no resampling")));
				break;
			case CJPEGImage::VIEW_HIGH_QUALITY:
				Add(CNLS::GetString(bImageCurve ? _T("image curve decoding") : _T("sRGB curve decoding")));
				Add(CNLS::GetString(_T("high quality resampling")));
				Add(CNLS::GetString(bWorkingSpace ? _T("sRGB curve encoding to 8-bit Rec. 2020 with sRGB curve") :
					bImageCurve ? _T("image curve encoding to 8-bit image space") : _T("sRGB curve encoding to 8-bit image space")));
				break;
			default:
				Add(CNLS::GetString(_T("low quality resampling in 8-bit image space")));
				break;
		}
		if (bPaintConversion) {
			Add(CNLS::GetString(bWorkingSpace ? _T("8-bit Rec. 2020 with sRGB curve to display conversion") : _T("8-bit image space to display conversion")));
		} else {
			Add(CNLS::GetString(_T("no output conversion (sRGB to sRGB)")));
		}
	}
	return sText;
}

// What JPEGView knows about the colors of the current image and how it converts them to the display: the settings for
// it, the file size and the dimensions, the color source of the image (see ICCProfileTransform::EColorSource), its
// profile, the display profile, how the pixels are converted to the display (matrix/TRC fast path or Little CMS in
// floating point with PreciseDisplayColors=true, see SetMatrixShaper() in ICCProfileTransform.cpp, or Little CMS in
// 8 bit when painted), how the colors of the current view are calculated (see GetProcessingText()) and the causes of
// reduced color accuracy.
// sFileName: file name of the image (for the archive type of images in archives), can be NULL. sFileSize: the file
// size text (see GetFileSizeText()), empty if not shown.
static CString GetDisplayColorsText(CJPEGImage* pImage, LPCTSTR sFileName, const CString& sFileSize) {
	CSettingsProvider& sp = CSettingsProvider::This();
	CString sText;
	const CDisplayRenderTransform* pTransform = NULL;
	bool bPaintConversion = false;
	bool bWorkingSpace = false;

	AddLine(sText, _T("PreciseDisplayColors"), sp.PreciseDisplayColors() ? _T("true") : _T("false"));
	AddLine(sText, _T("LinearFloatWorkingSpace"), sp.LinearFloatWorkingSpace() ? _T("true") : _T("false"));

	if (pImage != NULL) {
		sText += _T("\n");
		if (!sFileSize.IsEmpty()) {
			AddLine(sText, _T("File size"), sFileSize);
		}
		AddLine(sText, _T("Image dimensions"), GetDimensionsText(pImage->OrigSize()));
		if (pImage->GetFullTargetSize().cx > 0) {
			AddLine(sText, _T("Rendered dimensions"), GetDimensionsText(pImage->GetFullTargetSize()));
		}
		sText += _T("\n");

		const ICCProfilePtr& profile = pImage->GetICCProfile();
		bool bProfile = profile != NULL && !profile->empty();
		pTransform = pImage->DIBRenderTransform();
		bPaintConversion = pTransform == NULL && CDisplayColorProfile::GetTransform(profile) != NULL;

		// Image format, with the archive type
		CString sFormat = GetImageFormatName(pImage->GetImageFormat());
		if (pImage->IsContainer() && sFileName != NULL) {
			CString sExtension = ::PathFindExtension(sFileName);
			sExtension.TrimLeft(_T('.'));
			sExtension.MakeUpper();
			if (!sExtension.IsEmpty()) {
				sFormat = FormatString(_T("%s in %s"), sFormat, sExtension);
			}
		}
		AddLine(sText, _T("Image format"), sFormat);

		// Image color source
		CString sSource;
		const ICCProfileTransform::CColorSource& source = pImage->GetColorSource();
		bool b16Bit = pImage->HasPrecisePixels();
		// high precision copy of CMYK and Lab images as float linear light (LinearFloatWorkingSpace=true)
		bool bLinearFloat = b16Bit && pImage->GetPreciseFormat() == CJPEGImage::PRECISE_LINEAR_FLOAT;
		if (!sp.UseImageColorProfiles()) {
			sSource = CNLS::GetString(_T("not used (ImageColorProfile=false), treated as sRGB"));
		} else if (!ICCProfileTransform::IsAvailable()) {
			sSource = CNLS::GetString(_T("not used (lcms2.dll not found), treated as sRGB"));
		} else {
			switch (source.Source) {
				case ICCProfileTransform::COLOR_SOURCE_CMYK:
					if (bLinearFloat) {
						sSource = source.ProfileName.IsEmpty() ?
							CString(CNLS::GetString(_T("CMYK, converted to 32-bit float linear Rec.2020 working space"))) :
							FormatString(_T("CMYK (%s), converted to 32-bit float linear Rec.2020 working space"), source.ProfileName);
					} else {
						sSource = source.ProfileName.IsEmpty() ?
							GetWorkingSpaceSourceText(_T("CMYK, converted to 16-bit Rec.2020 working space"), _T("CMYK, converted to 8-bit Rec.2020 working space"), b16Bit, NULL) :
							GetWorkingSpaceSourceText(_T("CMYK (%s), converted to 16-bit Rec.2020 working space"), _T("CMYK (%s), converted to 8-bit Rec.2020 working space"), b16Bit, source.ProfileName);
					}
					break;
				case ICCProfileTransform::COLOR_SOURCE_LAB:
					sSource = CNLS::GetString(bLinearFloat ? _T("Lab, converted to 32-bit float linear Rec.2020 working space") :
						b16Bit ? _T("Lab, converted to 16-bit Rec.2020 working space") : _T("Lab, converted to 8-bit Rec.2020 working space"));
					break;
				case ICCProfileTransform::COLOR_SOURCE_CAMERA:
					sSource = CNLS::GetString(b16Bit ? _T("Camera colors, converted to 16-bit Rec.2020 working space") : _T("Camera colors, converted to 8-bit Rec.2020 working space"));
					break;
				case ICCProfileTransform::COLOR_SOURCE_JXL_ORIGINAL:
					sSource = source.ProfileName.IsEmpty() ?
						GetWorkingSpaceSourceText(_T("ICC profile of the original, converted to 16-bit Rec.2020 working space"), _T("ICC profile of the original, converted to 8-bit Rec.2020 working space"), b16Bit, NULL) :
						GetWorkingSpaceSourceText(_T("ICC profile of the original (%s), converted to 16-bit Rec.2020 working space"), _T("ICC profile of the original (%s), converted to 8-bit Rec.2020 working space"), b16Bit, source.ProfileName);
					break;
				// color information given by values: what it is recognized as (e.g. sRGB), then the values
				case ICCProfileTransform::COLOR_SOURCE_NCLX:
					sSource = FormatString(_T("nclx (%s)"), source.Details);
					break;
				case ICCProfileTransform::COLOR_SOURCE_BITSTREAM_CICP:
					sSource = FormatString(_T("CICP in the image bitstream (%s)"), source.Details);
					break;
				case ICCProfileTransform::COLOR_SOURCE_CICP:
					sSource = FormatString(_T("cICP chunk (%s)"), source.Details);
					break;
				case ICCProfileTransform::COLOR_SOURCE_PNG_SRGB:
					sSource = FormatString(_T("sRGB chunk (%s)"), source.Details);
					break;
				case ICCProfileTransform::COLOR_SOURCE_GAMA_CHRM:
					sSource = FormatString(_T("gAMA/cHRM chunks (%s)"), source.Details);
					break;
				case ICCProfileTransform::COLOR_SOURCE_JXL_ENCODING:
					sSource = FormatString(_T("JPEG XL color encoding (%s)"), source.Details);
					break;
				case ICCProfileTransform::COLOR_SOURCE_EXIF_ADOBE_RGB:
					sSource = CNLS::GetString(_T("Adobe RGB marked in EXIF data"));
					break;
				case ICCProfileTransform::COLOR_SOURCE_GDIPLUS:
					sSource = CNLS::GetString(_T("converted to sRGB when loaded (GDI+ color management)"));
					break;
				default:
					if (bProfile) {
						sSource = CNLS::GetString(_T("embedded ICC profile"));
					} else {
						sSource = CNLS::GetString(_T("none, treated as sRGB"));
					}
					break;
			}
		}
		AddLine(sText, _T("Image color source"), sSource);

		// Image profile name and type
		if (bProfile) {
			CString sType;
			switch (ICCProfileTransform::GetProfileModel(profile)) {
				case ICCProfileTransform::PROFILE_MODEL_MATRIX_SRGB_CURVE: sType = CNLS::GetString(_T("matrix/TRC, sRGB tone curve")); break;
				case ICCProfileTransform::PROFILE_MODEL_MATRIX_OTHER_CURVE: sType = CNLS::GetString(_T("matrix/TRC, other tone curve")); break;
				default: sType = CNLS::GetString(_T("lookup tables")); break;
			}
			AddLine(sText, _T("Image profile name"), ICCProfileTransform::GetProfileName(profile));
			AddLine(sText, _T("Image profile type"), sType);
		}

		// image converted to the Rec.2020 working space when loaded (for GetProcessingText())
		bWorkingSpace = sp.UseImageColorProfiles() && ICCProfileTransform::IsAvailable() &&
			(source.Source == ICCProfileTransform::COLOR_SOURCE_CMYK || source.Source == ICCProfileTransform::COLOR_SOURCE_LAB ||
			 source.Source == ICCProfileTransform::COLOR_SOURCE_CAMERA || source.Source == ICCProfileTransform::COLOR_SOURCE_JXL_ORIGINAL);
	}

	// Display profile
	const CString& sProfileName = CDisplayColorProfile::ActiveProfileName();
	CString sDisplayType;
	if (!CDisplayColorProfile::IsEnabled()) {
		sDisplayType = CNLS::GetString(_T("none (lcms2.dll not found), colors not converted"));
	} else if (!sProfileName.IsEmpty()) {
		sDisplayType = CNLS::GetString(CDisplayColorProfile::IsActiveProfileLUT() ? _T("lookup tables") : _T("matrix/TRC"));
	} else {
		switch (CDisplayColorProfile::SRGBReason()) {
			case CDisplayColorProfile::SRGB_SettingOff:
				sDisplayType = CNLS::GetString(_T("none (DisplayColorProfile=false), treated as sRGB"));
				break;
			case CDisplayColorProfile::SRGB_AdvancedColor:
				sDisplayType = CNLS::GetString(_T("none, Windows manages the colors (HDR or \"Automatically manage color for apps\"), treated as sRGB"));
				break;
			default:
				if (!sp.DisplayColorProfilePath().IsEmpty()) {
					sDisplayType = FormatString(_T("none, the profile file cannot be used (%s), treated as sRGB"), sp.DisplayColorProfilePath());
				} else {
					sDisplayType = CNLS::GetString(_T("none (no profile assigned in Windows), treated as sRGB"));
				}
				break;
		}
	}
	if (CDisplayColorProfile::IsEnabled() && !sProfileName.IsEmpty()) {
		AddLine(sText, _T("Display profile name"), sProfileName);
	}
	AddLine(sText, _T("Display profile type"), sDisplayType);

	// Display conversion
	if (pImage != NULL) {
		CString sConversion, sDifference, sTolerance;
		sTolerance.Format(_T("%g"), CDisplayRenderTransform::MatrixShaperTolerance());
		if (pTransform != NULL) {
			// converted to the display by the resampler (or at 1:1 by CBasicProcessing::CopyToDisplay())
			sDifference.Format(_T("%.7f"), pTransform->MatrixShaperMaxDifference());
			switch (pTransform->MatrixShaperStatus()) {
				case CDisplayRenderTransform::MatrixShaperUsed:
					sConversion = FormatString(_T("fast path (max diff %s <= %s)"), sDifference, sTolerance);
					break;
				case CDisplayRenderTransform::MatrixShaperCheckFailed:
					sConversion = FormatString(_T("Little CMS, float (fast path max diff %s > %s)"), sDifference, sTolerance);
					break;
				case CDisplayRenderTransform::MatrixShaperImageProfileLUT:
					sConversion = CNLS::GetString(_T("Little CMS, float (the image profile has lookup tables)"));
					break;
				case CDisplayRenderTransform::MatrixShaperDisplayProfileLUT:
					sConversion = CNLS::GetString(_T("Little CMS, float (the display profile has lookup tables)"));
					break;
				default:
					sConversion = CNLS::GetString(_T("Little CMS, float (no fast path: a matrix or tone curve cannot be inverted)"));
					break;
			}
		} else if (bPaintConversion) {
			// converted when painted (see CMainDlg::ConvertDIBForDisplay())
			sConversion = CNLS::GetString(_T("Little CMS, 8 bit, when painted"));
		} else {
			sConversion = CNLS::GetString(_T("none"));
		}
		AddLine(sText, _T("Display conversion"), sConversion);

		// Current color management processing
		AddLine(sText, _T("Current color management processing"), GetProcessingText(pImage, pTransform, bPaintConversion, bWorkingSpace));

		// Causes of reduced color accuracy, as the red warning on the image (PreciseDisplayColors=true)
		std::vector<CString> causes = HelpersGUI::GetAccuracyLossCauses(pImage->GetAccuracyLoss());
		if (!causes.empty()) {
			CString sCauses;
			for (size_t i = 0; i < causes.size(); i++) {
				if (i > 0) {
					sCauses += _T(", ");
				}
				sCauses += causes[i];
			}
			AddLine(sText, _T("Reduced color accuracy"), sCauses);
		}
	}
	sText.TrimRight(_T("\n"));
	return sText;
}

//////////////////////////////////////////////////////////////////////////////////////////////
// CAboutDlg
//////////////////////////////////////////////////////////////////////////////////////////////

CAboutDlg::CAboutDlg(CMainDlg* pMainDlg) : m_richEdit(this, 1), m_btnClose(this, 1) {
	m_pMainDlg = pMainDlg;
	m_hRichEditModule = ::LoadLibrary(_T("RICHED32.DLL"));
	m_bUpdatePending = false;
	m_pFileSizeImage = NULL;
}

CAboutDlg::~CAboutDlg(void) {
	if (m_hRichEditModule != NULL) {
		::FreeLibrary(m_hRichEditModule);
	}
}

void CAboutDlg::RequestUpdate() {
	if (m_hWnd != NULL && !m_bUpdatePending) {
		m_bUpdatePending = true;
		SetTimer(UPDATE_TIMER_ID, UPDATE_DELAY_MS);
	}
}

void CAboutDlg::UpdateDisplayColors() {
	CJPEGImage* pImage = m_pMainDlg->GetCurrentImage();
	LPCTSTR sFileName = (pImage != NULL) ? m_pMainDlg->CurrentFileName(false) : NULL;
	CString sFileNameKey = (sFileName != NULL) ? sFileName : _T("");
	if (pImage != m_pFileSizeImage || sFileNameKey != m_sFileSizeFileName) {
		m_pFileSizeImage = pImage;
		m_sFileSizeFileName = sFileNameKey;
		m_sFileSize = (pImage == NULL || pImage->IsClipboardImage()) ? CString() : GetFileSizeText(sFileName);
	}
	CString sText = GetDisplayColorsText(pImage, sFileName, m_sFileSize);
	if (sText != m_sDisplayColors) {
		m_sDisplayColors = sText;
		m_lblDisplayColors.SetWindowText(m_sDisplayColors);
	}
}

LRESULT CAboutDlg::OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	CenterWindow(GetParent());

	HICON hIconSmall = (HICON)::LoadImage(_Module.GetResourceInstance(), MAKEINTRESOURCE(IDR_MAINFRAME), 
		IMAGE_ICON, ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED);
	SetIcon(hIconSmall, FALSE);

#ifdef _DEBUG
	// the debug version does not require localized title strings
	LPCTSTR sTitle = _T("About JPEGView (Debug version, 64-bit)...");
#else
	LPCTSTR sTitle = CNLS::GetString(_T("About JPEGView (64-bit version)..."));
#endif
	this->SetWindowText(sTitle);

	m_lblVersion.Attach(GetDlgItem(IDC_JPEGVIEW));
	m_lblSIMD.Attach(GetDlgItem(IDC_SIMDMODE));
	m_lblNumCores.Attach(GetDlgItem(IDC_NUMCORES));
	m_lblDisplayColors.Attach(GetDlgItem(IDC_DISPLAYCOLORS));
	m_richEdit.SubclassWindow(GetDlgItem(IDC_LICENSE));
	m_btnClose.SubclassWindow(GetDlgItem(IDC_CLOSE));
	m_lblIcon.Attach(GetDlgItem(IDC_ICONJPEGVIEW));

	m_lblVersion.SetWindowText(CString(_T("JPEGView ")) + JPEGVIEW_VERSION);

	m_lblSIMD.SetWindowText(CString(CNLS::GetString(_T("SIMD mode used"))) + _T(": ") + GetSIMDModeString());
	TCHAR sNumCores[16];
	TCHAR sNumCoresTotal[16];
	_sntprintf_s(sNumCores, 16, 16, _T("%d"), CSettingsProvider::This().NumberOfCoresToUse());
	_sntprintf_s(sNumCoresTotal, 16, 16, _T("%d"), Helpers::NumConcurrentThreads());
	m_lblNumCores.SetWindowText(CString(CNLS::GetString(_T("Number of CPU cores used"))) + _T(": ") + sNumCores + _T(" / ") + sNumCoresTotal);
	UpdateDisplayColors();
	m_btnClose.SetWindowText(CNLS::GetString(_T("Close")));

	m_richEdit.SetBackgroundColor(::GetSysColor(COLOR_3DFACE));
	m_richEdit.SetAutoURLDetect(TRUE);
	m_richEdit.SetWindowText(CString(CNLS::GetString(_T("Licensed under the GNU general public license (GPL), see readme file for details"))) + 
		_T(": README\n\n") +
		CNLS::GetString(_T("Home page of this fork")) +
		_T(":\nhttps://github.com/adusamr/jpegview\n\n") +
		CNLS::GetString(_T("This fork is based on")) +
		_T(":\nhttps://github.com/KrokusPokus/JPEGView_L\n\n") +
		CNLS::GetString(_T("Home page of the original project")) +
		_T(":\nhttps://github.com/sylikc/jpegview"));
	m_richEdit.SetEventMask(ENM_LINK);

	// From: https://github.com/aviscaerulea/jpegview-nt.git
	FINDTEXT ft;
	ft.chrg.cpMin = 0;
	ft.chrg.cpMax = -1;
	ft.lpstrText = _T("README");
	LRESULT pos = m_richEdit.SendMessage(EM_FINDTEXT, FR_DOWN, (LPARAM)&ft);
	if (pos != -1) {
		CHARRANGE cr;
		cr.cpMin = (LONG)pos;
		cr.cpMax = (LONG)pos + (LONG)_tcslen(_T("README"));
		m_richEdit.SendMessage(EM_EXSETSEL, 0, (LPARAM)&cr);

		CHARFORMAT2 cf;
		memset(&cf, 0, sizeof(cf));
		cf.cbSize = sizeof(CHARFORMAT2);
		cf.dwMask = CFM_LINK;
		cf.dwEffects = CFE_LINK;
		m_richEdit.SendMessage(EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);

		cr.cpMin = 0;
		cr.cpMax = 0;
		m_richEdit.SendMessage(EM_EXSETSEL, 0, (LPARAM)&cr);
	}

	HICON hIconLarge = (HICON)::LoadImage(_Module.GetResourceInstance(), MAKEINTRESOURCE(IDR_MAINFRAME),
		IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR | LR_SHARED);
	m_lblIcon.SetIcon(hIconLarge);

	return TRUE;
}

LRESULT CAboutDlg::OnCloseDialog(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	DestroyWindow(); // the main window deletes the object (see CMainDlg::CloseAboutDlg())
	return 0;
}

LRESULT CAboutDlg::OnClose(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	DestroyWindow();
	return 0;
}

LRESULT CAboutDlg::OnTimer(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& bHandled) {
	if (wParam != UPDATE_TIMER_ID) {
		bHandled = FALSE;
		return 0;
	}
	KillTimer(UPDATE_TIMER_ID);
	m_bUpdatePending = false;
	UpdateDisplayColors();
	return 0;
}

LRESULT CAboutDlg::OnControlKeyDown(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& bHandled) {
	switch (wParam) {
		case VK_ESCAPE:
		case VK_RETURN:
			// closed after this message, not while the control handles it
			PostMessage(WM_CLOSE);
			return 0;
		case VK_TAB:
			{
				HWND hNext = GetNextDlgTabItem(::GetFocus(), (::GetKeyState(VK_SHIFT) & 0x8000) != 0);
				if (hNext != NULL) {
					::SetFocus(hNext);
				}
			}
			return 0;
	}
	bHandled = FALSE;
	return 0;
}

LRESULT CAboutDlg::OnControlChar(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& bHandled) {
	// the characters of the keys handled in OnControlKeyDown()
	if (wParam != VK_ESCAPE && wParam != VK_RETURN && wParam != VK_TAB) {
		bHandled = FALSE;
	}
	return 0;
}

LRESULT CAboutDlg::OnLinkClicked(WPARAM wParam, LPNMHDR lpnmhdr, BOOL& bHandled) {
	ENLINK* pLink = (ENLINK*) lpnmhdr;
	if (pLink->msg == WM_LBUTTONUP) {
		int nLen = pLink->chrg.cpMax - pLink->chrg.cpMin;
		TCHAR* pTextLink = new TCHAR[nLen + 1];
		m_richEdit.GetTextRange(pLink->chrg.cpMin, pLink->chrg.cpMax, pTextLink);
		CString sReadmeFileName = GetReadmeFileName();
		if (_tcscmp(pTextLink, _T("README")) == 0) {
			// From: https://github.com/aviscaerulea/jpegview-nt.git
			::ShellExecute(m_hWnd, _T("open"), CString(CSettingsProvider::This().GetEXEPath()) + _T("\\") + sReadmeFileName,
				NULL, CSettingsProvider::This().GetEXEPath(), SW_SHOW);
		} else if (_tcsstr(pTextLink, sReadmeFileName) != NULL) {
			::ShellExecute(m_hWnd, _T("open"), CString(CSettingsProvider::This().GetEXEPath()) + _T("\\") + sReadmeFileName,
				NULL, CSettingsProvider::This().GetEXEPath(), SW_SHOW);
		} else {
			::ShellExecute(m_hWnd, _T("open"), pTextLink, NULL, NULL, SW_SHOW);
		}
		delete[] pTextLink;
	}
	return 0;
}