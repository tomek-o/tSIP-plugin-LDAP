#include "SettingsDialog.h"
#include "Ldap.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{

enum
{
	IDC_STATUS = 1001,
	IDC_PRESET,
	IDC_PRESET_APPLY,
	IDC_SERVERS,
	IDC_PORT,
	IDC_SECURITY,
	IDC_VERIFY_CERT,
	IDC_AUTH,
	IDC_SIGN_SEAL,
	IDC_BIND_DN,
	IDC_PASSWORD,
	IDC_BASE_DN,
	IDC_FILTER,
	IDC_ATTR_NAME,
	IDC_ATTR_PHONES,
	IDC_ATTR_COMPANY,
	IDC_ATTR_DEPARTMENT,
	IDC_MAX_RESULTS,
	IDC_TIMEOUT,
	IDC_ACCOUNT,
	IDC_TEST,
	IDC_TEST_RESULT,
	IDC_RESOLVE_NAMES,
	IDC_CLEAR_CACHE,
	IDC_PRELOAD,
	IDC_PRELOAD_INTERVAL,
	IDC_PRELOAD_FILTER
};

// predefined window class atoms for dialog templates
enum
{
	CLS_BUTTON = 0x0080,
	CLS_EDIT = 0x0081,
	CLS_STATIC = 0x0082,
	CLS_COMBOBOX = 0x0085
};

enum Preset
{
	PRESET_AD = 0,
	PRESET_OPENLDAP,
	PRESET_FORUMSYS,
	PRESET_DEBIAN
};

const wchar_t *const TITLE = L"LDAP plugin settings";

/** \brief In-memory DLGTEMPLATE builder (as in tSIP-plugin-Neighbours) */
class DialogTemplate
{
public:
	DialogTemplate(const wchar_t *title, short cx, short cy)
	{
		AddDword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER);
		AddDword(0);
		countPos = data.size();
		AddWord(0);
		AddWord(0);
		AddWord(0);
		AddWord(cx);
		AddWord(cy);
		AddWord(0);
		AddWord(0);
		AddString(title);
		AddWord(8);
		AddString(L"MS Shell Dlg");
	}

	void AddItem(WORD cls, DWORD style, short x, short y, short cx, short cy, WORD id, const wchar_t *text)
	{
		if (data.size() % 2)
			AddWord(0);
		AddDword(style | WS_CHILD | WS_VISIBLE);
		AddDword(0);
		AddWord(x);
		AddWord(y);
		AddWord(cx);
		AddWord(cy);
		AddWord(id);
		AddWord(0xFFFF);
		AddWord(cls);
		AddString(text);
		AddWord(0);
		data[countPos]++;
	}

	void AddLabel(short x, short y, short cx, const wchar_t *text)
	{
		AddItem(CLS_STATIC, SS_LEFT, x, y + 2, cx, 10, 0xFFFF, text);
	}

	void AddEdit(short x, short y, short cx, WORD id, DWORD extraStyle = 0)
	{
		AddItem(CLS_EDIT, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP | extraStyle, x, y, cx, 12, id, L"");
	}

	LPCDLGTEMPLATEW Get(void) const
	{
		return reinterpret_cast<LPCDLGTEMPLATEW>(&data[0]);
	}

private:
	std::vector<WORD> data;
	size_t countPos;

	void AddWord(WORD w)
	{
		data.push_back(w);
	}
	void AddDword(DWORD d)
	{
		AddWord(LOWORD(d));
		AddWord(HIWORD(d));
	}
	void AddString(const wchar_t *s)
	{
		while (*s)
			AddWord(*s++);
		AddWord(0);
	}
};

struct Context
{
	Config *cfg;
	std::string status;
	std::function<void()> clearCache;
};

std::wstring ToWide(const std::string &utf8)
{
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
	if (len <= 1)
		return std::wstring();
	std::wstring w(len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &w[0], len);
	w.resize(len - 1);
	return w;
}

std::string GetTextUtf8(HWND dlg, int id)
{
	HWND wnd = GetDlgItem(dlg, id);
	int len = GetWindowTextLengthW(wnd);
	std::wstring w(len + 1, L'\0');
	GetWindowTextW(wnd, &w[0], len + 1);
	w.resize(len);
	if (w.empty())
		return std::string();
	int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
	std::string s(n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
	s.resize(n - 1);
	return s;
}

std::string Trim(const std::string &s)
{
	size_t b = s.find_first_not_of(" \t\r\n");
	if (b == std::string::npos)
		return std::string();
	size_t e = s.find_last_not_of(" \t\r\n");
	return s.substr(b, e - b + 1);
}

void SetNumber(HWND dlg, int id, long value, bool emptyIfZero = false)
{
	if (emptyIfZero && value == 0)
	{
		SetDlgItemTextW(dlg, id, L"");
		return;
	}
	wchar_t buf[32];
	swprintf(buf, sizeof(buf) / sizeof(buf[0]), L"%ld", value);
	SetDlgItemTextW(dlg, id, buf);
}

/** \return false if text is not a number in range (empty: emptyValue) */
bool GetNumber(HWND dlg, int id, long minValue, long maxValue, long emptyValue, long &value)
{
	const std::string text = Trim(GetTextUtf8(dlg, id));
	if (text.empty())
	{
		value = emptyValue;
		return true;
	}
	char *end = NULL;
	value = strtol(text.c_str(), &end, 10);
	return *end == '\0' && value >= minValue && value <= maxValue;
}

void AddComboItems(HWND dlg, int id, const wchar_t *const *items, int count)
{
	for (int i = 0; i < count; i++)
		SendDlgItemMessageW(dlg, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
}

void UpdateEnabled(HWND dlg)
{
	const int security = static_cast<int>(SendDlgItemMessageW(dlg, IDC_SECURITY, CB_GETCURSEL, 0, 0));
	const int auth = static_cast<int>(SendDlgItemMessageW(dlg, IDC_AUTH, CB_GETCURSEL, 0, 0));
	EnableWindow(GetDlgItem(dlg, IDC_VERIFY_CERT), security != Config::SECURITY_NONE);
	EnableWindow(GetDlgItem(dlg, IDC_SIGN_SEAL), auth == Config::AUTH_WINDOWS && security == Config::SECURITY_NONE);
	EnableWindow(GetDlgItem(dlg, IDC_BIND_DN), auth == Config::AUTH_SIMPLE);
	EnableWindow(GetDlgItem(dlg, IDC_PASSWORD), auth == Config::AUTH_SIMPLE);
	const bool preload = IsDlgButtonChecked(dlg, IDC_PRELOAD) == BST_CHECKED;
	EnableWindow(GetDlgItem(dlg, IDC_PRELOAD_INTERVAL), preload);
	EnableWindow(GetDlgItem(dlg, IDC_PRELOAD_FILTER), preload);
}

void WriteFields(HWND dlg, const Config &c)
{
	SetDlgItemTextW(dlg, IDC_SERVERS, ToWide(c.servers).c_str());
	SetNumber(dlg, IDC_PORT, c.port, true);
	SendDlgItemMessageW(dlg, IDC_SECURITY, CB_SETCURSEL, c.security, 0);
	CheckDlgButton(dlg, IDC_VERIFY_CERT, c.verifyCertificate ? BST_CHECKED : BST_UNCHECKED);
	SendDlgItemMessageW(dlg, IDC_AUTH, CB_SETCURSEL, c.auth, 0);
	CheckDlgButton(dlg, IDC_SIGN_SEAL, c.signSeal ? BST_CHECKED : BST_UNCHECKED);
	SetDlgItemTextW(dlg, IDC_BIND_DN, ToWide(c.bindDn).c_str());
	SetDlgItemTextW(dlg, IDC_PASSWORD, ToWide(c.password).c_str());
	SetDlgItemTextW(dlg, IDC_BASE_DN, ToWide(c.baseDn).c_str());
	SetDlgItemTextW(dlg, IDC_FILTER, ToWide(c.filter).c_str());
	SetDlgItemTextW(dlg, IDC_ATTR_NAME, ToWide(c.attrName).c_str());
	SetDlgItemTextW(dlg, IDC_ATTR_PHONES, ToWide(c.attrPhones).c_str());
	SetDlgItemTextW(dlg, IDC_ATTR_COMPANY, ToWide(c.attrCompany).c_str());
	SetDlgItemTextW(dlg, IDC_ATTR_DEPARTMENT, ToWide(c.attrDepartment).c_str());
	SetNumber(dlg, IDC_MAX_RESULTS, c.maxResults);
	SetNumber(dlg, IDC_TIMEOUT, c.timeoutSec);
	SetNumber(dlg, IDC_ACCOUNT, c.accountId);
	CheckDlgButton(dlg, IDC_RESOLVE_NAMES, c.resolveNames ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(dlg, IDC_PRELOAD, c.preload ? BST_CHECKED : BST_UNCHECKED);
	SetNumber(dlg, IDC_PRELOAD_INTERVAL, c.preloadIntervalMin);
	SetDlgItemTextW(dlg, IDC_PRELOAD_FILTER, ToWide(c.preloadFilter).c_str());
	UpdateEnabled(dlg);
}

/** \param validate show message and return false on invalid values */
bool ReadFields(HWND dlg, Config &c, bool validate)
{
	long port = 0, maxResults = 50, timeout = 10, account = -1;
	if (!GetNumber(dlg, IDC_PORT, 1, 65535, 0, port) && validate)
	{
		MessageBoxW(dlg, L"Port: enter a number 1..65535 or leave empty (389, LDAPS: 636).", TITLE, MB_ICONWARNING);
		return false;
	}
	if (!GetNumber(dlg, IDC_MAX_RESULTS, 1, 1000, 50, maxResults) && validate)
	{
		MessageBoxW(dlg, L"Max results: enter a number 1..1000.", TITLE, MB_ICONWARNING);
		return false;
	}
	if (!GetNumber(dlg, IDC_TIMEOUT, 1, 120, 10, timeout) && validate)
	{
		MessageBoxW(dlg, L"Timeout: enter a number of seconds 1..120.", TITLE, MB_ICONWARNING);
		return false;
	}
	if (!GetNumber(dlg, IDC_ACCOUNT, -1, 1000, -1, account) && validate)
	{
		MessageBoxW(dlg, L"Account: enter account index (0 = first account) or -1 for the current account.", TITLE, MB_ICONWARNING);
		return false;
	}
	const std::string filter = Trim(GetTextUtf8(dlg, IDC_FILTER));
	if (validate && filter.find("{q}") == std::string::npos)
	{
		MessageBoxW(dlg, L"Search filter has to contain {q} (replaced with the search text).", TITLE, MB_ICONWARNING);
		return false;
	}
	long preloadInterval = 60;
	if (!GetNumber(dlg, IDC_PRELOAD_INTERVAL, 5, 60 * 24 * 7, 60, preloadInterval) && validate)
	{
		MessageBoxW(dlg, L"Local copy refresh: enter a number of minutes 5..10080.", TITLE, MB_ICONWARNING);
		return false;
	}
	const std::string preloadFilter = Trim(GetTextUtf8(dlg, IDC_PRELOAD_FILTER));
	if (validate && IsDlgButtonChecked(dlg, IDC_PRELOAD) == BST_CHECKED && preloadFilter.empty())
	{
		MessageBoxW(dlg, L"Local copy: enter filter selecting all entries, e.g. (objectClass=inetOrgPerson).", TITLE, MB_ICONWARNING);
		return false;
	}
	if (validate && Trim(GetTextUtf8(dlg, IDC_ATTR_NAME)).empty())
	{
		MessageBoxW(dlg, L"Name attribute cannot be empty.", TITLE, MB_ICONWARNING);
		return false;
	}
	c.servers = Trim(GetTextUtf8(dlg, IDC_SERVERS));
	c.port = static_cast<unsigned int>(port);
	c.security = static_cast<int>(SendDlgItemMessageW(dlg, IDC_SECURITY, CB_GETCURSEL, 0, 0));
	if (c.security < Config::SECURITY_NONE || c.security > Config::SECURITY_LDAPS)
		c.security = Config::SECURITY_NONE;
	c.verifyCertificate = IsDlgButtonChecked(dlg, IDC_VERIFY_CERT) == BST_CHECKED;
	c.auth = static_cast<int>(SendDlgItemMessageW(dlg, IDC_AUTH, CB_GETCURSEL, 0, 0));
	if (c.auth < Config::AUTH_ANONYMOUS || c.auth > Config::AUTH_WINDOWS)
		c.auth = Config::AUTH_ANONYMOUS;
	c.signSeal = IsDlgButtonChecked(dlg, IDC_SIGN_SEAL) == BST_CHECKED;
	c.bindDn = Trim(GetTextUtf8(dlg, IDC_BIND_DN));
	c.password = GetTextUtf8(dlg, IDC_PASSWORD);
	c.baseDn = Trim(GetTextUtf8(dlg, IDC_BASE_DN));
	c.filter = filter;
	c.attrName = Trim(GetTextUtf8(dlg, IDC_ATTR_NAME));
	c.attrPhones = Trim(GetTextUtf8(dlg, IDC_ATTR_PHONES));
	c.attrCompany = Trim(GetTextUtf8(dlg, IDC_ATTR_COMPANY));
	c.attrDepartment = Trim(GetTextUtf8(dlg, IDC_ATTR_DEPARTMENT));
	c.maxResults = static_cast<unsigned int>(maxResults);
	c.timeoutSec = static_cast<unsigned int>(timeout);
	c.accountId = static_cast<int>(account);
	c.resolveNames = IsDlgButtonChecked(dlg, IDC_RESOLVE_NAMES) == BST_CHECKED;
	c.preload = IsDlgButtonChecked(dlg, IDC_PRELOAD) == BST_CHECKED;
	c.preloadIntervalMin = static_cast<unsigned int>(preloadInterval);
	c.preloadFilter = preloadFilter;
	return true;
}

void ApplyPreset(HWND dlg)
{
	const int preset = static_cast<int>(SendDlgItemMessageW(dlg, IDC_PRESET, CB_GETCURSEL, 0, 0));
	Config c;
	ReadFields(dlg, c, false);
	switch (preset)
	{
	case PRESET_AD:
		c.ApplyPresetActiveDirectory();
		break;
	case PRESET_OPENLDAP:
		c.ApplyPresetOpenLdap();
		break;
	case PRESET_FORUMSYS:
		c.ApplyPresetPublicForumSystems();
		break;
	case PRESET_DEBIAN:
		c.ApplyPresetPublicDebian();
		break;
	default:
		return;
	}
	WriteFields(dlg, c);
}

/** Connect + bind, then test search with text from settings to check base DN / filter / attributes */
void TestConnection(HWND dlg)
{
	Config c;
	if (!ReadFields(dlg, c, true))
		return;
	SetDlgItemTextW(dlg, IDC_TEST_RESULT, L"Testing...");
	UpdateWindow(GetDlgItem(dlg, IDC_TEST_RESULT));
	HCURSOR prev = SetCursor(LoadCursor(NULL, IDC_WAIT));

	std::string text;
	LdapClient client;
	std::string error;
	if (client.Connect(c, error) != 0)
	{
		text = "Failed: " + error;
	}
	else
	{
		text = "Connected and authenticated.";
		std::vector<LdapEntry> entries;
		bool truncated = false;
		Config searchCfg = c;
		searchCfg.maxResults = 5;
		if (client.Search(searchCfg, "a", entries, truncated, error) != 0)
		{
			text += " Test search failed: " + error;
		}
		else
		{
			char buf[64];
			snprintf(buf, sizeof(buf), " Test search \"a\": %u%s entries", static_cast<unsigned int>(entries.size()),
				truncated ? "+" : "");
			text += buf;
			if (!entries.empty())
			{
				text += ", e.g. " + entries[0].name;
				if (!entries[0].phones.empty())
					text += " (" + entries[0].phones[0].number + ")";
			}
			text += ".";
		}
	}
	SetCursor(prev);
	SetDlgItemTextW(dlg, IDC_TEST_RESULT, ToWide(text).c_str());
}

INT_PTR CALLBACK DlgProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_INITDIALOG: {
		Context *ctx = reinterpret_cast<Context*>(lParam);
		SetWindowLongPtr(dlg, GWLP_USERDATA, lParam);
		SetDlgItemTextW(dlg, IDC_STATUS, ToWide(ctx->status).c_str());
		static const wchar_t *const presets[] = {
			L"Active Directory (filter, attributes)",
			L"OpenLDAP (filter, attributes)",
			L"Public test server: ldap.forumsys.com",
			L"Public server: db.debian.org (no phones)"
		};
		AddComboItems(dlg, IDC_PRESET, presets, 4);
		SendDlgItemMessageW(dlg, IDC_PRESET, CB_SETCURSEL, 0, 0);
		static const wchar_t *const security[] = { L"None (ldap://)", L"StartTLS", L"LDAPS (ldaps://)" };
		AddComboItems(dlg, IDC_SECURITY, security, 3);
		static const wchar_t *const auth[] = { L"Anonymous", L"Bind DN + password", L"Windows user (Kerberos / NTLM)" };
		AddComboItems(dlg, IDC_AUTH, auth, 3);
		WriteFields(dlg, *ctx->cfg);
		return TRUE;
	}
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDC_SECURITY:
		case IDC_AUTH:
			if (HIWORD(wParam) == CBN_SELCHANGE)
				UpdateEnabled(dlg);
			return TRUE;
		case IDC_PRELOAD:
			UpdateEnabled(dlg);
			return TRUE;
		case IDC_PRESET_APPLY:
			ApplyPreset(dlg);
			return TRUE;
		case IDC_TEST:
			TestConnection(dlg);
			return TRUE;
		case IDC_CLEAR_CACHE: {
			Context *ctx = reinterpret_cast<Context*>(GetWindowLongPtr(dlg, GWLP_USERDATA));
			if (ctx->clearCache)
				ctx->clearCache();
			SetDlgItemTextW(dlg, IDC_TEST_RESULT, L"Cache of caller names cleared.");
			return TRUE;
		}
		case IDOK: {
			Context *ctx = reinterpret_cast<Context*>(GetWindowLongPtr(dlg, GWLP_USERDATA));
			Config c = *ctx->cfg;
			if (!ReadFields(dlg, c, true))
				return TRUE;
			*ctx->cfg = c;
			EndDialog(dlg, IDOK);
			return TRUE;
		}
		case IDCANCEL:
			EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

}	// namespace

bool SettingsDialog::Show(HWND parent, Config &cfg, const std::string &status, std::function<void()> clearCache)
{
	const short L = 8, X = 72, W = 280;
	const short D = 30;		// rows added for local copy (and two-line status)
	DialogTemplate t(TITLE, 360, 318 + D + 10);
	t.AddItem(CLS_STATIC, SS_LEFT | SS_NOPREFIX, L, 6, 344, 18, IDC_STATUS, L"");

	t.AddLabel(L, 32, 60, L"Preset:");
	t.AddItem(CLS_COMBOBOX, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, X, 32, 200, 80, IDC_PRESET, L"");
	t.AddItem(CLS_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, X + 204, 31, 76, 14, IDC_PRESET_APPLY, L"Apply preset");

	t.AddLabel(L, 52, 60, L"Server(s):");
	t.AddEdit(X, 52, 190, IDC_SERVERS);
	t.AddLabel(X + 196, 52, 24, L"Port:");
	t.AddEdit(X + 222, 52, 58, IDC_PORT, ES_NUMBER);

	t.AddLabel(L, 70, 60, L"Security:");
	t.AddItem(CLS_COMBOBOX, CBS_DROPDOWNLIST | WS_TABSTOP, X, 70, 100, 60, IDC_SECURITY, L"");
	t.AddItem(CLS_BUTTON, BS_AUTOCHECKBOX | WS_TABSTOP, X + 108, 70, 172, 12, IDC_VERIFY_CERT, L"Verify server certificate");

	t.AddLabel(L, 88, 60, L"Authentication:");
	t.AddItem(CLS_COMBOBOX, CBS_DROPDOWNLIST | WS_TABSTOP, X, 88, 100, 60, IDC_AUTH, L"");
	t.AddItem(CLS_BUTTON, BS_AUTOCHECKBOX | WS_TABSTOP, X + 108, 88, 172, 12, IDC_SIGN_SEAL, L"Sign and encrypt (Windows user, no TLS)");

	t.AddLabel(L, 106, 60, L"Bind DN:");
	t.AddEdit(X, 106, W, IDC_BIND_DN);
	t.AddLabel(L, 124, 60, L"Password:");
	t.AddEdit(X, 124, W, IDC_PASSWORD, ES_PASSWORD);
	t.AddLabel(L, 142, 60, L"Base DN:");
	t.AddEdit(X, 142, W, IDC_BASE_DN);

	t.AddLabel(L, 160, 60, L"Search filter:");
	t.AddItem(CLS_EDIT, ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER | WS_TABSTOP, X, 160, W, 28, IDC_FILTER, L"");

	t.AddLabel(L, 194, 60, L"Name attribute:");
	t.AddEdit(X, 194, 90, IDC_ATTR_NAME);
	t.AddLabel(X + 98, 194, 60, L"Phone attributes:");
	t.AddEdit(X + 160, 194, 120, IDC_ATTR_PHONES);
	t.AddLabel(L, 212, 60, L"Company attr.:");
	t.AddEdit(X, 212, 90, IDC_ATTR_COMPANY);
	t.AddLabel(X + 98, 212, 60, L"Department attr.:");
	t.AddEdit(X + 160, 212, 120, IDC_ATTR_DEPARTMENT);

	t.AddLabel(L, 230, 60, L"Max results:");
	t.AddEdit(X, 230, 36, IDC_MAX_RESULTS, ES_NUMBER);
	t.AddLabel(X + 46, 230, 50, L"Timeout [s]:");
	t.AddEdit(X + 98, 230, 30, IDC_TIMEOUT, ES_NUMBER);
	t.AddLabel(X + 140, 230, 80, L"Account (-1 = current):");
	t.AddEdit(X + 230, 230, 50, IDC_ACCOUNT);

	t.AddItem(CLS_BUTTON, BS_AUTOCHECKBOX | WS_TABSTOP, L, 248, 270, 12, IDC_RESOLVE_NAMES,
		L"Show names of callers / called numbers found in directory (cached)");
	t.AddItem(CLS_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, X + 210, 247, 70, 14, IDC_CLEAR_CACHE, L"Clear cache");

	t.AddItem(CLS_BUTTON, BS_AUTOCHECKBOX | WS_TABSTOP, L, 266, 200, 12, IDC_PRELOAD,
		L"Keep local copy of whole directory, refresh every");
	t.AddEdit(L + 204, 266, 30, IDC_PRELOAD_INTERVAL, ES_NUMBER);
	t.AddLabel(L + 238, 266, 20, L"min");
	t.AddLabel(L, 284, 60, L"Copy filter:");
	t.AddEdit(X, 284, W, IDC_PRELOAD_FILTER);

	t.AddItem(CLS_STATIC, SS_LEFT, L, 296, 344, 10, 0xFFFF,
		L"Server(s): host or host:port, more servers separated with spaces. {q} in filter = search text.");

	t.AddItem(CLS_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, L, 312, 70, 14, IDC_TEST, L"Test connection");
	t.AddItem(CLS_STATIC, SS_LEFT | SS_NOPREFIX, X + 8, 312, 272, 26, IDC_TEST_RESULT, L"");

	t.AddItem(CLS_BUTTON, BS_DEFPUSHBUTTON | WS_TABSTOP, 248, 338, 50, 14, IDOK, L"OK");
	t.AddItem(CLS_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 302, 338, 50, 14, IDCANCEL, L"Cancel");

	Context ctx;
	ctx.cfg = &cfg;
	ctx.status = status;
	ctx.clearCache = clearCache;
	return DialogBoxIndirectParamW(GetModuleHandleW(NULL), t.Get(), parent, DlgProc, reinterpret_cast<LPARAM>(&ctx)) == IDOK;
}
