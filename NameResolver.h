/** \file
	\brief Caller name resolution (tSIP name provider, "resolve_name" event) with persistent cache

	- cache key: normalized number (digits only, international "+" / "00" and leading zeros removed),
	  so "+48 22 123-45-67", "0048221234567" and "221234567" share one key,
	- found entries cached for cacheTtlHours, "not found" for negativeCacheTtlMin; errors (timeout,
	  server down) are not cached,
	- expired entry is answered at once and refreshed in background (stale-while-revalidate),
	- cache saved to <profile>\LDAP_cache.json (periodically and on stop), discarded when server /
	  base DN / attributes change, at most MAX_ENTRIES entries (least recently used dropped),
	- cache misses are looked up by a worker thread with own LDAP connection: search by last digits
	  (wildcards between digits), candidates verified by comparing normalized numbers.
*/
#ifndef NameResolverH
#define NameResolverH

#include "Config.h"
#include "Ldap.h"

#include <windows.h>
#include <deque>
#include <map>
#include <string>
#include <vector>

class Directory;

class NameResolver
{
public:
	/** \brief Local copy of the directory (preload mode) used before cache / LDAP; NULL: not used */
	void SetDirectory(Directory *d)
	{
		directory = d;
	}

	NameResolver(void);
	~NameResolver();

	bool Start(const Config &cfg, const std::string &cachePath);
	void Stop(void);

	/** \brief Handle "resolve_name" event (main thread): answers from cache directly (SetResolvedName),
		queues lookup otherwise */
	void OnResolveName(const char *json);

	/** \brief Entries found by page search - their numbers are added to the cache */
	void AddEntries(const std::vector<LdapEntry> &entries);

	/** \brief Remove all cached entries (also the file) */
	void Clear(void);
	unsigned int GetCacheSize(void);

	/** \brief "+48 22 123-45-67" -> "48221234567"; "" if there are no digits */
	static std::string NormalizeNumber(const std::string &number);
	/** \brief Same number: equal, or longer one ends with shorter one of at least MIN_SUFFIX_DIGITS
		(national vs international form); short numbers (extensions) have to be equal */
	static bool NumbersMatch(const std::string &a, const std::string &b);
	/** \brief LDAP filter looking for the number in phone attributes (last digits, wildcards between) */
	static std::string NumberFilter(const Config &cfg, const std::string &normalized);

	enum { MIN_SUFFIX_DIGITS = 6, FILTER_DIGITS = 7, MAX_ENTRIES = 10000 };

private:
	struct CacheEntry
	{
		bool found;
		std::string name;		///< UTF-8
		long long updated;		///< unix time of the lookup
		long long lastUse;
		CacheEntry(void): found(false), updated(0), lastUse(0) {}
	};
	struct Lookup
	{
		std::string key;
		std::vector<int> requestIds;	///< requests waiting for the answer (none: background refresh)
	};

	static DWORD WINAPI ThreadProc(LPVOID param);
	void Run(void);
	/** \return 0: found / not found (result valid), -1: error (not cached) */
	int LdapLookup(LdapClient &client, const std::string &key, bool &found, std::string &name, std::string &error);
	void Answer(int requestId, bool found, const std::string &name, const char *how);
	void Queue(const std::string &key, int requestId);
	void LoadCache(void);
	void SaveCache(void);
	void TrimCache(void);
	std::string Fingerprint(void) const;
	static long long Now(void);

	Config cfg;
	Directory *directory;
	std::string cachePath;
	CRITICAL_SECTION cs;
	std::map<std::string, CacheEntry> cache;
	bool dirty;
	std::deque<Lookup> queue;
	HANDLE thread;
	HANDLE stopEvent;
	HANDLE wakeEvent;
};

#endif
