/* raygui (pkgs.raygui, header-only): its implementation, in a file of its
   own, built without the project's warning flags. A taller title bar
   than raygui's 24 pixels, for the menu's 20-pixel text. */
#define RAYGUI_IMPLEMENTATION
#define RAYGUI_WINDOWBOX_STATUSBAR_HEIGHT 32
#include <raylib.h>

#include <raygui.h>
