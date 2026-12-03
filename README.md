# tSIP LDAP plugin

LDAP plugin adds new page to tSIP main window (next to Contacts and working in a similar way to Contacts) and allows to resolve caller/calee name.

Requires tSIP 0.4.02+.

Name resolving priority: tSIP phonebook (100) > LDAP (10) > SIP display name (0).

Names are cached in LDAP_cache.json (found: 24 h, not found: 1 h), so repeated calls do not wait for the server and names are shown also when the server is down.

## Local copy

Optionally the whole directory is downloaded (every 60 min by default) and kept in LDAP_directory.json. Page then lists all entries and filters them locally. Useful for directories up to hundreds or thousands of entries. If the server does not allow to download everything, plugin falls back to normal search.

## Settings

Server, port, security (none / StartTLS / LDAPS), authentication (anonymous / bind DN and password / Windows user), base DN, search filter (`{q}` = search text), attributes.

Presets for Active Directory, OpenLDAP and public test servers (ldap.forumsys.com, db.debian.org). "Test connection" button checks the settings.

Password is stored encrypted (DPAPI). Settings: LDAP.cfg in tSIP profile directory.

## Public test servers

Plugin was tested with these servers (available as presets; public servers may be down at times):

- `ldap.forumsys.com` (Forum Systems online LDAP test server): port 389, no TLS, bind DN `cn=read-only-admin,dc=example,dc=com`, password `password`, base DN `dc=example,dc=com`. 15 users (einstein, newton, tesla...), some with phone numbers, e.g. Albert Einstein 314-159-2653 - good for testing caller names.
- `db.debian.org` (Debian developers): port 389, anonymous, base DN `dc=debian,dc=org`. About 2300 entries, no phone numbers - good for testing search limits and local copy of larger directory.

## Notes

Single DLL, no dependencies besides system DLLs. Works on Windows 7 (for servers requiring TLS 1.2 it has to be enabled in the registry) or newer, also with Wine.

## Build

`build.bat` or `mingw32-make` (MinGW 32-bit). tSIP sources are expected in `../tSIP`.
