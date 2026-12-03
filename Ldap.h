/** \file
	\brief LDAP client (Windows wldap32): connection, bind, search

	Not thread-safe: one LdapClient is used by one thread (Searcher thread or settings dialog test).
	All strings UTF-8.
*/
#ifndef LdapH
#define LdapH

#include "Config.h"

#include <string>
#include <vector>

struct LdapPhone
{
	std::string attr;		///< attribute name (telephoneNumber, mobile, ...)
	std::string number;
};

struct LdapEntry
{
	std::string dn;
	std::string name;
	std::string company;
	std::string department;
	std::vector<LdapPhone> phones;
};

class LdapClient
{
public:
	LdapClient(void);
	~LdapClient();

	/** \brief Connect (TLS if configured) and bind
		\return 0 on success
	*/
	int Connect(const Config &cfg, std::string &error);
	void Disconnect(void);
	bool IsConnected(void) const
	{
		return ld != NULL;
	}

	/** \brief Search using cfg.filter ({q} = escaped text), at most cfg.maxResults entries
		\param truncated set if there are more matching entries than returned
		\return 0 on success (also when truncated), connection is closed on connection errors
	*/
	int Search(const Config &cfg, const std::string &text, std::vector<LdapEntry> &entries, bool &truncated, std::string &error);
	/** \brief Search using cfg.filter as it is (no {q} replacement) */
	int SearchFilter(const Config &cfg, std::vector<LdapEntry> &entries, bool &truncated, std::string &error);

	/** \brief Fetch all entries matching filter using paged results (page size PAGE_SIZE)
		\param maxEntries safety limit
		\param stopEvent HANDLE, signaled: fetching is stopped
		\param complete false if server stopped the fetch (size / time limit, paging not supported)
			or maxEntries reached - entries contain what was received
		\return 0 if something was received (check complete / error), -1 on failure
	*/
	int SearchAll(const Config &cfg, const std::string &filter, unsigned int maxEntries, void *stopEvent,
		std::vector<LdapEntry> &entries, bool &complete, std::string &error);
	enum { PAGE_SIZE = 500 };

	/** \brief Escape value for LDAP filter (RFC 4515): * ( ) \ NUL */
	static std::string EscapeFilterValue(const std::string &value);

private:
	void *ld;		///< LDAP* (winldap.h kept out of this header)
	std::string ErrorText(unsigned long code) const;
};

#endif
