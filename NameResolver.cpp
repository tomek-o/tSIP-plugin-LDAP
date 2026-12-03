#include "NameResolver.h"
#include "Host.h"
#include "Directory.h"
#include "tSIP_plugin_v2.h"

#include <json/json.h>
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

namespace
{

const unsigned int SAVE_INTERVAL_MS = 5 * 60 * 1000;

}	// namespace

NameResolver::NameResolver(void): directory(NULL), dirty(false), thread(NULL), stopEvent(NULL), wakeEvent(NULL)
{
	InitializeCriticalSection(&cs);
}

NameResolver::~NameResolver()
{
	Stop();
	DeleteCriticalSection(&cs);
}

long long NameResolver::Now(void)
{
	return static_cast<long long>(time(NULL));
}

std::string NameResolver::NormalizeNumber(const std::string &number)
{
	std::string n = number;
	// user part of URI
	if (n.compare(0, 4, "sip:") == 0)
		n.erase(0, 4);
	else if (n.compare(0, 5, "sips:") == 0)
		n.erase(0, 5);
	else if (n.compare(0, 4, "tel:") == 0)
		n.erase(0, 4);
	const size_t at = n.find('@');
	if (at != std::string::npos)
		n.erase(at);
	std::string digits;
	for (size_t i = 0; i < n.size(); i++)
	{
		if (n[i] >= '0' && n[i] <= '9')
			digits += n[i];
		else if (n[i] == ';')
			break;		// URI parameters
	}
	// international "+" / "00" prefix and trunk "0": comparison by suffix makes them irrelevant
	size_t start = digits.find_first_not_of('0');
	if (start == std::string::npos)
		return digits.empty() ? std::string() : std::string("0");
	return digits.substr(start);
}

bool NameResolver::NumbersMatch(const std::string &a, const std::string &b)
{
	if (a.empty() || b.empty())
		return false;
	if (a == b)
		return true;
	const std::string &shorter = a.size() < b.size() ? a : b;
	const std::string &longer = a.size() < b.size() ? b : a;
	if (shorter.size() < MIN_SUFFIX_DIGITS)
		return false;
	return longer.compare(longer.size() - shorter.size(), shorter.size(), shorter) == 0;
}

std::string NameResolver::NumberFilter(const Config &cfg, const std::string &normalized)
{
	const size_t count = normalized.size() < FILTER_DIGITS ? normalized.size() : static_cast<size_t>(FILTER_DIGITS);
	std::string pattern = "*";
	for (size_t i = normalized.size() - count; i < normalized.size(); i++)
	{
		pattern += normalized[i];
		pattern += '*';
	}
	const std::vector<std::string> attrs = cfg.PhoneAttributes();
	std::string filter = "(|";
	for (size_t i = 0; i < attrs.size(); i++)
		filter += "(" + attrs[i] + "=" + pattern + ")";
	filter += ")";
	return filter;
}

std::string NameResolver::Fingerprint(void) const
{
	return cfg.servers + "|" + cfg.baseDn + "|" + cfg.attrName + "|" + cfg.attrPhones;
}

bool NameResolver::Start(const Config &c, const std::string &path)
{
	Stop();
	cfg = c;
	cachePath = path;
	EnterCriticalSection(&cs);
	cache.clear();
	queue.clear();
	dirty = false;
	LeaveCriticalSection(&cs);
	LoadCache();
	stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
	wakeEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
	thread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
	return thread != NULL;
}

void NameResolver::Stop(void)
{
	if (thread)
	{
		SetEvent(stopEvent);
		WaitForSingleObject(thread, INFINITE);	// lookup in progress ends at the latest after the timeout
		CloseHandle(thread);
		thread = NULL;
		SaveCache();
	}
	if (stopEvent)
	{
		CloseHandle(stopEvent);
		stopEvent = NULL;
	}
	if (wakeEvent)
	{
		CloseHandle(wakeEvent);
		wakeEvent = NULL;
	}
	EnterCriticalSection(&cs);
	queue.clear();
	LeaveCriticalSection(&cs);
}

void NameResolver::Answer(int requestId, bool found, const std::string &name, const char *how)
{
	Json::Value params(Json::objectValue), result;
	params["requestId"] = requestId;
	if (found)
		params["name"] = name;
	else
		params["found"] = false;
	const int status = HostInvoke("SetResolvedName", params, result);
	HostLog("resolve_name %d: %s%s%s (%s)%s", requestId, found ? "\"" : "not found", found ? name.c_str() : "",
		found ? "\"" : "", how, status == TSIP_OK ? "" : " - not accepted (call already closed?)");
}

void NameResolver::Queue(const std::string &key, int requestId)
{
	EnterCriticalSection(&cs);
	bool merged = false;
	for (size_t i = 0; i < queue.size(); i++)
	{
		if (queue[i].key == key)
		{
			if (requestId)
				queue[i].requestIds.push_back(requestId);
			merged = true;
			break;
		}
	}
	if (!merged)
	{
		Lookup l;
		l.key = key;
		if (requestId)
			l.requestIds.push_back(requestId);
		queue.push_back(l);
	}
	LeaveCriticalSection(&cs);
	if (wakeEvent)
		SetEvent(wakeEvent);
}

void NameResolver::OnResolveName(const char *json)
{
	Json::Value jv;
	Json::Reader reader;
	if (json == NULL || !reader.parse(json, jv) || !jv["requestId"].isInt())
		return;
	const int requestId = jv["requestId"].asInt();
	if (!cfg.resolveNames || cfg.servers.empty() || (thread == NULL && (directory == NULL || !directory->IsRunning())))
	{
		Answer(requestId, false, std::string(), "disabled / not configured");
		return;
	}
	const std::string key = NormalizeNumber(jv.get("number", "").asString());
	if (key.empty())
	{
		Answer(requestId, false, std::string(), "not a number");
		return;
	}

	bool found = false;
	std::string name;
	if (directory && directory->IsRunning() && directory->LookupNumber(key, found, name))
	{
		Answer(requestId, found, name, "local copy of directory");	// no network
		return;
	}
	if (thread == NULL)
	{
		Answer(requestId, false, std::string(), "not in local copy");
		return;
	}

	const long long now = Now();
	bool hit = false, stale = false;
	EnterCriticalSection(&cs);
	std::map<std::string, CacheEntry>::iterator it = cache.find(key);
	if (it != cache.end())
	{
		hit = true;
		found = it->second.found;
		name = it->second.name;
		it->second.lastUse = now;
		const long long ttl = found ? static_cast<long long>(cfg.cacheTtlHours) * 3600 :
			static_cast<long long>(cfg.negativeCacheTtlMin) * 60;
		stale = (now - it->second.updated) > ttl;
		dirty = true;
	}
	LeaveCriticalSection(&cs);

	if (hit)
	{
		// directly from OnEvent: name is set before the call is shown
		Answer(requestId, found, name, stale ? "cache, expired - refreshing" : "cache");
		if (stale)
			Queue(key, 0);
		return;
	}
	Queue(key, requestId);
}

void NameResolver::AddEntries(const std::vector<LdapEntry> &entries)
{
	const long long now = Now();
	EnterCriticalSection(&cs);
	for (size_t i = 0; i < entries.size(); i++)
	{
		for (size_t k = 0; k < entries[i].phones.size(); k++)
		{
			const std::string key = NormalizeNumber(entries[i].phones[k].number);
			if (key.empty())
				continue;
			CacheEntry &e = cache[key];
			e.found = true;
			e.name = entries[i].name;
			e.updated = now;
			if (e.lastUse == 0)
				e.lastUse = now;
			dirty = true;
		}
	}
	TrimCache();
	LeaveCriticalSection(&cs);
}

void NameResolver::Clear(void)
{
	EnterCriticalSection(&cs);
	cache.clear();
	dirty = false;
	LeaveCriticalSection(&cs);
	if (!cachePath.empty())
		DeleteFileA(cachePath.c_str());
}

unsigned int NameResolver::GetCacheSize(void)
{
	EnterCriticalSection(&cs);
	unsigned int size = static_cast<unsigned int>(cache.size());
	LeaveCriticalSection(&cs);
	return size;
}

/** called with cs held */
void NameResolver::TrimCache(void)
{
	if (cache.size() <= MAX_ENTRIES)
		return;
	std::vector<std::pair<long long, std::string> > byUse;
	for (std::map<std::string, CacheEntry>::const_iterator it = cache.begin(); it != cache.end(); ++it)
		byUse.push_back(std::make_pair(it->second.lastUse, it->first));
	std::sort(byUse.begin(), byUse.end());
	const size_t remove = cache.size() - MAX_ENTRIES;
	for (size_t i = 0; i < remove; i++)
		cache.erase(byUse[i].second);
}

int NameResolver::LdapLookup(LdapClient &client, const std::string &key, bool &found, std::string &name, std::string &error)
{
	Config searchCfg = cfg;
	searchCfg.filter = NumberFilter(cfg, key);
	searchCfg.maxResults = 20;
	std::vector<LdapEntry> entries;
	bool truncated = false;
	const bool wasConnected = client.IsConnected();
	int status = client.SearchFilter(searchCfg, entries, truncated, error);
	if (status != 0 && wasConnected && !client.IsConnected())
	{
		error.clear();
		status = client.SearchFilter(searchCfg, entries, truncated, error);	// reconnect once
	}
	if (status != 0)
		return -1;
	// wildcard search may return other numbers ending with similar digits: verify
	found = false;
	for (size_t i = 0; i < entries.size() && !found; i++)
	{
		for (size_t k = 0; k < entries[i].phones.size(); k++)
		{
			const std::string n = NormalizeNumber(entries[i].phones[k].number);
			if (n == key)
			{
				found = true;
				name = entries[i].name;
				break;
			}
		}
	}
	for (size_t i = 0; i < entries.size() && !found; i++)
	{
		for (size_t k = 0; k < entries[i].phones.size(); k++)
		{
			if (NumbersMatch(NormalizeNumber(entries[i].phones[k].number), key))
			{
				found = true;
				name = entries[i].name;
				break;
			}
		}
	}
	return 0;
}

DWORD WINAPI NameResolver::ThreadProc(LPVOID param)
{
	static_cast<NameResolver*>(param)->Run();
	return 0;
}

void NameResolver::Run(void)
{
	LdapClient client;
	DWORD lastSave = GetTickCount();
	for (;;)
	{
		Lookup l;
		bool have = false;
		EnterCriticalSection(&cs);
		if (!queue.empty())
		{
			l = queue.front();
			queue.pop_front();
			have = true;
		}
		LeaveCriticalSection(&cs);

		if (!have)
		{
			HANDLE handles[2] = { stopEvent, wakeEvent };
			DWORD rc = WaitForMultipleObjects(2, handles, FALSE, SAVE_INTERVAL_MS);
			if (rc == WAIT_OBJECT_0)
				break;
			if (GetTickCount() - lastSave >= SAVE_INTERVAL_MS)
			{
				SaveCache();
				lastSave = GetTickCount();
				client.Disconnect();	// idle connection would be closed by server anyway
			}
			continue;
		}
		if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
			break;

		bool found = false;
		std::string name, error;
		const DWORD t0 = GetTickCount();
		const int status = LdapLookup(client, l.key, found, name, error);
		if (status == 0)
		{
			const long long now = Now();
			EnterCriticalSection(&cs);
			CacheEntry &e = cache[l.key];
			e.found = found;
			e.name = found ? name : std::string();
			e.updated = now;
			e.lastUse = now;
			dirty = true;
			TrimCache();
			LeaveCriticalSection(&cs);
		}
		else
		{
			HostLog("number lookup %s failed: %s", l.key.c_str(), error.c_str());
		}
		if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
			break;
		char how[64];
		snprintf(how, sizeof(how), "%s, %lu ms", status == 0 ? "LDAP" : "LDAP error", GetTickCount() - t0);
		for (size_t i = 0; i < l.requestIds.size(); i++)
			Answer(l.requestIds[i], status == 0 && found, name, how);	// Invoke: executed by tSIP main thread
	}
	client.Disconnect();
}

void NameResolver::LoadCache(void)
{
	if (cachePath.empty())
		return;
	std::ifstream ifs(cachePath.c_str(), std::ios::binary);
	if (!ifs)
		return;
	std::stringstream ss;
	ss << ifs.rdbuf();
	Json::Value root;
	Json::Reader reader;
	if (!reader.parse(ss.str(), root) || !root.isObject())
	{
		HostLog("cache file %s is invalid, ignored", cachePath.c_str());
		return;
	}
	if (root.get("fingerprint", "").asString() != Fingerprint())
	{
		HostLog("server / base DN / attributes changed - cache discarded");
		return;
	}
	const Json::Value &entries = root["entries"];
	if (!entries.isObject())
		return;
	EnterCriticalSection(&cs);
	const Json::Value::Members keys = entries.getMemberNames();
	for (size_t i = 0; i < keys.size(); i++)
	{
		const Json::Value &je = entries[keys[i]];
		if (!je.isObject())
			continue;
		CacheEntry e;
		e.found = je.get("found", false).asBool();
		e.name = je.get("name", "").asString();
		// unix time as unsigned int (old jsoncpp writes doubles with 6 significant digits only)
		e.updated = je["updated"].isIntegral() ? static_cast<long long>(je["updated"].asUInt()) : 0;
		e.lastUse = je["lastUse"].isIntegral() ? static_cast<long long>(je["lastUse"].asUInt()) : 0;
		cache[keys[i]] = e;
	}
	TrimCache();
	dirty = false;
	HostLog("cache: %u entries loaded", static_cast<unsigned int>(cache.size()));
	LeaveCriticalSection(&cs);
}

void NameResolver::SaveCache(void)
{
	if (cachePath.empty())
		return;
	Json::Value root(Json::objectValue);
	EnterCriticalSection(&cs);
	if (!dirty)
	{
		LeaveCriticalSection(&cs);
		return;
	}
	root["fingerprint"] = Fingerprint();
	Json::Value &entries = root["entries"];
	entries = Json::Value(Json::objectValue);
	for (std::map<std::string, CacheEntry>::const_iterator it = cache.begin(); it != cache.end(); ++it)
	{
		Json::Value je(Json::objectValue);
		je["found"] = it->second.found;
		if (it->second.found)
			je["name"] = it->second.name;
		je["updated"] = static_cast<Json::Value::UInt>(it->second.updated);
		je["lastUse"] = static_cast<Json::Value::UInt>(it->second.lastUse);
		entries[it->first] = je;
	}
	dirty = false;
	LeaveCriticalSection(&cs);

	Json::FastWriter writer;
	const std::string text = writer.write(root);
	const std::string tmp = cachePath + ".tmp";
	{
		std::ofstream ofs(tmp.c_str(), std::ios::binary | std::ios::trunc);
		if (!ofs)
			return;
		ofs << text;
		ofs.close();
		if (!ofs)
			return;
	}
	if (!MoveFileExA(tmp.c_str(), cachePath.c_str(), MOVEFILE_REPLACE_EXISTING))
		DeleteFileA(tmp.c_str());
}
