#include "Directory.h"
#include "Host.h"
#include "NameResolver.h"

#include <json/json.h>
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

namespace
{

const DWORD RETRY_AFTER_ERROR_MS = 5 * 60 * 1000;
const DWORD FIRST_SYNC_DELAY_MS = 2000;		// do not slow down tSIP start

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

std::wstring Lower(const std::wstring &w)
{
	if (w.empty())
		return w;
	std::wstring r = w;
	CharLowerBuffW(&r[0], static_cast<DWORD>(r.size()));
	return r;
}

std::string Digits(const std::string &s)
{
	std::string d;
	for (size_t i = 0; i < s.size(); i++)
		if (s[i] >= '0' && s[i] <= '9')
			d += s[i];
	return d;
}

bool LessByName(const LdapEntry &a, const LdapEntry &b)
{
	const std::wstring wa = ToWide(a.name), wb = ToWide(b.name);
	return CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, wa.c_str(), -1, wb.c_str(), -1) == CSTR_LESS_THAN;
}

std::string FormatTime(long long t)
{
	time_t tt = static_cast<time_t>(t);
	struct tm *tm = localtime(&tt);
	if (!tm)
		return "?";
	char buf[32];
	strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", tm);
	return buf;
}

}	// namespace

void DirectoryData::BuildIndex(void)
{
	std::sort(entries.begin(), entries.end(), LessByName);
	lowerText.clear();
	phoneDigits.clear();
	byNumber.clear();
	bySuffix.clear();
	lowerText.reserve(entries.size());
	phoneDigits.reserve(entries.size());
	for (size_t i = 0; i < entries.size(); i++)
	{
		const LdapEntry &e = entries[i];
		lowerText.push_back(Lower(ToWide(e.name + "\n" + e.company + "\n" + e.department)));
		std::string digits;
		for (size_t k = 0; k < e.phones.size(); k++)
		{
			digits += Digits(e.phones[k].number) + "|";
			const std::string key = NameResolver::NormalizeNumber(e.phones[k].number);
			if (key.empty() || byNumber.count(key))
				continue;		// first entry with the number wins
			byNumber[key] = i;
			if (key.size() >= NameResolver::MIN_SUFFIX_DIGITS)
				bySuffix.insert(std::make_pair(key.substr(key.size() - NameResolver::MIN_SUFFIX_DIGITS), key));
		}
		phoneDigits.push_back(digits);
	}
}

void DirectoryData::Filter(const std::string &text, std::vector<LdapEntry> &result) const
{
	result.clear();
	const std::wstring needle = Lower(ToWide(text));
	const std::string digits = Digits(text);
	// "+48 22", "022-1" etc.: search in numbers if text is mostly a number
	const bool numberSearch = digits.size() >= 2 && digits.size() * 2 >= text.size();
	for (size_t i = 0; i < entries.size(); i++)
	{
		if (lowerText[i].find(needle) != std::wstring::npos ||
			(numberSearch && phoneDigits[i].find(digits) != std::string::npos))
		{
			result.push_back(entries[i]);
		}
	}
}

bool DirectoryData::FindNumber(const std::string &key, std::string &name) const
{
	std::map<std::string, size_t>::const_iterator it = byNumber.find(key);
	if (it != byNumber.end())
	{
		name = entries[it->second].name;
		return true;
	}
	if (key.size() < NameResolver::MIN_SUFFIX_DIGITS)
		return false;
	// national / international form: same last digits, one number ending with the other
	typedef std::multimap<std::string, std::string>::const_iterator Iter;
	std::pair<Iter, Iter> range = bySuffix.equal_range(key.substr(key.size() - NameResolver::MIN_SUFFIX_DIGITS));
	for (Iter s = range.first; s != range.second; ++s)
	{
		if (NameResolver::NumbersMatch(s->second, key))
		{
			name = entries[byNumber.find(s->second)->second].name;
			return true;
		}
	}
	return false;
}

Directory::Directory(void): notifyWnd(NULL), notifyMsg(0), syncing(false), thread(NULL), stopEvent(NULL), syncEvent(NULL)
{
	InitializeCriticalSection(&cs);
}

Directory::~Directory()
{
	Stop();
	DeleteCriticalSection(&cs);
}

std::string Directory::Fingerprint(void) const
{
	return cfg.servers + "|" + cfg.baseDn + "|" + cfg.preloadFilter + "|" + cfg.attrName + "|" + cfg.attrPhones +
		"|" + cfg.attrCompany + "|" + cfg.attrDepartment;
}

bool Directory::Start(const Config &c, const std::string &p, HWND wnd, UINT msg)
{
	Stop();
	cfg = c;
	path = p;
	notifyWnd = wnd;
	notifyMsg = msg;
	EnterCriticalSection(&cs);
	data.reset();
	lastError.clear();
	syncing = false;
	LeaveCriticalSection(&cs);
	Load();
	stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
	syncEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
	thread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
	return thread != NULL;
}

void Directory::Stop(void)
{
	if (thread)
	{
		SetEvent(stopEvent);
		WaitForSingleObject(thread, INFINITE);	// fetch is stopped between pages
		CloseHandle(thread);
		thread = NULL;
	}
	if (stopEvent)
	{
		CloseHandle(stopEvent);
		stopEvent = NULL;
	}
	if (syncEvent)
	{
		CloseHandle(syncEvent);
		syncEvent = NULL;
	}
	notifyWnd = NULL;
}

std::shared_ptr<const DirectoryData> Directory::Get(void)
{
	EnterCriticalSection(&cs);
	std::shared_ptr<const DirectoryData> d = data;
	LeaveCriticalSection(&cs);
	return d;
}

bool Directory::LookupNumber(const std::string &key, bool &found, std::string &name)
{
	std::shared_ptr<const DirectoryData> d = Get();
	if (!d)
		return false;
	found = d->FindNumber(key, name);
	return found || d->complete;
}

void Directory::SyncNow(void)
{
	if (syncEvent)
		SetEvent(syncEvent);
}

std::string Directory::StatusText(void)
{
	EnterCriticalSection(&cs);
	std::shared_ptr<const DirectoryData> d = data;
	const std::string error = lastError;
	const bool s = syncing;
	LeaveCriticalSection(&cs);
	std::string text;
	char buf[128];
	if (d)
	{
		snprintf(buf, sizeof(buf), "Local copy: %u entries%s, fetched %s", static_cast<unsigned int>(d->entries.size()),
			d->complete ? "" : " (incomplete)", FormatTime(d->synced).c_str());
		text = buf;
	}
	else
	{
		text = "Local copy: not fetched yet";
	}
	if (s)
		text += ", fetching...";
	if (!error.empty())
		text += " - " + error;
	return text;
}

void Directory::Set(std::shared_ptr<const DirectoryData> d, const std::string &error)
{
	EnterCriticalSection(&cs);
	if (d)
		data = d;
	lastError = error;
	LeaveCriticalSection(&cs);
	if (notifyWnd)
		PostMessage(notifyWnd, notifyMsg, 0, 0);
}

DWORD WINAPI Directory::ThreadProc(LPVOID param)
{
	static_cast<Directory*>(param)->Run();
	return 0;
}

void Directory::Run(void)
{
	const long long interval = static_cast<long long>(cfg.preloadIntervalMin) * 60;
	DWORD wait = FIRST_SYNC_DELAY_MS;
	{
		std::shared_ptr<const DirectoryData> d = Get();
		if (d && d->complete)
		{
			// loaded from file: fetch when it is due
			const long long age = static_cast<long long>(time(NULL)) - d->synced;
			if (age >= 0 && age < interval)
				wait = static_cast<DWORD>((interval - age) * 1000);
		}
	}
	LdapClient client;
	for (;;)
	{
		HANDLE handles[2] = { stopEvent, syncEvent };
		DWORD rc = WaitForMultipleObjects(2, handles, FALSE, wait);
		if (rc == WAIT_OBJECT_0)
			break;

		EnterCriticalSection(&cs);
		syncing = true;
		LeaveCriticalSection(&cs);
		if (notifyWnd)
			PostMessage(notifyWnd, notifyMsg, 0, 0);

		const DWORD t0 = GetTickCount();
		std::shared_ptr<DirectoryData> d(new DirectoryData());
		std::string error;
		bool complete = false;
		int status = client.SearchAll(cfg, cfg.preloadFilter, cfg.maxPreloadEntries, stopEvent, d->entries, complete, error);
		client.Disconnect();		// next fetch in minutes / hours - no idle connection
		if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
			break;

		EnterCriticalSection(&cs);
		syncing = false;
		LeaveCriticalSection(&cs);
		if (status != 0)
		{
			HostLog("fetching directory failed: %s - keeping previous copy, retry in %u min", error.c_str(),
				static_cast<unsigned int>(RETRY_AFTER_ERROR_MS / 60000));
			Set(std::shared_ptr<const DirectoryData>(), error);
			wait = RETRY_AFTER_ERROR_MS;
			continue;
		}
		d->complete = complete;
		d->synced = static_cast<long long>(time(NULL));
		d->BuildIndex();
		HostLog("directory fetched: %u entries in %lu ms%s%s", static_cast<unsigned int>(d->entries.size()),
			GetTickCount() - t0, complete ? "" : " - ", complete ? "" : error.c_str());
		if (!complete)
			HostLog("local copy is incomplete: page uses live search, numbers not found are looked up in LDAP");
		Save(*d);
		Set(d, complete ? std::string() : error);
		wait = static_cast<DWORD>(interval * 1000);
	}
	EnterCriticalSection(&cs);
	syncing = false;
	LeaveCriticalSection(&cs);
	client.Disconnect();
}

bool Directory::Load(void)
{
	std::ifstream ifs(path.c_str(), std::ios::binary);
	if (!ifs)
		return false;
	std::stringstream ss;
	ss << ifs.rdbuf();
	Json::Value root;
	Json::Reader reader;
	if (!reader.parse(ss.str(), root) || !root.isObject())
	{
		HostLog("directory file %s is invalid, ignored", path.c_str());
		return false;
	}
	if (root.get("fingerprint", "").asString() != Fingerprint())
	{
		HostLog("server / base DN / filter / attributes changed - local copy of directory discarded");
		return false;
	}
	std::shared_ptr<DirectoryData> d(new DirectoryData());
	d->complete = root.get("complete", false).asBool();
	d->synced = root["synced"].isIntegral() ? static_cast<long long>(root["synced"].asUInt()) : 0;
	const Json::Value &entries = root["entries"];
	for (unsigned int i = 0; i < entries.size(); i++)
	{
		const Json::Value &je = entries[i];
		LdapEntry e;
		e.dn = je.get("dn", "").asString();
		e.name = je.get("n", "").asString();
		e.company = je.get("c", "").asString();
		e.department = je.get("d", "").asString();
		const Json::Value &phones = je["p"];
		for (unsigned int k = 0; k + 1 < phones.size(); k += 2)
		{
			LdapPhone p;
			p.attr = phones[k].asString();
			p.number = phones[k + 1].asString();
			e.phones.push_back(p);
		}
		d->entries.push_back(e);
	}
	d->BuildIndex();
	HostLog("local copy of directory loaded: %u entries, fetched %s", static_cast<unsigned int>(d->entries.size()),
		FormatTime(d->synced).c_str());
	EnterCriticalSection(&cs);
	data = d;
	LeaveCriticalSection(&cs);
	return true;
}

void Directory::Save(const DirectoryData &d)
{
	Json::Value root(Json::objectValue);
	root["fingerprint"] = Fingerprint();
	root["complete"] = d.complete;
	root["synced"] = static_cast<Json::Value::UInt>(d.synced);
	Json::Value &entries = root["entries"];
	entries = Json::Value(Json::arrayValue);
	for (size_t i = 0; i < d.entries.size(); i++)
	{
		const LdapEntry &e = d.entries[i];
		Json::Value je(Json::objectValue);
		je["dn"] = e.dn;
		je["n"] = e.name;
		if (!e.company.empty())
			je["c"] = e.company;
		if (!e.department.empty())
			je["d"] = e.department;
		if (!e.phones.empty())
		{
			Json::Value &p = je["p"];
			for (size_t k = 0; k < e.phones.size(); k++)
			{
				p.append(e.phones[k].attr);
				p.append(e.phones[k].number);
			}
		}
		entries.append(je);
	}
	Json::FastWriter writer;
	const std::string text = writer.write(root);
	const std::string tmp = path + ".tmp";
	{
		std::ofstream ofs(tmp.c_str(), std::ios::binary | std::ios::trunc);
		if (!ofs)
			return;
		ofs << text;
		ofs.close();
		if (!ofs)
			return;
	}
	if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
		DeleteFileA(tmp.c_str());
}
