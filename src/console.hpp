#ifndef CONSOLE_H
#define CONSOLE_H

#ifdef _WIN32
#include <windows.h>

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
