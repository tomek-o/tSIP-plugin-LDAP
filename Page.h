/** \file
	\brief GUI of the "LDAP" page of the main tSIP window: search edit, status, list of results with
	context menu (call, message, copy) - like the Neighbours page

	Search-first: list is empty until search text is typed; search starts ~300 ms after the last key
	(or at once with Enter) and is executed by the Searcher thread.
	With complete local copy of the directory (preload): all entries are shown when search text is empty,
	typed text filters the local copy (no network). List is virtual (LVS_OWNERDATA) - large directories.
	Everything here runs in the tSIP main (GUI) thread.
*/
#ifndef PageH
#define PageH

#include "Searcher.h"

#include <windows.h>
#include <commctrl.h>
#include <string>
#include <vector>

class Page
{
public:
	/** \brief Callbacks into the plugin (GUI thread) */
	class Actions
	{
	public:
		virtual ~Actions()
		{}
		/** \return request sequence number, 0 if search is not possible (status set) */
		virtual int Search(const std::string &text, std::string &status) = 0;
		virtual SearchResult GetResult(void) = 0;
		virtual void Call(const LdapEntry &entry, const LdapPhone &phone) = 0;
		virtual void Message(const LdapEntry &entry, const LdapPhone &phone) = 0;
		/** \brief Text shown when search text is empty (e.g. "not configured") */
		virtual std::string IdleStatus(void) = 0;
		/** \brief Search in complete local copy (empty text: all entries)
			\return false if local copy is not available / incomplete (live search is used)
		*/
		virtual bool LocalSearch(const std::string &text, std::vector<LdapEntry> &result, std::string &status) = 0;
	};

	/** \brief Message posted by Searcher when result is ready (wParam = seq) */
	static const UINT WM_SEARCH_DONE = WM_APP + 2;
	/** \brief Message posted by Directory when local copy changed / is being fetched */
	static const UINT WM_DIRECTORY_CHANGED = WM_APP + 3;

	Page(void);
	~Page();

	bool Create(HWND parent, int width, int height, Actions *actions);
	void Destroy(void);
	HWND GetHandle(void) const
	{
		return wnd;
	}

private:
	static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
	/** \brief Edit subclass (GWLP_WNDPROC - works also with comctl32 older than v6) */
	static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
	LRESULT OnMessage(UINT msg, WPARAM wParam, LPARAM lParam);
	void Layout(int width, int height);
	void StartSearch(void);
	std::string GetSearchText(void);
	void OnDirectoryChanged(void);
	void OnGetDispInfo(NMLVDISPINFOW *di);
	void OnSearchDone(int seq);
	void FillList(void);
	void SetStatus(const std::string &text);
	int SelectedIndex(void) const;
	void OnCallFirst(void);
	void ShowContextMenu(int x, int y);
	void CopyToClipboard(const std::string &text);

	HWND wnd;
	HWND edit;
	HWND status;
	HWND list;
	HFONT font;
	WNDPROC editOrigProc;
	Actions *actions;
	int currentSeq;
	std::string lastText;
	std::vector<LdapEntry> shown;
	bool showingLocal;		///< shown entries come from local copy
	std::wstring dispBuf;
};

#endif
