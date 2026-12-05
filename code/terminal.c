#include "ocsh.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <readline/history.h>
#include <readline/readline.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void remember(const char *line)
{
    if (line[strspn(line, " \t\r\n")])
        add_history(line);
}

void free_history(void)
{
    clear_history();
}

void show_history(void)
{
    HIST_ENTRY **entries = history_list();
    for (int i = 0; i < history_length; ++i)
        printf("%d  %s\n", i + 1, entries[i]->line);
}

/* Readline appelle le générateur jusqu'à épuisement des noms. */
static char *command_match(const char *prefix, int state)
{
    static size_t builtin_index, alias_index;
    static char *path, *next;
    static DIR *directory;
    if (!state) {
        builtin_index = alias_index = 0;
        const char *environment = getenv("PATH");
        path = next = environment ? copy_range(environment, strlen(environment)) : NULL;
    }
    size_t length = strlen(prefix);
    const char *name;
    while ((name = builtin_names[builtin_index])) {
        ++builtin_index;
        if (strncmp(name, prefix, length) == 0)
            return copy_range(name, strlen(name));
    }
    while ((name = alias_name(alias_index))) {
        ++alias_index;
        if (strncmp(name, prefix, length) == 0)
            return copy_range(name, strlen(name));
    }
    while (directory || next) {
        if (!directory) {
            const char *part = strsep(&next, ":");
            directory = opendir(*part ? part : ".");
            continue;
        }
        struct dirent *entry = readdir(directory);
        if (!entry) {
            closedir(directory);
            directory = NULL;
            continue;
        }
        name = entry->d_name;
        if ((*name == '.' && *prefix != '.') || strncmp(name, prefix, length) != 0)
            continue;
        struct stat details;
        int fd = dirfd(directory);
        if (fstatat(fd, name, &details, 0) == 0 && !S_ISDIR(details.st_mode) &&
            faccessat(fd, name, X_OK, 0) == 0)
            return copy_range(name, strlen(name));
    }
    free(path);
    path = NULL;
    return NULL;
}

static const char filename_special[] = " \t\n'\"\\$&;<>-#\x60";

static char *quote_filename(char *name, int type, char *quote)
{
    (void)type;
    (void)quote;
    Buffer escaped = {0};
    for (const char *p = name; *p; ++p) {
        if (strchr(filename_special, *p))
            append_text(&escaped, "\\", 1);
        append_text(&escaped, p, 1);
    }
    return escaped.text ? escaped.text : copy_range("", 0);
}

static char **complete(const char *prefix, int start, int end)
{
    (void)end;
    while (start > 0 && isspace((unsigned char)rl_line_buffer[start - 1]))
        --start;
    bool command = !start || strchr(";&", rl_line_buffer[start - 1]) ||
                   (start >= 2 && strncmp(rl_line_buffer + start - 2, "->", 2) == 0);
    if (!command || strchr(prefix, '/'))
        return NULL;
    rl_attempted_completion_over = 1;
    return rl_completion_matches(prefix, command_match);
}

static int cancel_line(void)
{
    if (interrupted) {
        rl_replace_line("", 0);
        rl_crlf();
        rl_done = 1;
    }
    return 0;
}

char *read_interactive(void)
{
    rl_readline_name = "ocsh";
    rl_attempted_completion_function = complete;
    rl_completer_word_break_characters = " \t\n<>;&";
    rl_completer_quote_characters = "'\"";
    rl_filename_quote_characters = filename_special;
    rl_filename_quoting_function = quote_filename;
    rl_event_hook = cancel_line;
    rl_catch_signals = 0;
    return readline("ocsh> ");
}
