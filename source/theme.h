#ifndef GCREMOTE_THEME_H
#define GCREMOTE_THEME_H

/* The slate, mint and off-white from package/hero.png. */
#define THEME_SLATE 19, 22, 27
#define THEME_MINT 111, 208, 140
#define THEME_TEXT 242, 242, 236
#define THEME_TITLE 23, 61, 38
#define THEME_BAR 34, 86, 63

#define THEME_FG(rgb) THEME_FG_(rgb)
#define THEME_FG_(r, g, b) "\x1b[38;2;" #r ";" #g ";" #b "m"
#define THEME_BG(rgb) THEME_BG_(rgb)
#define THEME_BG_(r, g, b) "\x1b[48;2;" #r ";" #g ";" #b "m"
#define THEME_RESET "\x1b[0m"

#endif
