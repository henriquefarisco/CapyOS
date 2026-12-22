#ifndef GUI_LOGIN_SCREEN_H
#define GUI_LOGIN_SCREEN_H

#include "auth/session.h"
#include "core/system_init.h"

int gui_login_screen_available(const struct system_settings *settings);
int gui_login_screen_run(struct session_context *session,
                         const struct system_settings *settings,
                         const char *language);

#endif /* GUI_LOGIN_SCREEN_H */
