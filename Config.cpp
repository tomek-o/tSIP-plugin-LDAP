#include "Config.h"

#include <json/json.h>
#include <windows.h>
#include <wincrypt.h>
#include <fstream>
#include <sstream>

namespace
{

const char ENTROPY[] = "tSIP-plugin-LDAP";

std::string ProtectPassword(const std::string &plain)
{
	if (plain.empty())
		return std::string();
	DATA_BLOB in, out, entropy;
	in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
	in.cbData = static_cast<DWORD>(plain.size());
	entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(ENTROPY));
	entropy.cbData = sizeof(ENTROPY) - 1;
	if (!CryptProtectData(&in, L"tSIP LDAP plugin", &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return std::string();
	DWORD len = 0;
	std::string b64;
	if (CryptBinaryToStringA(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, NULL, &len))
	{
		b64.resize(len);
		CryptBinaryToStringA(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &b64[0], &len);
		b64.resize(len);
	}
	SecureZeroMemory(out.pbData, out.cbData);
	LocalFree(out.pbData);
	return b64;
}

std::string UnprotectPassword(const std::string &b64)
{
	if (b64.empty())
		return std::string();
	DWORD len = 0;
	if (!CryptStringToBinaryA(b64.c_str(), 0, CRYPT_STRING_BASE64, NULL, &len, NULL, NULL))
		return std::string();
	std::vector<BYTE> bin(len);
	if (!CryptStringToBinaryA(b64.c_str(), 0, CRYPT_STRING_BASE64, &bin[0], &len, NULL, NULL))
		return std::string();
	DATA_BLOB in, out, entropy;
	in.pbData = &bin[0];
	in.cbData = len;
	entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(ENTROPY));
	entropy.cbData = sizeof(ENTROPY) - 1;
	if (!CryptUnprotectData(&in, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return std::string();
	std::string plain(reinterpret_cast<char*>(out.pbData), out.cbData);
	SecureZeroMemory(out.pbData, out.cbData);
	LocalFree(out.pbData);
	return plain;
}

std::string Trim(const std::string &s)
{
	size_t b = s.find_first_not_of(" \t");
	if (b == std::string::npos)
		return std::string();
	size_t e = s.find_last_not_of(" \t");
	return s.substr(b, e - b + 1);
}

}	// namespace

Config::Config(void):
	port(0),
	security(SECURITY_NONE),
	verifyCertificate(true),
	auth(AUTH_ANONYMOUS),
	signSeal(true),
	maxResults(50),
	timeoutSec(10),
	accountId(-1),
	resolveNames(true),
	cacheTtlHours(24),
	negativeCacheTtlMin(60),
	preload(false),
	preloadIntervalMin(60),
	maxPreloadEntries(100000)
{
	ApplyPresetOpenLdap();
}

void Config::ApplyPresetActiveDirectory(void)
{
	filter = "(&(objectCategory=person)(objectClass=user)(|(displayName=*{q}*)(cn=*{q}*)"
		"(telephoneNumber=*{q}*)(mobile=*{q}*)(ipPhone=*{q}*)))";
	attrName = "displayName";
	attrPhones = "telephoneNumber,mobile,ipPhone,homePhone";
	// enabled users with any phone number (1.2.840.113556.1.4.803 = bitwise AND: account disabled flag)
	preloadFilter = "(&(objectCategory=person)(objectClass=user)"
		"(!(userAccountControl:1.2.840.113556.1.4.803:=2))(|(telephoneNumber=*)(mobile=*)(ipPhone=*)(homePhone=*)))";
	attrCompany = "company";
	attrDepartment = "department";
}

void Config::ApplyPresetOpenLdap(void)
{
	filter = "(&(objectClass=inetOrgPerson)(|(cn=*{q}*)(telephoneNumber=*{q}*)(mobile=*{q}*)))";
	attrName = "cn";
	attrPhones = "telephoneNumber,mobile,homePhone";
	attrCompany = "o";
	attrDepartment = "ou";
	preloadFilter = "(objectClass=inetOrgPerson)";
}

void Config::ApplyPresetPublicForumSystems(void)
{
	ApplyPresetOpenLdap();
	servers = "ldap.forumsys.com";
	port = 389;
	security = SECURITY_NONE;
	auth = AUTH_SIMPLE;
	bindDn = "cn=read-only-admin,dc=example,dc=com";
	password = "password";
	baseDn = "dc=example,dc=com";
	filter = "(&(objectClass=person)(|(cn=*{q}*)(uid=*{q}*)(telephoneNumber=*{q}*)(mail=*{q}*)))";
	preloadFilter = "(objectClass=person)";
	attrCompany = "o";
	attrDepartment = "ou";
}

void Config::ApplyPresetPublicDebian(void)
{
	ApplyPresetOpenLdap();
	servers = "db.debian.org";
	port = 389;
	security = SECURITY_NONE;
	auth = AUTH_ANONYMOUS;
	bindDn.clear();
	password.clear();
	baseDn = "dc=debian,dc=org";
	filter = "(&(objectClass=debianAccount)(|(cn=*{q}*)(sn=*{q}*)(uid=*{q}*)))";
	preloadFilter = "(objectClass=debianAccount)";
	attrName = "cn";
	attrPhones = "telephoneNumber";
	attrCompany = "";
	attrDepartment = "";
}

std::vector<std::string> Config::PhoneAttributes(void) const
{
	std::vector<std::string> result;
	std::string::size_type start = 0;
	while (start <= attrPhones.size())
	{
		std::string::size_type comma = attrPhones.find(',', start);
		if (comma == std::string::npos)
			comma = attrPhones.size();
		std::string a = Trim(attrPhones.substr(start, comma - start));
		if (!a.empty())
			result.push_back(a);
		start = comma + 1;
	}
	return result;
}

unsigned int Config::EffectivePort(void) const
{
	if (port)
		return port;
	return security == SECURITY_LDAPS ? 636 : 389;
}

int Config::Load(const std::string &path)
{
	std::ifstream ifs(path.c_str(), std::ios::binary);
	if (!ifs)
		return LOAD_NOT_FOUND;
	std::stringstream ss;
	ss << ifs.rdbuf();
	Json::Value root;
	Json::Reader reader;
	if (!reader.parse(ss.str(), root) || !root.isObject())
		return LOAD_INVALID;

	if (root["servers"].isString())
		servers = root["servers"].asString();
	if (root["port"].isInt() && root["port"].asInt() >= 0 && root["port"].asInt() <= 65535)
		port = static_cast<unsigned int>(root["port"].asInt());
	if (root["security"].isInt() && root["security"].asInt() >= SECURITY_NONE && root["security"].asInt() <= SECURITY_LDAPS)
		security = root["security"].asInt();
	if (root["verifyCertificate"].isBool())
		verifyCertificate = root["verifyCertificate"].asBool();
	if (root["auth"].isInt() && root["auth"].asInt() >= AUTH_ANONYMOUS && root["auth"].asInt() <= AUTH_WINDOWS)
		auth = root["auth"].asInt();
	if (root["bindDn"].isString())
		bindDn = root["bindDn"].asString();
	if (root["passwordDpapi"].isString())
		password = UnprotectPassword(root["passwordDpapi"].asString());
	if (root["signSeal"].isBool())
		signSeal = root["signSeal"].asBool();
	if (root["baseDn"].isString())
		baseDn = root["baseDn"].asString();
	if (root["filter"].isString())
		filter = root["filter"].asString();
	if (root["attrName"].isString())
		attrName = root["attrName"].asString();
	if (root["attrPhones"].isString())
		attrPhones = root["attrPhones"].asString();
	if (root["attrCompany"].isString())
		attrCompany = root["attrCompany"].asString();
	if (root["attrDepartment"].isString())
		attrDepartment = root["attrDepartment"].asString();
	if (root["maxResults"].isInt() && root["maxResults"].asInt() >= 1 && root["maxResults"].asInt() <= 1000)
		maxResults = static_cast<unsigned int>(root["maxResults"].asInt());
	if (root["timeoutSec"].isInt() && root["timeoutSec"].asInt() >= 1 && root["timeoutSec"].asInt() <= 120)
		timeoutSec = static_cast<unsigned int>(root["timeoutSec"].asInt());
	if (root["accountId"].isInt() && root["accountId"].asInt() >= -1)
		accountId = root["accountId"].asInt();
	if (root["resolveNames"].isBool())
		resolveNames = root["resolveNames"].asBool();
	if (root["cacheTtlHours"].isInt() && root["cacheTtlHours"].asInt() >= 1 && root["cacheTtlHours"].asInt() <= 24 * 365)
		cacheTtlHours = static_cast<unsigned int>(root["cacheTtlHours"].asInt());
	if (root["negativeCacheTtlMin"].isInt() && root["negativeCacheTtlMin"].asInt() >= 1 && root["negativeCacheTtlMin"].asInt() <= 60 * 24 * 30)
		negativeCacheTtlMin = static_cast<unsigned int>(root["negativeCacheTtlMin"].asInt());
	if (root["preload"].isBool())
		preload = root["preload"].asBool();
	if (root["preloadIntervalMin"].isInt() && root["preloadIntervalMin"].asInt() >= 5 && root["preloadIntervalMin"].asInt() <= 60 * 24 * 7)
		preloadIntervalMin = static_cast<unsigned int>(root["preloadIntervalMin"].asInt());
	if (root["preloadFilter"].isString())
		preloadFilter = root["preloadFilter"].asString();
	if (root["maxPreloadEntries"].isInt() && root["maxPreloadEntries"].asInt() >= 100)
		maxPreloadEntries = static_cast<unsigned int>(root["maxPreloadEntries"].asInt());
	return LOAD_OK;
}

int Config::Save(const std::string &path) const
{
	Json::Value root(Json::objectValue);
	root["servers"] = servers;
	root["port"] = port;
	root["security"] = security;
	root["verifyCertificate"] = verifyCertificate;
	root["auth"] = auth;
	root["bindDn"] = bindDn;
	root["passwordDpapi"] = ProtectPassword(password);
	root["signSeal"] = signSeal;
	root["baseDn"] = baseDn;
	root["filter"] = filter;
	root["attrName"] = attrName;
	root["attrPhones"] = attrPhones;
	root["attrCompany"] = attrCompany;
	root["attrDepartment"] = attrDepartment;
	root["maxResults"] = maxResults;
	root["timeoutSec"] = timeoutSec;
	root["accountId"] = accountId;
	root["resolveNames"] = resolveNames;
	root["cacheTtlHours"] = cacheTtlHours;
	root["negativeCacheTtlMin"] = negativeCacheTtlMin;
	root["preload"] = preload;
	root["preloadIntervalMin"] = preloadIntervalMin;
	root["preloadFilter"] = preloadFilter;
	root["maxPreloadEntries"] = maxPreloadEntries;

	Json::StyledWriter writer;
	std::string text = writer.write(root);
	std::string tmp = path + ".tmp";
	{
		std::ofstream ofs(tmp.c_str(), std::ios::binary | std::ios::trunc);
		if (!ofs)
			return -1;
		ofs << text;
		ofs.close();
		if (!ofs)
			return -1;
	}
	if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		DeleteFileA(tmp.c_str());
		return -1;
	}
	return 0;
}
