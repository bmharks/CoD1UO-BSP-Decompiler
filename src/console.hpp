#ifndef CONSOLE_H
#define CONSOLE_H

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // windows.h: no min / max macros (std::min, std::max)
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef near // windows.h defines near and far (16-bit pointers) as empty: names of variables here
#undef far

struct Console
{
    HANDLE handle;
    COORD position;
};
#endif

#include <cstring>

void initialise_console(const char *title);

void retrieve_cursor_position();
void restore_cursor_position();

void pause_console();

#endif // CONSOLE_H
