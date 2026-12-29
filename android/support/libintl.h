#pragma once
/* The engine shows no translated text: hand every message back unchanged. */
#ifdef __cplusplus
extern "C" {
#endif
char *gettext(const char *); char *dgettext(const char *, const char *); char *dcgettext(const char *, const char *, int);
char *ngettext(const char *, const char *, unsigned long); char *dngettext(const char *, const char *, const char *, unsigned long);
char *textdomain(const char *); char *bindtextdomain(const char *, const char *); char *bind_textdomain_codeset(const char *, const char *);
#ifdef __cplusplus
}
#endif
