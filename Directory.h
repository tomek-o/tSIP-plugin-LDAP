/** \file
	\brief Local copy of the whole directory (preload / sync mode)

	- whole directory (preloadFilter) fetched with paged results by own thread, every preloadIntervalMin,
	- kept in <profile>\LDAP_directory.json: available right after start and when the server is down,
	  discarded when server / base DN / filter / attributes change,
	- used by the page ("show all", filtering locally as you type) and by caller name resolution
	  (no network),
	- if the server stops the fetch (size / time limit for the user, no paging support) the copy is
	  marked incomplete: page falls back to live search, names not found in the copy are looked up in LDAP.

	Data is immutable once built (shared_ptr), readers do not block the sync thread.
*/
#ifndef DirectoryH
#define DirectoryH

#include "Config.h"
#include "Ldap.h"

#include <windows.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct DirectoryData
{
	std::vector<LdapEntry> entries;			///< sorted by name
	std::vector<std::wstring> lowerText;	///< per entry: name, company, department - lower case, for filtering
	std::vector<std::string> phoneDigits;	///< per entry: digits of all numbers separated with '|'
	std::map<std::string, size_t> byNumber;	///< normalized number -> entry index
	std::multimap<std::string, std::string> bySuffix;	///< last MIN_SUFFIX_DIGITS digits -> normalized number
	bool complete;
	long long synced;		///< unix time of the fetch
	DirectoryData(void): complete(false), synced(0)
	{}

	/** \brief Rebuild lowerText / phoneDigits / indexes from entries (sorts entries) */
	void BuildIndex(void);
	/** \brief Entries matching text (substring of name / company / department, or digits in numbers) */
	void Filter(const std::string &text, std::vector<LdapEntry> &result) const;
	/** \return true if found (name set) */
	bool FindNumber(const std::string &normalized, std::string &name) const;
};

class Directory
{
public:
	Directory(void);
	~Directory();

	/** \param notifyWnd window receiving notifyMsg when data changed (may be NULL) */
	bool Start(const Config &cfg, const std::string &path, HWND notifyWnd, UINT notifyMsg);
	void Stop(void);
	bool IsRunning(void) const
	{
		return thread != NULL;
	}

	/** \return current data, NULL if not available (not loaded / fetched yet) */
	std::shared_ptr<const DirectoryData> Get(void);

	/** \brief Caller name from the local copy
		\return true if answer is final: found, or not found in complete copy; false: ask LDAP
	*/
	bool LookupNumber(const std::string &normalized, bool &found, std::string &name);

	std::string StatusText(void);
	/** \brief Fetch now (e.g. from settings) */
	void SyncNow(void);

private:
	static DWORD WINAPI ThreadProc(LPVOID param);
	void Run(void);
	bool Load(void);
	void Save(const DirectoryData &data);
	std::string Fingerprint(void) const;
	void Set(std::shared_ptr<const DirectoryData> d, const std::string &error);

	Config cfg;
	std::string path;
	HWND notifyWnd;
	UINT notifyMsg;
	CRITICAL_SECTION cs;
	std::shared_ptr<const DirectoryData> data;
	std::string lastError;
	bool syncing;
	HANDLE thread;
	HANDLE stopEvent;
	HANDLE syncEvent;
};

#endif
