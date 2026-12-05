#include "console.hpp"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32

Console console;

void initialise_console(const char *title)
{
    console.handle = GetStdHandle(STD_OUTPUT_HANDLE);

    system("cls");
    SetConsoleTitle(title);

    printf("%s\n", title);
    for (unsigned int i = 0; i < strlen(title); i++)
    {
        printf("-");
    }
    printf("\n\n");
}

void retrieve_cursor_position()
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    GetConsoleScreenBufferInfo(console.handle, &info);

    console.position = info.dwCursorPosition;
}

void restore_cursor_position()
{
    SetConsoleCursorPosition(console.handle, console.position);
}

void pause_console()
{
    system("pause");
}

#else // POSIX: use ANSI save/restore cursor escape codes when attached to a terminal

#include <unistd.h>

static bool console_is_tty = false;

void initialise_console(const char *title)
{
    console_is_tty = isatty(fileno(stdout));

    printf("%s\n", title);
    for (unsigned int i = 0; i < strlen(title); i++)
    {
        printf("-");
    }
    printf("\n\n");
}

void retrieve_cursor_position()
{
    if (console_is_tty)
    {
        printf("\0337");
    }
}

void restore_cursor_position()
{
    if (console_is_tty)
    {
        printf("\0338\033[K");
    }
}

void pause_console()
{
    if (isatty(fileno(stdin)))
    {
        printf("Press Enter to continue . . .");
        fflush(stdout);
        getchar();
    }
}

#endif
