/** \file
	\brief Access to tSIP host functions (plugin interface v2), implemented in main.cpp
*/
#ifndef HostH
#define HostH

#include <json/json.h>
#include <string>

/** \brief Log to tSIP log (printf-like), adds "LDAP: " prefix and newline - from any thread */
void HostLog(const char *fmt, ...);

/** \brief Call host Invoke() - from any thread
	\param result parsed JSON result (object), valid if TSIP_OK returned
	\return TSIP_OK or TSIP_ERR_* code
*/
int HostInvoke(const char *method, const Json::Value &params, Json::Value &result);

#endif
