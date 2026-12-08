/* JetBrains Mono (SIL Open Font License 1.1, see assets/OFL.txt), the font
 * bundled with the original wallpaper. */
#include <stddef.h>

const unsigned char font_regular[] = {
#embed "../assets/jetbrains-mono-latin-400-normal.woff2"
};
const unsigned char font_bold[] = {
#embed "../assets/jetbrains-mono-latin-700-normal.woff2"
};
const size_t font_regular_size = sizeof(font_regular);
const size_t font_bold_size = sizeof(font_bold);
