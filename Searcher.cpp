#include "Searcher.h"
#include "Host.h"

#include <algorithm>

namespace
{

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

/** names are UTF-8: compared as UTF-16 with user locale rules */
bool LessByName(const LdapEntry &a, const LdapEntry &b)
{
	const std::wstring wa = ToWide(a.name), wb = ToWide(b.name);
	return CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, wa.c_str(), -1, wb.c_str(), -1) == CSTR_LESS_THAN;
}

}	// namespace

Searcher::Searcher(void):
	notifyWnd(NULL),
	notifyMsg(0),
	thread(NULL),
	stopEvent(NULL),
	requestEvent(NULL),
	seqCounter(0),
	requestPending(false),
	requestSeq(0)
{
	InitializeCriticalSection(&cs);
}

Searcher::~Searcher()
{
	Stop();
	DeleteCriticalSection(&cs);
}

bool Searcher::Start(const Config &c, HWND wnd, UINT msg)
{
	Stop();
	cfg = c;
	notifyWnd = wnd;
	notifyMsg = msg;
	requestPending = false;
	result = SearchResult();
	stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
	requestEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
	thread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
	return thread != NULL;
}

void Searcher::Stop(void)
{
	if (thread)
	{
		SetEvent(stopEvent);
		// a search in progress ends at the latest after the configured timeout
		WaitForSingleObject(thread, INFINITE);
		CloseHandle(thread);
		thread = NULL;
	}
	if (stopEvent)
	{
		CloseHandle(stopEvent);
		stopEvent = NULL;
	}
	if (requestEvent)
	{
		CloseHandle(requestEvent);
		requestEvent = NULL;
	}
	notifyWnd = NULL;
}

int Searcher::Request(const std::string &text)
{
	EnterCriticalSection(&cs);
	int seq = ++seqCounter;
	requestSeq = seq;
	requestText = text;
	requestPending = true;
	LeaveCriticalSection(&cs);
	if (requestEvent)
		SetEvent(requestEvent);
	return seq;
}

SearchResult Searcher::GetResult(void)
{
	EnterCriticalSection(&cs);
	SearchResult r = result;
	LeaveCriticalSection(&cs);
	return r;
}

DWORD WINAPI Searcher::ThreadProc(LPVOID param)
{
	static_cast<Searcher*>(param)->Run();
	return 0;
}

void Searcher::Run(void)
{
	LdapClient client;
	for (;;)
	{
		HANDLE handles[2] = { stopEvent, requestEvent };
		DWORD rc = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
		if (rc != WAIT_OBJECT_0 + 1)
			break;

		SearchResult r;
		EnterCriticalSection(&cs);
		if (!requestPending)
		{
			LeaveCriticalSection(&cs);
			continue;
		}
		r.seq = requestSeq;
		r.text = requestText;
		requestPending = false;
		LeaveCriticalSection(&cs);

		const bool wasConnected = client.IsConnected();
		int status = client.Search(cfg, r.text, r.entries, r.truncated, r.error);
		if (status != 0 && wasConnected && !client.IsConnected())
		{
			// connection lost (server restarted, idle connection closed): reconnect once
			HostLog("%s - reconnecting", r.error.c_str());
			r.error.clear();
			status = client.Search(cfg, r.text, r.entries, r.truncated, r.error);
		}
		r.ok = (status == 0);
		if (!r.ok)
			HostLog("%s", r.error.c_str());
		std::sort(r.entries.begin(), r.entries.end(), LessByName);

		if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
			break;
		EnterCriticalSection(&cs);
		result = r;
		LeaveCriticalSection(&cs);
		if (notifyWnd)
			PostMessage(notifyWnd, notifyMsg, static_cast<WPARAM>(r.seq), 0);
	}
	client.Disconnect();
}
