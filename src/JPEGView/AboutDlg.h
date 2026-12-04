// About dialog
/////////////////////////////////////////////////////////////////////////////

#pragma once

#include "resource.h"

class CJPEGImage;

// About dialog
class CAboutDlg : public CDialogImpl<CAboutDlg>
{
public:
	enum { IDD = IDD_ABOUT };

	BEGIN_MSG_MAP(CAboutDlg)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		MESSAGE_HANDLER(WM_CLOSE, OnClose)
		COMMAND_ID_HANDLER(IDC_CLOSE, OnCloseDialog)
		COMMAND_ID_HANDLER(IDCANCEL, OnCloseDialog)
		NOTIFY_HANDLER(IDC_LICENSE, EN_LINK, OnLinkClicked)
	END_MSG_MAP()

	LRESULT OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnClose(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnCloseDialog(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnLinkClicked(WPARAM wParam, LPNMHDR lpnmhdr, BOOL& bHandled);

	// pCurrentImage: the image shown in the main window (NULL if none), what JPEGView knows about its colors and how it
	// converts them to the display are shown. sFileName: its file name (NULL if none)
	CAboutDlg(CJPEGImage* pCurrentImage = NULL, LPCTSTR sFileName = NULL);
	~CAboutDlg(void);

private:
	CStatic m_lblVersion;
	CStatic m_lblSIMD;
	CStatic m_lblNumCores;
	CStatic m_lblDisplayColors;
	CString m_sDisplayColors; // determined in the constructor, the image may change while the dialog is open
	CRichEditCtrl m_richEdit;
	CStatic m_lblIcon;
	CButton m_btnClose;
};
