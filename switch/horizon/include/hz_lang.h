#pragma once
/* The menus' language (hz_lang.c): Portuguese, English, Russian, Simplified Chinese, French, Spanish. It is the console's; a line
 * HZ_LANG=pt|en|ru|zh|fr|es in env.txt, or "Idioma do menu" in the start menu, sets another one (auto = the console's again).
 * What the player reads is written in Portuguese in the code and goes through hz_t(). All text is UTF-8. */
#include <stddef.h>
enum { HZ_PT, HZ_EN, HZ_RU, HZ_ZH, HZ_FR, HZ_ES, HZ_LANGS };
int  hz_lang(void);
void hz_lang_set(const char *name);        /* as HZ_LANG; what it does not know is auto */
void hz_lang_latin(void);                  /* the panels in the game can only draw Latin letters: Russian and Chinese go to English */
const char *hz_t(const char *pt);          /* the text in the player's language; without one it stays Portuguese, and the log says so */
const char *hz_t_in(int lang, const char *pt);

/* The panels in the game (hz_menu.h) are cells of one byte. Portuguese, English, French and Spanish are Latin-1 (and 0x9C, the oe);
 * Russian has its letters from 0x80; a Chinese character takes two cells, 0x80..0xBF and 0xC0..0xFF, six bits of its number
 * in each. What a language has no letter for is drawn without its accent, or left blank. Never cuts a character in half. */
void hz_cells(char *out, size_t size, const char *utf8);
