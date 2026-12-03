/** \file
	\brief Plugin configuration, stored as JSON (LDAP.cfg) in tSIP profile directory

	All strings are UTF-8. Password is stored encrypted with DPAPI (current Windows user).
*/
#ifndef ConfigH
#define ConfigH

#include <string>
#include <vector>

struct Config
{
	enum Security {
		SECURITY_NONE = 0,		///< plain ldap://
		SECURITY_STARTTLS = 1,	///< ldap:// + StartTLS
		SECURITY_LDAPS = 2		///< ldaps://
	};
	enum Auth {
		AUTH_ANONYMOUS = 0,
		AUTH_SIMPLE = 1,		///< bind DN + password
		AUTH_WINDOWS = 2		///< current Windows user (SSPI / Negotiate: Kerberos / NTLM)
	};

	/** \brief Server(s): host or host:port, more servers separated with spaces (tried in order) */
	std::string servers;
	unsigned int port;			///< 0: default (389, LDAPS: 636); used for servers without own port
	int security;
	bool verifyCertificate;		///< false: accept any server certificate (testing only)
	int auth;
	std::string bindDn;
	std::string password;		///< plain text in memory only
	bool signSeal;				///< Windows authentication: sign and encrypt traffic (also without TLS)
	std::string baseDn;
	/** \brief Search filter, {q} replaced with escaped search text */
	std::string filter;
	std::string attrName;
	std::string attrPhones;		///< comma separated
	std::string attrCompany;
	std::string attrDepartment;
	unsigned int maxResults;
	unsigned int timeoutSec;
	int accountId;				///< account used for calls / messages, -1: current
	bool resolveNames;			///< caller name for incoming / outgoing calls (tSIP name provider)
	unsigned int cacheTtlHours;			///< names found are looked up again after this time
	unsigned int negativeCacheTtlMin;	///< numbers not found are looked up again after this time
	bool preload;				///< keep local copy of the whole directory (page "show all", names without network)
	unsigned int preloadIntervalMin;	///< local copy is fetched again after this time
	std::string preloadFilter;	///< filter selecting all entries for the local copy
	unsigned int maxPreloadEntries;		///< safety limit for the local copy

	Config(void);

	void ApplyPresetActiveDirectory(void);
	void ApplyPresetOpenLdap(void);
	/** \brief Public test server: Forum Systems online LDAP test server (read-only, no TLS) -
		ldap.forumsys.com, few dozen users (einstein, newton, tesla, ...), some with telephoneNumber */
	void ApplyPresetPublicForumSystems(void);
	/** \brief Public server: db.debian.org (Debian developers, anonymous, no phone numbers) -
		useful for testing larger result sets / size limits */
	void ApplyPresetPublicDebian(void);

	std::vector<std::string> PhoneAttributes(void) const;
	unsigned int EffectivePort(void) const;

	enum LoadStatus {
		LOAD_OK = 0,
		LOAD_NOT_FOUND = -1,
		LOAD_INVALID = -2
	};
	int Load(const std::string &path);
	int Save(const std::string &path) const;
};

#endif
