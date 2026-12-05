// About dialog
/////////////////////////////////////////////////////////////////////////////

#pragma once

#include "resource.h"

class CJPEGImage;
class CMainDlg;

// About dialog. Modeless (created with Create(), owned by the main window): the main window can be used while it is
// open, and its colors section follows the image and the view shown in the main window (see RequestUpdate()).
class CAboutDlg : public CDialogImpl<CAboutDlg>
{
public:
	enum { IDD = IDD_ABOUT };

	BEGIN_MSG_MAP(CAboutDlg)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		MESSAGE_HANDLER(WM_CLOSE, OnClose)
		MESSAGE_HANDLER(WM_TIMER, OnTimer)
		COMMAND_ID_HANDLER(IDC_CLOSE, OnCloseDialog)
		COMMAND_ID_HANDLER(IDCANCEL, OnCloseDialog)
		NOTIFY_HANDLER(IDC_LICENSE, EN_LINK, OnLinkClicked)
	ALT_MSG_MAP(1)
		// keys of the Close button and the license text: the message loop of the main window does no dialog keyboard
		// handling (IsDialogMessage()) for a modeless dialog, so Esc, Enter and Tab are handled here
		MESSAGE_HANDLER(WM_KEYDOWN, OnControlKeyDown)
		MESSAGE_HANDLER(WM_CHAR, OnControlChar)
	END_MSG_MAP()

	LRESULT OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnClose(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnTimer(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& bHandled);
	LRESULT OnCloseDialog(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnLinkClicked(WPARAM wParam, LPNMHDR lpnmhdr, BOOL& bHandled);
	LRESULT OnControlKeyDown(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& bHandled);
	LRESULT OnControlChar(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& bHandled);

	// pMainDlg: the main window, what JPEGView knows about the colors of the image it shows (none if no image) and how it
	// converts them to the display are shown
	CAboutDlg(CMainDlg* pMainDlg);
	~CAboutDlg(void);

	// Updates the colors section to the image and view of the main window shortly (at most ten times a second). Call
	// it when the main window was painted: everything shown (image, zoom, high or low quality view, display profile)
	// changes only with a paint.
	void RequestUpdate();

private:
	enum { UPDATE_TIMER_ID = 1, UPDATE_DELAY_MS = 100 };

	void UpdateDisplayColors();

	CMainDlg* m_pMainDlg;
	HMODULE m_hRichEditModule; // the rich edit control of the license text
	bool m_bUpdatePending; // update timer running
	// file size text, read again only for another image or file (not at every update)
	const CJPEGImage* m_pFileSizeImage;
	CString m_sFileSizeFileName;
	CString m_sFileSize;
	CString m_sDisplayColors; // the colors section shown
	CStatic m_lblVersion;
	CStatic m_lblSIMD;
	CStatic m_lblNumCores;
	CStatic m_lblDisplayColors;
	CContainedWindowT<CRichEditCtrl> m_richEdit;
	CStatic m_lblIcon;
	CContainedWindowT<CButton> m_btnClose;
};
