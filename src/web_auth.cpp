#include "web_auth.h"

#include <stddef.h>

bool web_auth_select(const char* user, const char* pass, const char** outUser,
                     const char** outPass) {
  /* Only "" disables PsychicHttp's authentication; whitespace does not. */
  bool usable = user != NULL && pass != NULL && user[0] != '\0' && pass[0] != '\0';
  if (outUser != NULL) *outUser = usable ? user : WEB_AUTH_RECOVERY_USERNAME;
  if (outPass != NULL) *outPass = usable ? pass : WEB_AUTH_RECOVERY_PASSWORD;
  return !usable;
}
