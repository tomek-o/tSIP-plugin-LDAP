/** \file
	\brief tSIP LDAP plugin - plugin interface v2 entry point

	"LDAP" page in the main tSIP window: search in LDAP directory (Active Directory, OpenLDAP, ...),
	call / send message to found numbers. Phase 2 (MVP) of tSIP/_doc/ldap_plugin.md:
	search-first page, settings with connection test; phase 3: caller name resolution (tSIP name
	provider: "resolve_name" event) with persistent cache; phase 4: optional local copy of the whole
	directory (paged fetch, "show all" on the page, caller names without network).
	See README.md.
*/

#include "Config.h"
#include "Directory.h"
#include "Host.h"
#include "NameResolver.h"
#include "Page.h"
#include "Searcher.h"
#include "SettingsDialog.h"
#include "tSIP_plugin_v2.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace
{

const struct TSIP_HOST_API *host = NULL;

std::string ToAnsi(const std::string &utf8)
{
	int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
	if (wlen <= 0)
		return std::string();
	std::wstring w(wlen, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &w[0], wlen);
	int len = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
	if (len <= 0)
		return std::string();
	std::string a(len, '\0');
	WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &a[0], len, NULL, NULL);
	a.resize(len - 1);
	return a;
}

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

/** \brief Config file location: tSIP profile directory (as reported by host) */
std::string DetermineConfigPath(void)
{
	Json::Value result;
	if (HostInvoke("GetAppInfo", Json::Value(Json::objectValue), result) == TSIP_OK &&
		result["profileDir"].isString() && !result["profileDir"].asString().empty())
	{
		return ToAnsi(result["profileDir"].asString()) + "\\LDAP.cfg";
	}
	char path[MAX_PATH] = {0};
	HMODULE self = NULL;
	GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCSTR>(&DetermineConfigPath), &self);
	GetModuleFileNameA(self, path, sizeof(path) - 5);
	std::string p = path;
	size_t dot = p.find_last_of('.');
	if (dot != std::string::npos)
		p.erase(dot);
	return p + ".cfg";
}

/** \brief Number as stored in directory ("+48 22 123-45-67", "(022) 1234567") -> dial string:
	digits and + * # only; text without digits (e.g. SIP URI) is passed unchanged */
std::string DialString(const std::string &number)
{
	if (number.find('@') != std::string::npos || number.compare(0, 4, "sip:") == 0)
		return number;
	std::string out;
	for (size_t i = 0; i < number.size(); i++)
	{
		const char c = number[i];
		if ((c >= '0' && c <= '9') || c == '*' || c == '#' || (c == '+' && out.empty()))
			out += c;
	}
	return out.empty() ? number : out;
}

class Plugin: public Page::Actions
{
public:
	Plugin(void): started(false), configured(false), pageId(0)
	{}

	int Start(void)
	{
		started = true;
		config = Config();
		configPath = DetermineConfigPath();
		const int loadStatus = config.Load(configPath);
		if (loadStatus == Config::LOAD_INVALID)
			HostLog("config file %s is invalid (not a JSON object?) - fix or delete it, using defaults", configPath.c_str());
		configured = !config.servers.empty();
		pageId = 0;

		Json::Value params(Json::objectValue), result;
		params["caption"] = "LDAP";
		int status = HostInvoke("AddMainPage", params, result);
		if (status != TSIP_OK || !result["hwnd"].isNumeric())
		{
			HostLog("cannot add the page to the main window (%s) - tSIP version too old?", HostErrorText(status));
			return -1;
		}
		pageId = result["pageId"].asInt();
		HWND parent = reinterpret_cast<HWND>(static_cast<UINT_PTR>(result["hwnd"].asUInt()));
		if (!page.Create(parent, result.get("width", 400).asInt(), result.get("height", 300).asInt(), this))
		{
			HostLog("cannot create the window of the page");
			RemovePage();
			return -1;
		}
		resolver.SetDirectory(NULL);
		if (configured && config.preload)
		{
			if (!directory.Start(config, FilePath("_directory.json"), page.GetHandle(), Page::WM_DIRECTORY_CHANGED))
				HostLog("cannot start directory thread");
			else
				resolver.SetDirectory(&directory);
			PostMessage(page.GetHandle(), Page::WM_DIRECTORY_CHANGED, 0, 0);	// loaded from file: show at once
		}
		if (configured && config.resolveNames)
		{
			if (!resolver.Start(config, CachePath()))
				HostLog("cannot start name resolver thread");
		}
		if (configured)
		{
			if (!searcher.Start(config, page.GetHandle(), Page::WM_SEARCH_DONE))
				HostLog("cannot start search thread");
			else
				HostLog("started, server(s): %s, base DN: %s", config.servers.c_str(), config.baseDn.c_str());
		}
		else
		{
			HostLog("started, LDAP server not configured");
		}
		return 0;
	}

	int Stop(void)
	{
		started = false;
		searcher.Stop();		// waits for a search in progress (at most configured timeout)
		resolver.Stop();		// saves cache
		directory.Stop();		// fetch in progress stopped between pages
		resolver.SetDirectory(NULL);
		page.Destroy();
		RemovePage();
		return 0;
	}

	void ShowSettings(HWND parent)
	{
		if (configPath.empty())
			configPath = DetermineConfigPath();
		Config cfg;
		const int loadStatus = cfg.Load(configPath);
		if (loadStatus == Config::LOAD_INVALID)
		{
			if (MessageBoxA(parent, ("Config file " + configPath + " is invalid.\n\nEdit default settings and overwrite it?").c_str(),
				"LDAP plugin settings", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
				return;
			cfg = Config();
		}
		std::string status = started ? (configured ? "Running." : "Running, LDAP server not configured.") : "Not running.";
		char buf[64];
		snprintf(buf, sizeof(buf), " Cached caller names: %u.", resolver.GetCacheSize());
		status += buf;
		if (directory.IsRunning())
			status += "\n" + directory.StatusText();
		if (!SettingsDialog::Show(parent, cfg, status, [this]() {
				resolver.Clear();
				if (!started)
					DeleteFileA(CachePath().c_str());
				HostLog("cache cleared");
			}))
			return;
		if (cfg.Save(configPath) != 0)
		{
			MessageBoxA(parent, ("Failed to save " + configPath).c_str(), "LDAP plugin settings", MB_ICONERROR);
			return;
		}
		HostLog("settings saved to %s", configPath.c_str());
		if (started)
		{
			Json::Value result;
			if (HostInvoke("RestartPlugin", Json::Value(Json::objectValue), result) != TSIP_OK)
				MessageBoxA(parent, "Settings saved. Disable and enable the plugin to apply them.", "LDAP plugin settings", MB_ICONINFORMATION);
		}
	}

	// Page::Actions
	virtual int Search(const std::string &text, std::string &status)
	{
		if (!configured)
		{
			status = IdleStatus();
			return 0;
		}
		return searcher.Request(text);
	}

	virtual SearchResult GetResult(void)
	{
		SearchResult r = searcher.GetResult();
		if (r.ok)
			resolver.AddEntries(r.entries);		// numbers found on the page resolve at once later
		return r;
	}

	virtual bool LocalSearch(const std::string &text, std::vector<LdapEntry> &result, std::string &status)
	{
		if (!directory.IsRunning())
			return false;
		std::shared_ptr<const DirectoryData> d = directory.Get();
		if (!d || !d->complete)
			return false;		// incomplete copy: live search
		char buf[96];
		if (text.empty())
		{
			result = d->entries;
			snprintf(buf, sizeof(buf), "%u entries", static_cast<unsigned int>(result.size()));
		}
		else
		{
			d->Filter(text, result);
			snprintf(buf, sizeof(buf), "%u of %u entries", static_cast<unsigned int>(result.size()),
				static_cast<unsigned int>(d->entries.size()));
		}
		status = std::string(buf) + " (local copy";
		const std::string st = directory.StatusText();
		const size_t fetched = st.find("fetched ");
		if (fetched != std::string::npos)
			status += ", " + st.substr(fetched);
		status += ")";
		return true;
	}

	void OnResolveName(const char *json)
	{
		resolver.OnResolveName(json);
	}

	virtual void Call(const LdapEntry &entry, const LdapPhone &phone)
	{
		Json::Value params(Json::objectValue), result;
		params["target"] = DialString(phone.number);
		if (config.accountId >= 0)
			params["accountId"] = config.accountId;
		HostLog("call %s (%s, %s)", params["target"].asString().c_str(), entry.name.c_str(), phone.attr.c_str());
		const int status = HostInvoke("Call", params, result);
		if (status != TSIP_OK)
			ShowError(L"Call failed", status, result);
	}

	virtual void Message(const LdapEntry &entry, const LdapPhone &phone)
	{
		Json::Value params(Json::objectValue), result;
		params["target"] = DialString(phone.number);
		params["open"] = true;
		if (config.accountId >= 0)
			params["accountId"] = config.accountId;
		HostLog("message window for %s (%s)", params["target"].asString().c_str(), entry.name.c_str());
		const int status = HostInvoke("SendMessage", params, result);
		if (status != TSIP_OK)
			ShowError(L"Message window not opened (tSIP too old or messaging disabled in tSIP settings)", status, result);
	}

	virtual std::string IdleStatus(void)
	{
		if (!configured)
			return "LDAP server not configured - open plugin settings (Settings / Plugins).";
		std::string text = "Type name or number to search.";
		if (directory.IsRunning())
		{
			std::shared_ptr<const DirectoryData> d = directory.Get();
			if (!d || !d->complete)
				text += " " + directory.StatusText() + (d ? " - live search used." : "");
		}
		return text;
	}

private:
	static const char* HostErrorText(int status)
	{
		switch (status)
		{
		case TSIP_ERR_UNKNOWN_METHOD: return "unknown method";
		case TSIP_ERR_INVALID_ARG: return "invalid argument";
		case TSIP_ERR_TIMEOUT: return "timeout";
		case TSIP_ERR_NOT_AVAILABLE: return "not available";
		default: return "error";
		}
	}

	void ShowError(const wchar_t *title, int status, const Json::Value &result)
	{
		std::string text = result.get("error", HostErrorText(status)).asString();
		MessageBoxW(page.GetHandle(), ToWide(text).c_str(), title, MB_ICONWARNING);
	}

	std::string CachePath(void)
	{
		return FilePath("_cache.json");
	}

	/** \brief File next to LDAP.cfg: LDAP<suffix> */
	std::string FilePath(const char *suffix)
	{
		if (configPath.empty())
			configPath = DetermineConfigPath();
		std::string p = configPath;
		const size_t dot = p.find_last_of('.');
		if (dot != std::string::npos)
			p.erase(dot);
		return p + suffix;
	}

	void RemovePage(void)
	{
		if (pageId <= 0)
			return;
		Json::Value params(Json::objectValue), result;
		params["pageId"] = pageId;
		HostInvoke("RemoveMainPage", params, result);
		pageId = 0;
	}

	bool started;
	bool configured;
	Config config;
	std::string configPath;
	Searcher searcher;
	NameResolver resolver;
	Directory directory;
	Page page;
	int pageId;
};

Plugin plugin;

const char* TSIP_V2_CALL GetMetadata(void)
{
	// name provider: tSIP sends "resolve_name" for incoming / outgoing calls
	return "{\"name\":\"LDAP\",\"version\":\"0.3\","
		"\"description\":\"LDAP directory (Active Directory, OpenLDAP): search page, calls and messages, caller names (priority 10: below phonebook, above SIP display name)\","
		"\"capabilities\":{\"nameProvider\":{\"priority\":10}}}";
}

int TSIP_V2_CALL Start(void)
{
	return plugin.Start();
}

int TSIP_V2_CALL Stop(void)
{
	return plugin.Stop();
}

void TSIP_V2_CALL Shutdown(void)
{
	host = NULL;
}

void TSIP_V2_CALL OnEvent(const char *type, const char *json)
{
	if (type && strcmp(type, "resolve_name") == 0)
		plugin.OnResolveName(json);
}

void TSIP_V2_CALL ShowSettings(void *parentHwnd)
{
	plugin.ShowSettings(static_cast<HWND>(parentHwnd));
}

}	// namespace


void HostLog(const char *fmt, ...)
{
	const struct TSIP_HOST_API *h = host;
	if (!h || !TSIP_HOST_HAS(h, Log) || !h->Log)
		return;
	char buf[2048] = "LDAP: ";
	const size_t prefix = strlen(buf);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf + prefix, sizeof(buf) - prefix - 2, fmt, ap);
	va_end(ap);
	buf[sizeof(buf) - 2] = '\0';
	strcat(buf, "\n");
	h->Log(h->cookie, buf);
}

int HostInvoke(const char *method, const Json::Value &params, Json::Value &result)
{
	const struct TSIP_HOST_API *h = host;
	if (!h || !TSIP_HOST_HAS(h, Invoke) || !h->Invoke)
		return TSIP_ERR_NOT_AVAILABLE;

	Json::FastWriter writer;
	std::string jsonParams = writer.write(params);
	if (!jsonParams.empty() && jsonParams[jsonParams.size() - 1] == '\n')
		jsonParams.erase(jsonParams.size() - 1);
	char *jsonResult = NULL;
	int status = h->Invoke(h->cookie, method, jsonParams.c_str(), &jsonResult);
	result = Json::Value(Json::objectValue);
	if (jsonResult)
	{
		Json::Reader reader;
		reader.parse(jsonResult, result);
		if (TSIP_HOST_HAS(h, Free) && h->Free)
			h->Free(h->cookie, jsonResult);
	}
	return status;
}

extern "C" __declspec(dllexport) int TSIP_V2_CALL tSipPluginInit(const struct TSIP_HOST_API *hostApi, struct TSIP_PLUGIN_API *pluginApi)
{
	if (hostApi == NULL || pluginApi == NULL)
		return -1;
	if (!TSIP_HOST_HAS(hostApi, Log) || !TSIP_HOST_HAS(hostApi, Invoke) || !TSIP_HOST_HAS(hostApi, Free))
		return -2;
	host = hostApi;

	if (TSIP_PLUGIN_HAS(pluginApi, GetMetadata))
		pluginApi->GetMetadata = GetMetadata;
	if (TSIP_PLUGIN_HAS(pluginApi, Start))
		pluginApi->Start = Start;
	if (TSIP_PLUGIN_HAS(pluginApi, Stop))
		pluginApi->Stop = Stop;
	if (TSIP_PLUGIN_HAS(pluginApi, Shutdown))
		pluginApi->Shutdown = Shutdown;
	if (TSIP_PLUGIN_HAS(pluginApi, OnEvent))
		pluginApi->OnEvent = OnEvent;
	if (TSIP_PLUGIN_HAS(pluginApi, ShowSettings))
		pluginApi->ShowSettings = ShowSettings;
	return 0;
}
