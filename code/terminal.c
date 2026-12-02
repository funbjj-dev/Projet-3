#include "ocsh.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static char **history;
static size_t history_count, history_capacity;

void remember(const char *line)
{
    if (line[strspn(line, " \t\r\n")] == '\0')
        return;
    if (history_count == history_capacity) {
        history_capacity = history_capacity ? history_capacity * 2 : 32;
        history = resize(history, history_capacity * sizeof(char *));
    }
    history[history_count++] = copy_range(line, strlen(line));
}

void free_history(void)
{
    for (size_t i = 0; i < history_count; ++i)
        free(history[i]);
    free(history);
}

void show_history(void)
{
    for (size_t i = 0; i < history_count; ++i)
        printf("%zu  %s\n", i + 1, history[i]);
}

typedef struct {
    char **items;
    size_t count, capacity;
} Matches;

static void match(Matches *matches, const char *name, const char *prefix)
{
    if (strncmp(name, prefix, strlen(prefix)) != 0)
        return;
    if (matches->count == matches->capacity) {
        matches->capacity = matches->capacity ? matches->capacity * 2 : 32;
        matches->items = resize(matches->items, matches->capacity * sizeof(char *));
    }
    matches->items[matches->count++] = copy_range(name, strlen(name));
}

static int compare(const void *left, const void *right)
{
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static void scan_directory(Matches *matches, const char *directory,
                           const char *stem, const char *prefix, bool executables)
{
    DIR *stream = opendir(directory);
    if (!stream)
        return;
    struct dirent *entry;
    while ((entry = readdir(stream))) {
        const char *name = entry->d_name;
        if (*name == '.' && *prefix != '.')
            continue;
        if (strncmp(name, prefix, strlen(prefix)) != 0)
            continue;
        size_t stem_length = strlen(stem), length = strlen(name);
        char *item = resize(NULL, stem_length + length + 2);
        memcpy(item, stem, stem_length);
        memcpy(item + stem_length, name, length + 1);
        int fd = dirfd(stream);
        bool directory_entry = entry->d_type == DT_DIR;
        if (entry->d_type == DT_UNKNOWN || entry->d_type == DT_LNK) {
            struct stat details;
            directory_entry = fstatat(fd, name, &details, 0) == 0 && S_ISDIR(details.st_mode);
        }
        if (!executables && directory_entry) {
            item[stem_length + length] = '/';
            item[stem_length + length + 1] = '\0';
        }
        if (!executables || (!directory_entry && faccessat(fd, name, X_OK, 0) == 0))
            match(matches, item, stem);
        free(item);
    }
    closedir(stream);
}

static void find_matches(Matches *matches, const char *prefix, bool command)
{
    const char *slash = strrchr(prefix, '/');
    if (slash || !command) {
        char *stem = slash ? copy_range(prefix, (size_t)(slash - prefix + 1))
                           : copy_range("", 0);
        scan_directory(matches, *stem ? stem : ".", stem, slash ? slash + 1 : prefix, false);
        free(stem);
        return;
    }
    for (size_t i = 0; builtin_names[i]; ++i)
        match(matches, builtin_names[i], prefix);
    for (size_t i = 0; alias_name(i); ++i)
        match(matches, alias_name(i), prefix);

    const char *path = getenv("PATH");
    while (path) {
        const char *colon = strchr(path, ':');
        char *directory = copy_range(path, colon ? (size_t)(colon - path) : strlen(path));
        scan_directory(matches, *directory ? directory : ".", "", prefix, true);
        free(directory);
        path = colon ? colon + 1 : NULL;
    }
}

static void redraw(const char *line)
{
    fprintf(stdout, "\r\033[Kocsh> %s", line);
    fflush(stdout);
}

static void append_byte(char **line, size_t *length, size_t *capacity, char value)
{
    if (*length + 1 >= *capacity) {
        *capacity *= 2;
        *line = resize(*line, *capacity);
    }
    (*line)[(*length)++] = value;
    (*line)[*length] = '\0';
}

static void complete(char **line, size_t *length, size_t *capacity)
{
    size_t start = *length, before;
    while (start && !strchr(" \t<>;&", (*line)[start - 1]))
        --start;
    before = start;
    while (before && isspace((unsigned char)(*line)[before - 1]))
        --before;
    bool command = before == 0 || strchr(";&", (*line)[before - 1]) ||
                   (before >= 2 && strncmp(*line + before - 2, "->", 2) == 0);
    const char *prefix = *line + start;
    if (strpbrk(prefix, "'\"\\"))
        return;

    Matches matches = {0};
    find_matches(&matches, prefix, command);
    if (!matches.count) {
        putchar('\a');
        fflush(stdout);
        return;
    }
    qsort(matches.items, matches.count, sizeof(char *), compare);
    size_t unique = 1;
    for (size_t i = 1; i < matches.count; ++i) {
        if (strcmp(matches.items[i], matches.items[unique - 1]) == 0)
            free(matches.items[i]);
        else
            matches.items[unique++] = matches.items[i];
    }

    size_t common = strlen(matches.items[0]);
    for (size_t i = 1; i < unique; ++i) {
        size_t j = 0;
        while (j < common && matches.items[0][j] == matches.items[i][j])
            ++j;
        common = j;
    }
    size_t typed = *length - start;
    for (size_t i = typed; i < common; ++i) {
        char byte = matches.items[0][i];
        if (strchr(" \t\n'\"\\$&;<>-`#", byte))
            append_byte(line, length, capacity, '\\');
        append_byte(line, length, capacity, byte);
    }
    if (unique == 1 && common && matches.items[0][common - 1] != '/')
        append_byte(line, length, capacity, ' ');
    if (unique > 1 && common == typed) {
        putchar('\n');
        for (size_t i = 0; i < unique; ++i)
            printf("%s%s", matches.items[i], i + 1 == unique ? "\n" : "  ");
    }
    for (size_t i = 0; i < unique; ++i)
        free(matches.items[i]);
    free(matches.items);
    redraw(*line);
}

static char *read_fallback(void)
{
    char *line = NULL;
    size_t capacity = 0;
    fputs("ocsh> ", stdout);
    fflush(stdout);
    if (getline(&line, &capacity, stdin) < 0) {
        clearerr(stdin);
        free(line);
        return NULL;
    }
    line[strcspn(line, "\n")] = '\0';
    return line;
}

/* ISIG reste actif : Ctrl+C continue à être transmis par le terminal. */
char *read_interactive(void)
{
    struct termios original;
    if (tcgetattr(STDIN_FILENO, &original) < 0)
        return read_fallback();
    struct termios editing = original;
    editing.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    editing.c_cc[VMIN] = 1;
    editing.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &editing) < 0)
        return read_fallback();

    size_t capacity = 128, length = 0, position = history_count;
    char *line = resize(NULL, capacity);
    char *draft = NULL;
    line[0] = '\0';
    int escape = 0;
    redraw(line);
    while (!interrupted) {
        char byte;
        ssize_t received = read(STDIN_FILENO, &byte, 1);
        if (received <= 0) {
            if (received < 0 && errno == EINTR)
                continue;
            free(line);
            line = NULL;
            break;
        }
        if (escape == 1) {
            escape = byte == '[' ? 2 : 0;
            continue;
        }
        if (escape == 2) {
            escape = 0;
            if (byte == 'A' && position) {
                if (position == history_count) {
                    free(draft);
                    draft = copy_range(line, length);
                }
                --position;
            } else if (byte == 'B' && position < history_count) {
                ++position;
            } else {
                continue;
            }
            const char *saved = position < history_count ? history[position] : draft;
            length = strlen(saved);
            if (length + 1 > capacity) {
                capacity = length + 1;
                line = resize(line, capacity);
            }
            memcpy(line, saved, length + 1);
            redraw(line);
        } else if (byte == '\033') {
            escape = 1;
        } else if (byte == '\n' || byte == '\r') {
            break;
        } else if (byte == 4 && !length) {
            free(line);
            line = NULL;
            break;
        } else if (byte == 127 || byte == '\b') {
            if (length) {
                do {
                    --length;
                } while (length && ((unsigned char)line[length] & 0xc0) == 0x80);
                line[length] = '\0';
                redraw(line);
            }
        } else if (byte == '\t') {
            complete(&line, &length, &capacity);
        } else if ((unsigned char)byte >= 32) {
            append_byte(&line, &length, &capacity, byte);
            redraw(line);
        }
    }
    while (tcsetattr(STDIN_FILENO, TCSANOW, &original) < 0 && errno == EINTR)
        ;
    free(draft);
    putchar('\n');
    fflush(stdout);
    return line;
}
