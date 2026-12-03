#include "Ldap.h"

#include <windows.h>
#include <wincrypt.h>
#include <winldap.h>
#include <winber.h>
#include <algorithm>
#include <cstdio>

namespace
{

std::wstring ToWide(const std::string &utf8)
{
	if (utf8.empty())
		return std::wstring();
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
	if (len <= 1)
		return std::wstring();
	std::wstring w(len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &w[0], len);
	w.resize(len - 1);
	return w;
}

std::string ToUtf8(const wchar_t *w)
{
	if (w == NULL || *w == L'\0')
		return std::string();
	int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
	if (len <= 1)
		return std::string();
	std::string s(len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], len, NULL, NULL);
	s.resize(len - 1);
	return s;
}

/** \brief Server certificate callback accepting any certificate (verification disabled in settings) */
BOOLEAN __cdecl AcceptAnyCertificate(PLDAP, PCCERT_CONTEXT *serverCert)
{
	if (serverCert && *serverCert)
		CertFreeCertificateContext(*serverCert);	// callback owns the certificate
	return TRUE;
}

bool IsConnectionError(ULONG rc)
{
	return rc == LDAP_SERVER_DOWN || rc == LDAP_UNAVAILABLE || rc == LDAP_CONNECT_ERROR ||
		rc == LDAP_TIMEOUT || rc == LDAP_BUSY || rc == LDAP_LOCAL_ERROR;
}

std::string GetValue(LDAP *ld, LDAPMessage *entry, const std::wstring &attr)
{
	if (attr.empty())
		return std::string();
	PWCHAR *vals = ldap_get_valuesW(ld, entry, const_cast<PWCHAR>(attr.c_str()));
	if (vals == NULL)
		return std::string();
	std::string v = ToUtf8(vals[0]);
	ldap_value_freeW(vals);
	return v;
}

}	// namespace

LdapClient::LdapClient(void): ld(NULL)
{}

LdapClient::~LdapClient()
{
	Disconnect();
}

void LdapClient::Disconnect(void)
{
	if (ld)
	{
		ldap_unbind(static_cast<LDAP*>(ld));
		ld = NULL;
	}
}

std::string LdapClient::ErrorText(unsigned long code) const
{
	std::string text = ToUtf8(ldap_err2stringW(code));
	char buf[32];
	snprintf(buf, sizeof(buf), " (0x%02lX)", code);
	text += buf;
	if (ld)
	{
		PWCHAR serverError = NULL;
		if (ldap_get_optionW(static_cast<LDAP*>(ld), LDAP_OPT_SERVER_ERROR, &serverError) == LDAP_SUCCESS && serverError)
		{
			std::string s = ToUtf8(serverError);
			ldap_memfreeW(serverError);
			if (!s.empty())
				text += ": " + s;
		}
	}
	return text;
}

int LdapClient::Connect(const Config &cfg, std::string &error)
{
	Disconnect();
	if (cfg.servers.empty())
	{
		error = "no LDAP server configured";
		return -1;
	}
	std::wstring hosts = ToWide(cfg.servers);
	const ULONG port = cfg.EffectivePort();
	LDAP *l = (cfg.security == Config::SECURITY_LDAPS) ?
		ldap_sslinitW(const_cast<PWCHAR>(hosts.c_str()), port, 1) :
		ldap_initW(const_cast<PWCHAR>(hosts.c_str()), port);
	if (l == NULL)
	{
		error = "ldap_init failed: " + ErrorText(LdapGetLastError());
		return -1;
	}
	ld = l;

	ULONG version = LDAP_VERSION3;
	ldap_set_optionW(l, LDAP_OPT_PROTOCOL_VERSION, &version);
	ldap_set_optionW(l, LDAP_OPT_REFERRALS, LDAP_OPT_OFF);	// AD: referrals to other domains would block / fail
	ULONG timeLimit = cfg.timeoutSec;
	ldap_set_optionW(l, LDAP_OPT_TIMELIMIT, &timeLimit);
	if (!cfg.verifyCertificate && cfg.security != Config::SECURITY_NONE)
		ldap_set_optionW(l, LDAP_OPT_SERVER_CERTIFICATE, reinterpret_cast<void*>(&AcceptAnyCertificate));
	if (cfg.auth == Config::AUTH_WINDOWS && cfg.signSeal && cfg.security == Config::SECURITY_NONE)
	{
		ldap_set_optionW(l, LDAP_OPT_SIGN, LDAP_OPT_ON);
		ldap_set_optionW(l, LDAP_OPT_ENCRYPT, LDAP_OPT_ON);
	}

	l_timeval timeout;
	timeout.tv_sec = cfg.timeoutSec;
	timeout.tv_usec = 0;
	ULONG rc = ldap_connect(l, &timeout);
	if (rc != LDAP_SUCCESS)
	{
		error = "connection to " + cfg.servers + " failed: " + ErrorText(rc);
		if (cfg.security == Config::SECURITY_LDAPS)
			error += " - check server certificate (trusted by Windows, name matching server) and TLS versions "
				"(Windows 7: TLS 1.2 has to be enabled in the registry)";
		Disconnect();
		return -1;
	}
	if (cfg.security == Config::SECURITY_STARTTLS)
	{
		ULONG serverRc = 0;
		rc = ldap_start_tls_sW(l, &serverRc, NULL, NULL, NULL);
		if (rc != LDAP_SUCCESS)
		{
			error = "StartTLS failed: " + ErrorText(rc) + " - check server certificate and TLS versions "
				"(Windows 7: TLS 1.2 has to be enabled in the registry)";
			Disconnect();
			return -1;
		}
	}

	switch (cfg.auth)
	{
	case Config::AUTH_SIMPLE: {
		if (cfg.bindDn.empty() || cfg.password.empty())
		{
			// bind DN with empty password = "unauthenticated bind" (RFC 4513), servers may accept it as anonymous
			error = "bind DN and password required (use anonymous authentication if intended)";
			Disconnect();
			return -1;
		}
		std::wstring dn = ToWide(cfg.bindDn);
		std::wstring pw = ToWide(cfg.password);
		rc = ldap_simple_bind_sW(l, const_cast<PWCHAR>(dn.c_str()), const_cast<PWCHAR>(pw.c_str()));
		SecureZeroMemory(&pw[0], pw.size() * sizeof(wchar_t));
		break;
	}
	case Config::AUTH_WINDOWS:
		rc = ldap_bind_sW(l, NULL, NULL, LDAP_AUTH_NEGOTIATE);
		break;
	default:
		rc = ldap_simple_bind_sW(l, NULL, NULL);
		break;
	}
	if (rc != LDAP_SUCCESS)
	{
		error = "bind failed: " + ErrorText(rc);
		Disconnect();
		return -1;
	}
	return 0;
}

std::string LdapClient::EscapeFilterValue(const std::string &value)
{
	std::string out;
	for (size_t i = 0; i < value.size(); i++)
	{
		const unsigned char c = static_cast<unsigned char>(value[i]);
		if (c == '*' || c == '(' || c == ')' || c == '\\' || c == 0)
		{
			char buf[4];
			snprintf(buf, sizeof(buf), "\\%02x", c);
			out += buf;
		}
		else
		{
			out += static_cast<char>(c);
		}
	}
	return out;
}

int LdapClient::Search(const Config &cfg, const std::string &text, std::vector<LdapEntry> &entries, bool &truncated, std::string &error)
{
	entries.clear();
	truncated = false;
	if (text.empty())
	{
		error = "empty search text";
		return -1;
	}
	Config c = cfg;
	const std::string escaped = EscapeFilterValue(text);
	for (std::string::size_type pos = 0; (pos = c.filter.find("{q}", pos)) != std::string::npos; pos += escaped.size())
		c.filter.replace(pos, 3, escaped);
	return SearchFilter(c, entries, truncated, error);
}

namespace
{

/** \brief Requested attributes (name first) - strings kept in attrNames */
void BuildAttrs(const Config &cfg, std::vector<std::wstring> &attrNames, std::vector<PWCHAR> &attrs)
{
	const std::vector<std::string> phoneAttrs = cfg.PhoneAttributes();
	attrNames.clear();
	attrNames.push_back(ToWide(cfg.attrName));
	if (!cfg.attrCompany.empty())
		attrNames.push_back(ToWide(cfg.attrCompany));
	if (!cfg.attrDepartment.empty())
		attrNames.push_back(ToWide(cfg.attrDepartment));
	for (size_t i = 0; i < phoneAttrs.size(); i++)
		attrNames.push_back(ToWide(phoneAttrs[i]));
	attrs.clear();
	for (size_t i = 0; i < attrNames.size(); i++)
		attrs.push_back(const_cast<PWCHAR>(attrNames[i].c_str()));
	attrs.push_back(NULL);
}

void ParseEntries(LDAP *l, LDAPMessage *res, const Config &cfg, std::vector<LdapEntry> &entries)
{
	const std::vector<std::string> phoneAttrs = cfg.PhoneAttributes();
	const std::wstring attrName = ToWide(cfg.attrName);
	const std::wstring attrCompany = ToWide(cfg.attrCompany);
	const std::wstring attrDepartment = ToWide(cfg.attrDepartment);
	std::vector<std::wstring> phoneAttrsW;
	for (size_t i = 0; i < phoneAttrs.size(); i++)
		phoneAttrsW.push_back(ToWide(phoneAttrs[i]));
	for (LDAPMessage *e = ldap_first_entry(l, res); e != NULL; e = ldap_next_entry(l, e))
	{
		LdapEntry entry;
		PWCHAR dn = ldap_get_dnW(l, e);
		if (dn)
		{
			entry.dn = ToUtf8(dn);
			ldap_memfreeW(dn);
		}
		entry.name = GetValue(l, e, attrName);
		if (entry.name.empty())
			entry.name = entry.dn;
		entry.company = GetValue(l, e, attrCompany);
		entry.department = GetValue(l, e, attrDepartment);
		for (size_t i = 0; i < phoneAttrs.size(); i++)
		{
			PWCHAR *vals = ldap_get_valuesW(l, e, const_cast<PWCHAR>(phoneAttrsW[i].c_str()));
			if (vals == NULL)
				continue;
			for (int k = 0; vals[k] != NULL; k++)
			{
				LdapPhone p;
				p.attr = phoneAttrs[i];
				p.number = ToUtf8(vals[k]);
				if (!p.number.empty())
					entry.phones.push_back(p);
			}
			ldap_value_freeW(vals);
		}
		entries.push_back(entry);
	}
}

}	// namespace

int LdapClient::SearchFilter(const Config &cfg, std::vector<LdapEntry> &entries, bool &truncated, std::string &error)
{
	entries.clear();
	truncated = false;
	if (ld == NULL && Connect(cfg, error) != 0)
		return -1;
	LDAP *l = static_cast<LDAP*>(ld);

	std::vector<std::wstring> attrNames;
	std::vector<PWCHAR> attrs;
	BuildAttrs(cfg, attrNames, attrs);
	std::wstring base = ToWide(cfg.baseDn);
	std::wstring wfilter = ToWide(cfg.filter);
	l_timeval timeout;
	timeout.tv_sec = cfg.timeoutSec;
	timeout.tv_usec = 0;
	LDAPMessage *res = NULL;
	ULONG rc = ldap_search_ext_sW(l, const_cast<PWCHAR>(base.c_str()), LDAP_SCOPE_SUBTREE,
		const_cast<PWCHAR>(wfilter.c_str()), &attrs[0], 0, NULL, NULL, &timeout, cfg.maxResults, &res);
	if (rc != LDAP_SUCCESS && rc != LDAP_SIZELIMIT_EXCEEDED && rc != LDAP_TIMELIMIT_EXCEEDED)
	{
		error = "search failed: " + ErrorText(rc);
		if (res)
			ldap_msgfree(res);
		if (IsConnectionError(rc))
			Disconnect();		// reconnected with next search
		return -1;
	}
	truncated = (rc != LDAP_SUCCESS);
	ParseEntries(l, res, cfg, entries);
	if (res)
		ldap_msgfree(res);
	if (entries.size() > cfg.maxResults)
	{
		entries.resize(cfg.maxResults);
		truncated = true;
	}
	return 0;
}

int LdapClient::SearchAll(const Config &cfg, const std::string &filter, unsigned int maxEntries, void *stopEvent,
	std::vector<LdapEntry> &entries, bool &complete, std::string &error)
{
	entries.clear();
	complete = false;
	if (ld == NULL && Connect(cfg, error) != 0)
		return -1;
	LDAP *l = static_cast<LDAP*>(ld);

	std::vector<std::wstring> attrNames;
	std::vector<PWCHAR> attrs;
	BuildAttrs(cfg, attrNames, attrs);
	std::wstring base = ToWide(cfg.baseDn);
	std::wstring wfilter = ToWide(filter);
	l_timeval timeout;
	timeout.tv_sec = cfg.timeoutSec;
	timeout.tv_usec = 0;

	// paged results control (RFC 2696): server limits (AD MaxPageSize 1000) apply per page only
	PLDAPSearch search = ldap_search_init_pageW(l, const_cast<PWCHAR>(base.c_str()), LDAP_SCOPE_SUBTREE,
		const_cast<PWCHAR>(wfilter.c_str()), &attrs[0], 0, NULL, NULL, cfg.timeoutSec, maxEntries, NULL);
	if (search == NULL)
	{
		error = "paged search failed: " + ErrorText(LdapGetLastError());
		return -1;
	}
	ULONG rc = LDAP_SUCCESS;
	bool paged = true;
	for (;;)
	{
		if (stopEvent && WaitForSingleObject(static_cast<HANDLE>(stopEvent), 0) == WAIT_OBJECT_0)
		{
			ldap_search_abandon_page(l, search);
			error = "stopped";
			return -1;
		}
		ULONG total = 0;
		LDAPMessage *res = NULL;
		rc = ldap_get_next_page_s(l, search, &timeout, PAGE_SIZE, &total, &res);
		if (res)
		{
			ParseEntries(l, res, cfg, entries);
			ldap_msgfree(res);
		}
		if (rc == LDAP_NO_RESULTS_RETURNED)
		{
			rc = LDAP_SUCCESS;		// all pages received
			break;
		}
		if (rc != LDAP_SUCCESS)
		{
			if ((rc == LDAP_UNAVAILABLE_CRIT_EXTENSION || rc == LDAP_NOT_SUPPORTED) && entries.empty())
				paged = false;		// server without paging: single search below
			break;
		}
		if (entries.size() >= maxEntries)
		{
			rc = LDAP_SIZELIMIT_EXCEEDED;
			break;
		}
	}
	ldap_search_abandon_page(l, search);

	if (!paged)
	{
		LDAPMessage *res = NULL;
		rc = ldap_search_ext_sW(l, const_cast<PWCHAR>(base.c_str()), LDAP_SCOPE_SUBTREE,
			const_cast<PWCHAR>(wfilter.c_str()), &attrs[0], 0, NULL, NULL, &timeout, maxEntries, &res);
		if (res)
		{
			ParseEntries(l, res, cfg, entries);
			ldap_msgfree(res);
		}
	}

	if (rc == LDAP_SUCCESS)
	{
		complete = true;
	}
	else if (rc == LDAP_SIZELIMIT_EXCEEDED || rc == LDAP_ADMIN_LIMIT_EXCEEDED || rc == LDAP_TIMELIMIT_EXCEEDED)
	{
		error = "incomplete (" + ErrorText(rc) + (paged ? "" : ", server does not support paged results") + ")";
	}
	else
	{
		error = "fetching directory failed: " + ErrorText(rc);
		if (IsConnectionError(rc))
			Disconnect();
		if (entries.empty())
			return -1;
	}
	if (entries.size() > maxEntries)
	{
		entries.resize(maxEntries);
		complete = false;
	}
	return 0;
}
