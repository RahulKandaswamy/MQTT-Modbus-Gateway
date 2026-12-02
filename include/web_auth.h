#ifndef WEB_AUTH_H
#define WEB_AUTH_H

/**
 * @file web_auth.h
 * @brief Choice of the portal login handed to the HTTP basic-auth middleware
 *        (ISS-030, defence in depth).
 *
 * PsychicHttp's AuthenticationMiddleware skips authentication when the
 * username or the password is "", which would open the whole portal
 * (including GET /api/config with the Wi-Fi/MQTT passwords). The config
 * parser already never produces empty credentials; this check makes sure the
 * web server never sets them up either, whatever it is handed.
 *
 * web_server_init is a recovery boot step (ADR 0007), so empty credentials do
 * not fail it: the built-in recovery login is used instead, so the portal
 * stays reachable and protected.
 *
 * Host-testable: no Arduino / PsychicHttp dependencies.
 */

#include <stdbool.h>

/* Built-in recovery login. Must match the config module's defaults
 * (kDefaultPortalUsername / kDefaultPortalPassword in src/config_parse.cpp)
 * and the recovery login documented in README.md. */
#define WEB_AUTH_RECOVERY_USERNAME "admin"
#define WEB_AUTH_RECOVERY_PASSWORD "admin"

/* Selects the login for the portal.
 * - user and pass both non-empty (whitespace-only counts as non-empty: the
 *   library only skips authentication on ""): *outUser = user,
 *   *outPass = pass (the same pointers, unchanged); returns false.
 * - user or pass NULL or "": *outUser = WEB_AUTH_RECOVERY_USERNAME and
 *   *outPass = WEB_AUTH_RECOVERY_PASSWORD (both, never a mixed pair; string
 *   literals, valid for the program lifetime); returns true.
 * outUser / outPass may be NULL (not written); the return value is the same. */
bool web_auth_select(const char* user, const char* pass, const char** outUser,
                     const char** outPass);

#endif
