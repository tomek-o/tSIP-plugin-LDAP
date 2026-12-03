/** \file
	\brief Worker thread executing LDAP searches requested by the page (GUI never waits for network)

	Only the newest request matters: requests queued while a search is running replace each other.
	Result is stored and the page window is notified with PostMessage.
*/
#ifndef SearcherH
#define SearcherH

#include "Config.h"
#include "Ldap.h"

#include <windows.h>
#include <string>
#include <vector>

struct SearchResult
{
	int seq;			///< request sequence number (Searcher::Request)
	std::string text;
	bool ok;
	bool truncated;		///< more matching entries than returned (refine search)
	std::string error;
	std::vector<LdapEntry> entries;
	SearchResult(void): seq(0), ok(false), truncated(false)
	{}
};

class Searcher
{
public:
	Searcher(void);
	~Searcher();

	/** \param notifyWnd window receiving notifyMsg (wParam = seq) when result is ready */
	bool Start(const Config &cfg, HWND notifyWnd, UINT notifyMsg);
	void Stop(void);

	/** \return sequence number of the request */
	int Request(const std::string &text);
	/** \brief Latest result (GUI thread) */
	SearchResult GetResult(void);

private:
	static DWORD WINAPI ThreadProc(LPVOID param);
	void Run(void);

	Config cfg;
	HWND notifyWnd;
	UINT notifyMsg;
	HANDLE thread;
	HANDLE stopEvent;
	HANDLE requestEvent;
	CRITICAL_SECTION cs;
	int seqCounter;
	bool requestPending;
	int requestSeq;
	std::string requestText;
	SearchResult result;
};

#endif
