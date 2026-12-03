#include "Page.h"

#include <commctrl.h>
#include <cstring>

namespace
{

const wchar_t *const CLASS_NAME = L"TsipLdapPage";

enum
{
	ID_EDIT = 101,
	ID_STATUS,
	ID_LIST
};

enum
{
	TIMER_SEARCH = 1,
	SEARCH_DELAY_MS = 300
};

// context menu commands: phone index added
enum
{
	CMD_CALL = 2000,
	CMD_MESSAGE = 3000,
	CMD_COPY = 4000,
	CMD_COPY_NAME = 5000,
	CMD_MAX_PHONES = 100
};

const int MARGIN = 4;
const int EDIT_HEIGHT = 22;
const int STATUS_HEIGHT = 18;

std::wstring ToWide(const std::string &utf8)
{
	if (utf8.empty())
		return std::wstring();
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
	if (len <= 0)
		return std::wstring();
	std::wstring w(len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &w[0], len);
	w.resize(len - 1);
	return w;
}

std::string ToUtf8(const std::wstring &w)
{
	if (w.empty())
		return std::string();
	int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
	if (len <= 1)
		return std::string();
	std::string s(len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], len, NULL, NULL);
	s.resize(len - 1);
	return s;
}

std::string Trim(const std::string &s)
{
	size_t b = s.find_first_not_of(" \t");
	if (b == std::string::npos)
		return std::string();
	size_t e = s.find_last_not_of(" \t");
	return s.substr(b, e - b + 1);
}

std::string JoinPhones(const LdapEntry &e)
{
	std::string s;
	for (size_t i = 0; i < e.phones.size(); i++)
	{
		if (i)
			s += ", ";
		s += e.phones[i].number;
	}
	return s;
}

HINSTANCE ModuleInstance(void)
{
	HINSTANCE self = NULL;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&ModuleInstance), &self);
	return self;
}

bool classRegistered = false;

}	// namespace

Page::Page(void): wnd(NULL), edit(NULL), status(NULL), list(NULL), font(NULL), editOrigProc(NULL), actions(NULL), currentSeq(0), showingLocal(false)
{}

Page::~Page()
{
	Destroy();
}

bool Page::Create(HWND parent, int width, int height, Actions *a)
{
	actions = a;
	currentSeq = 0;
	lastText.clear();
	shown.clear();
	showingLocal = false;

	INITCOMMONCONTROLSEX icc;
	icc.dwSize = sizeof(icc);
	icc.dwICC = ICC_LISTVIEW_CLASSES;
	InitCommonControlsEx(&icc);

	const HINSTANCE self = ModuleInstance();
	if (!classRegistered)
	{
		WNDCLASSEXW wc;
		memset(&wc, 0, sizeof(wc));
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = WndProc;
		wc.hInstance = self;
		wc.hCursor = LoadCursor(NULL, IDC_ARROW);
		wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
		wc.lpszClassName = CLASS_NAME;
		if (!RegisterClassExW(&wc))
			return false;
		classRegistered = true;
	}

	wnd = CreateWindowExW(0, CLASS_NAME, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
		0, 0, width, height, parent, NULL, self, this);
	return wnd != NULL;
}

void Page::Destroy(void)
{
	if (wnd)
	{
		DestroyWindow(wnd);
		wnd = NULL;
	}
	if (classRegistered)
	{
		UnregisterClassW(CLASS_NAME, ModuleInstance());
		classRegistered = false;
	}
	actions = NULL;
}

LRESULT CALLBACK Page::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	Page *self = reinterpret_cast<Page*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
	if (msg == WM_NCCREATE)
	{
		CREATESTRUCT *cs = reinterpret_cast<CREATESTRUCT*>(lParam);
		self = static_cast<Page*>(cs->lpCreateParams);
		SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		self->wnd = hwnd;
	}
	if (!self)
		return DefWindowProc(hwnd, msg, wParam, lParam);
	LRESULT r = self->OnMessage(msg, wParam, lParam);
	if (msg == WM_NCDESTROY)
	{
		SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
		self->wnd = NULL;
	}
	return r;
}

/** Edit subclass: Enter = search now, Down = go to the list */
LRESULT CALLBACK Page::EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	Page *self = reinterpret_cast<Page*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
	if (self == NULL)
		return DefWindowProcW(hwnd, msg, wParam, lParam);
	WNDPROC orig = self->editOrigProc;
	if (msg == WM_KEYDOWN && wParam == VK_RETURN)
	{
		KillTimer(self->wnd, TIMER_SEARCH);
		self->StartSearch();
		return 0;
	}
	if (msg == WM_KEYDOWN && wParam == VK_DOWN && !self->shown.empty())
	{
		SetFocus(self->list);
		if (self->SelectedIndex() < 0)
			ListView_SetItemState(self->list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
		return 0;
	}
	if (msg == WM_CHAR && (wParam == '\r' || wParam == '\n'))
		return 0;	// no beep
	if (msg == WM_NCDESTROY)
	{
		SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
		SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
	}
	return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

LRESULT Page::OnMessage(UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_CREATE: {
		HINSTANCE inst = reinterpret_cast<CREATESTRUCT*>(lParam)->hInstance;
		font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
		edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
			0, 0, 10, 10, wnd, reinterpret_cast<HMENU>(ID_EDIT), inst, NULL);
		SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search: name or number"));
		SetWindowLongPtr(edit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
		editOrigProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditProc)));
		status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX,
			0, 0, 10, 10, wnd, reinterpret_cast<HMENU>(ID_STATUS), inst, NULL);
		list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA,
			0, 0, 10, 10, wnd, reinterpret_cast<HMENU>(ID_LIST), inst, NULL);
		ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
		static const struct { const wchar_t *title; int width; } columns[] = {
			{ L"Name", 140 }, { L"Phone", 130 }, { L"Company", 100 }, { L"Department", 100 }
		};
		for (int i = 0; i < 4; i++)
		{
			LVCOLUMNW col;
			memset(&col, 0, sizeof(col));
			col.mask = LVCF_TEXT | LVCF_WIDTH;
			col.pszText = const_cast<wchar_t*>(columns[i].title);
			col.cx = columns[i].width;
			SendMessageW(list, LVM_INSERTCOLUMNW, i, reinterpret_cast<LPARAM>(&col));
		}
		SendMessage(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
		SendMessage(status, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
		SendMessage(list, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
		if (actions)
		{
			SetStatus(actions->IdleStatus());
			OnDirectoryChanged();	// local copy loaded from file: show all at once
		}
		return 0;
	}
	case WM_SIZE:
		Layout(LOWORD(lParam), HIWORD(lParam));
		return 0;
	case WM_SHOWWINDOW:
		if (wParam && edit)
			SetFocus(edit);
		break;
	case WM_COMMAND:
		if (LOWORD(wParam) == ID_EDIT && HIWORD(wParam) == EN_CHANGE)
		{
			SetTimer(wnd, TIMER_SEARCH, SEARCH_DELAY_MS, NULL);
			return 0;
		}
		break;
	case WM_TIMER:
		if (wParam == TIMER_SEARCH)
		{
			KillTimer(wnd, TIMER_SEARCH);
			StartSearch();
			return 0;
		}
		break;
	case WM_SEARCH_DONE:
		OnSearchDone(static_cast<int>(wParam));
		return 0;
	case WM_DIRECTORY_CHANGED:
		OnDirectoryChanged();
		return 0;
	case WM_CONTEXTMENU:
		if (reinterpret_cast<HWND>(wParam) == list)
		{
			int x = static_cast<short>(LOWORD(lParam));
			int y = static_cast<short>(HIWORD(lParam));
			if (x == -1 && y == -1)
			{
				RECT rc;
				int sel = SelectedIndex();
				POINT pt = { 0, 0 };
				if (sel >= 0 && ListView_GetItemRect(list, sel, &rc, LVIR_BOUNDS))
				{
					pt.x = rc.left + 20;
					pt.y = rc.bottom;
				}
				ClientToScreen(list, &pt);
				x = pt.x;
				y = pt.y;
			}
			else
			{
				LVHITTESTINFO hit;
				memset(&hit, 0, sizeof(hit));
				hit.pt.x = x;
				hit.pt.y = y;
				ScreenToClient(list, &hit.pt);
				int i = ListView_HitTest(list, &hit);
				if (i >= 0)
					ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
			}
			ShowContextMenu(x, y);
			return 0;
		}
		break;
	case WM_NOTIFY: {
		NMHDR *nm = reinterpret_cast<NMHDR*>(lParam);
		if (nm->idFrom == ID_LIST)
		{
			if (nm->code == LVN_GETDISPINFOW)
				OnGetDispInfo(reinterpret_cast<NMLVDISPINFOW*>(lParam));
			else if (nm->code == NM_DBLCLK)
				OnCallFirst();
			else if (nm->code == LVN_KEYDOWN && reinterpret_cast<NMLVKEYDOWN*>(lParam)->wVKey == VK_RETURN)
				OnCallFirst();
		}
		return 0;
	}
	case WM_DESTROY:
		KillTimer(wnd, TIMER_SEARCH);
		break;
	}
	return DefWindowProc(wnd, msg, wParam, lParam);
}

void Page::Layout(int width, int height)
{
	if (!edit)
		return;
	MoveWindow(edit, MARGIN, MARGIN, width - 2 * MARGIN, EDIT_HEIGHT, TRUE);
	MoveWindow(status, MARGIN, MARGIN + EDIT_HEIGHT + 3, width - 2 * MARGIN, STATUS_HEIGHT - 3, TRUE);
	const int top = MARGIN + EDIT_HEIGHT + STATUS_HEIGHT;
	MoveWindow(list, 0, top, width, height > top ? height - top : 0, TRUE);
}

void Page::SetStatus(const std::string &text)
{
	if (status)
		SetWindowTextW(status, ToWide(text).c_str());
}

std::string Page::GetSearchText(void)
{
	const int len = GetWindowTextLengthW(edit);
	std::wstring w(len + 1, L'\0');
	GetWindowTextW(edit, &w[0], len + 1);
	w.resize(len);
	return Trim(ToUtf8(w));
}

/** Local copy loaded / fetched: show it (filtered with current text) if it can be used */
void Page::OnDirectoryChanged(void)
{
	if (!actions || !edit)
		return;
	std::string st;
	std::vector<LdapEntry> result;
	if (actions->LocalSearch(GetSearchText(), result, st))
	{
		currentSeq = 0;
		shown.swap(result);
		showingLocal = true;
		FillList();
		SetStatus(st);
	}
	else if (showingLocal)
	{
		// local copy is not usable anymore: start over with live search
		showingLocal = false;
		shown.clear();
		FillList();
		lastText.clear();
		currentSeq = 0;
		StartSearch();
	}
	else if (GetSearchText().empty())
	{
		SetStatus(actions->IdleStatus());
	}
}

void Page::StartSearch(void)
{
	if (!actions || !edit)
		return;
	const std::string text = GetSearchText();
	{
		std::string st;
		std::vector<LdapEntry> result;
		if (actions->LocalSearch(text, result, st))
		{
			lastText = text;
			currentSeq = 0;
			shown.swap(result);
			showingLocal = true;
			FillList();
			SetStatus(st);
			return;
		}
	}
	showingLocal = false;
	if (text == lastText && currentSeq != 0)
		return;		// e.g. Enter after the delayed search already started
	lastText = text;
	if (text.empty())
	{
		currentSeq = 0;
		shown.clear();
		FillList();
		SetStatus(actions->IdleStatus());
		return;
	}
	std::string st;
	currentSeq = actions->Search(text, st);
	if (currentSeq == 0)
	{
		shown.clear();
		FillList();
		SetStatus(st);
		lastText.clear();
		return;
	}
	SetStatus("Searching...");
}

void Page::OnSearchDone(int seq)
{
	if (!actions || seq != currentSeq)
		return;		// result of an older request
	SearchResult r = actions->GetResult();
	if (r.seq != currentSeq)
		return;
	if (!r.ok)
	{
		shown.clear();
		FillList();
		SetStatus("Error: " + r.error);
		lastText.clear();	// same text can be searched again (Enter)
		return;
	}
	shown = r.entries;
	FillList();
	char buf[128];
	if (shown.empty())
		snprintf(buf, sizeof(buf), "Nothing found.");
	else if (r.truncated)
		snprintf(buf, sizeof(buf), "First %u results - more found, refine search.", static_cast<unsigned int>(shown.size()));
	else
		snprintf(buf, sizeof(buf), "%u result(s).", static_cast<unsigned int>(shown.size()));
	SetStatus(buf);
}

int Page::SelectedIndex(void) const
{
	int i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
	return (i >= 0 && i < static_cast<int>(shown.size())) ? i : -1;
}

void Page::FillList(void)
{
	if (!list)
		return;
	// virtual list: texts are provided on demand (LVN_GETDISPINFO)
	ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
	ListView_SetItemCountEx(list, static_cast<int>(shown.size()), 0);
	if (!shown.empty())
		ListView_EnsureVisible(list, 0, FALSE);
	InvalidateRect(list, NULL, TRUE);
}

void Page::OnGetDispInfo(NMLVDISPINFOW *di)
{
	if (!(di->item.mask & LVIF_TEXT) || di->item.pszText == NULL || di->item.cchTextMax <= 0)
		return;
	const int i = di->item.iItem;
	if (i < 0 || i >= static_cast<int>(shown.size()))
	{
		di->item.pszText[0] = L'\0';
		return;
	}
	const LdapEntry &e = shown[i];
	switch (di->item.iSubItem)
	{
	case 0: dispBuf = ToWide(e.name); break;
	case 1: dispBuf = ToWide(JoinPhones(e)); break;
	case 2: dispBuf = ToWide(e.company); break;
	case 3: dispBuf = ToWide(e.department); break;
	default: dispBuf.clear(); break;
	}
	lstrcpynW(di->item.pszText, dispBuf.c_str(), di->item.cchTextMax);
}

void Page::OnCallFirst(void)
{
	int i = SelectedIndex();
	if (i < 0 || !actions || shown[i].phones.empty())
		return;
	actions->Call(shown[i], shown[i].phones[0]);
}

/** "Call: number (attribute)" for each number, then "Message: number", "Copy: number", "Copy name" */
void Page::ShowContextMenu(int x, int y)
{
	const int sel = SelectedIndex();
	if (sel < 0)
		return;
	const LdapEntry e = shown[sel];
	const size_t count = e.phones.size() < static_cast<size_t>(CMD_MAX_PHONES) ? e.phones.size() : static_cast<size_t>(CMD_MAX_PHONES);
	HMENU menu = CreatePopupMenu();
	for (size_t k = 0; k < count; k++)
	{
		const std::wstring text = L"Call: " + ToWide(e.phones[k].number) + L"  (" + ToWide(e.phones[k].attr) + L")";
		AppendMenuW(menu, MF_STRING, CMD_CALL + k, text.c_str());
	}
	if (count > 0)
		AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
	for (size_t k = 0; k < count; k++)
		AppendMenuW(menu, MF_STRING, CMD_MESSAGE + k, (L"Message: " + ToWide(e.phones[k].number)).c_str());
	if (count > 0)
		AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
	for (size_t k = 0; k < count; k++)
		AppendMenuW(menu, MF_STRING, CMD_COPY + k, (L"Copy: " + ToWide(e.phones[k].number)).c_str());
	AppendMenuW(menu, MF_STRING, CMD_COPY_NAME, L"Copy name");
	if (count == 0)
	{
		AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
		AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"(no phone number)");
	}

	if (GetDlgCtrlID(GetFocus()) == ID_EDIT)
		SetFocus(list);
	const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, wnd, NULL);
	DestroyMenu(menu);
	if (cmd == 0 || !actions)
		return;
	if (cmd == CMD_COPY_NAME)
		CopyToClipboard(e.name);
	else if (cmd >= CMD_CALL && cmd < CMD_CALL + CMD_MAX_PHONES && static_cast<size_t>(cmd - CMD_CALL) < count)
		actions->Call(e, e.phones[cmd - CMD_CALL]);
	else if (cmd >= CMD_MESSAGE && cmd < CMD_MESSAGE + CMD_MAX_PHONES && static_cast<size_t>(cmd - CMD_MESSAGE) < count)
		actions->Message(e, e.phones[cmd - CMD_MESSAGE]);
	else if (cmd >= CMD_COPY && cmd < CMD_COPY + CMD_MAX_PHONES && static_cast<size_t>(cmd - CMD_COPY) < count)
		CopyToClipboard(e.phones[cmd - CMD_COPY].number);
}

void Page::CopyToClipboard(const std::string &text)
{
	const std::wstring w = ToWide(text);
	if (!OpenClipboard(wnd))
		return;
	EmptyClipboard();
	HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
	if (mem)
	{
		void *p = GlobalLock(mem);
		memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
		GlobalUnlock(mem);
		if (!SetClipboardData(CF_UNICODETEXT, mem))
			GlobalFree(mem);
	}
	CloseClipboard();
}
