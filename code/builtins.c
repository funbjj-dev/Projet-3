#include "ocsh.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *const builtin_names[] = {
    "go", "quit", "path", "say", "info", "past", "osinfo", "export", NULL
};

static const struct {
    const char *name, *target;
} aliases[] = {
    {"list", "ls"}, {"show", "cat"}, {"copy", "cp"}, {"move", "mv"},
    {"del", "rm"}, {"newdir", "mkdir"}, {"newfile", "touch"}, {NULL, NULL}
};

const char *alias_target(const char *name)
{
    for (size_t i = 0; aliases[i].name; ++i)
        if (strcmp(name, aliases[i].name) == 0)
            return aliases[i].target;
    return NULL;
}

const char *alias_name(size_t index)
{
    return aliases[index].name;
}

bool is_builtin(const char *name)
{
    for (size_t i = 0; builtin_names[i]; ++i)
        if (strcmp(name, builtin_names[i]) == 0)
            return true;
    return false;
}

static int change_directory(size_t argc, char **argv)
{
    if (argc > 2) {
        fputs("usage: go [répertoire]\n", stderr);
        return 2;
    }
    bool previous = argc == 2 && strcmp(argv[1], "-") == 0;
    const char *target = argc == 1 ? getenv("HOME") :
                         previous ? getenv("OLDPWD") : argv[1];
    if (!target) {
        fputs("go: répertoire non défini\n", stderr);
        return 1;
    }
    char *old = getcwd(NULL, 0);
    if (chdir(target) < 0) {
        perror(target);
        free(old);
        return 1;
    }
    if (old) {
        setenv("OLDPWD", old, 1);
        free(old);
    }
    char *now = getcwd(NULL, 0);
    if (now) {
        setenv("PWD", now, 1);
        if (previous)
            puts(now);
        free(now);
    }
    return 0;
}

static int quit_shell(Shell *shell, size_t argc, char **argv)
{
    long code = shell->status;
    if (argc > 2) {
        fputs("usage: quit [code]\n", stderr);
        return 2;
    }
    if (argc == 2) {
        char *end;
        errno = 0;
        code = strtol(argv[1], &end, 10);
        if (errno || end == argv[1] || *end) {
            fputs("quit: code numérique attendu\n", stderr);
            return 2;
        }
    }
    shell->exiting = true;
    return (unsigned char)code;
}

struct Variable {
    char *name;
    char *value;
    Variable *next;
};

const char *get_variable(const Shell *shell, const char *name)
{
    for (const Variable *item = shell->variables; item; item = item->next)
        if (strcmp(item->name, name) == 0)
            return item->value;
    return getenv(name);
}

static void remove_variable(Variable **slot)
{
    Variable *item = *slot;
    *slot = item->next;
    free(item->name);
    free(item->value);
    free(item);
}

void free_variables(Shell *shell)
{
    while (shell->variables)
        remove_variable(&shell->variables);
}

int set_variable(Shell *shell, const char *name, const char *value, bool exported)
{
    Variable **slot = &shell->variables;
    while (*slot && strcmp((*slot)->name, name) != 0)
        slot = &(*slot)->next;
    if (exported || getenv(name)) {
        if (setenv(name, value, 1) < 0) {
            perror("ocsh: setenv");
            return -1;
        }
        if (*slot)
            remove_variable(slot);
        return 0;
    }

    char *copy = copy_range(value, strlen(value));
    if (!*slot) {
        *slot = resize(NULL, sizeof(Variable));
        **slot = (Variable){.name = copy_range(name, strlen(name))};
    }
    free((*slot)->value);
    (*slot)->value = copy;
    return 0;
}

static int update_variable(Shell *shell, char *word, bool exported)
{
    char *equals = strchr(word, '=');
    if (equals)
        *equals = '\0';
    int status;
    if (!variable_name(word)) {
        fprintf(stderr, "export: nom invalide: %s\n", word);
        status = 2;
    } else {
        const char *value = equals ? equals + 1 : get_variable(shell, word);
        status = set_variable(shell, word, value ? value : "", exported) < 0;
    }
    if (equals)
        *equals = '=';
    return status;
}

int assign_variable(Shell *shell, char *assignment)
{
    return update_variable(shell, assignment, false);
}

static int export_variables(Shell *shell, char **argv)
{
    if (!*argv) {
        extern char **environ;
        for (char **item = environ; *item; ++item)
            puts(*item);
    }
    int status = 0;
    for (; *argv; ++argv) {
        int result = update_variable(shell, *argv, true);
        if (result)
            status = result;
    }
    return status;
}

int builtin(Shell *shell, size_t argc, char **argv)
{
    const char *name = argv[0];
    if (strcmp(name, "go") == 0)
        return change_directory(argc, argv);
    if (strcmp(name, "quit") == 0)
        return quit_shell(shell, argc, argv);
    if (strcmp(name, "export") == 0)
        return export_variables(shell, argv + 1);
    if (strcmp(name, "path") == 0) {
        char *directory = getcwd(NULL, 0);
        if (!directory) {
            perror("path");
            return 1;
        }
        puts(directory);
        free(directory);
    } else if (strcmp(name, "say") == 0) {
        bool newline = argc < 2 || strcmp(argv[1], "-n") != 0;
        size_t start = newline ? 1 : 2;
        for (size_t i = start; i < argc; ++i) {
            if (i > start)
                putchar(' ');
            fputs(argv[i], stdout);
        }
        if (newline)
            putchar('\n');
    } else if (strcmp(name, "past") == 0) {
        show_history();
    } else if (strcmp(name, "osinfo") == 0) {
        puts("Systèmes d’Exploitation –- UIR/ESIN");
    } else if (strcmp(name, "info") == 0) {
        puts("ocsh — Mini-shell Linux en C\n"
             "Commandes : go, quit, path, say, info, past, osinfo, export\n"
             "Alias : list, show, copy, move, del, newdir, newfile\n"
             "Opérateurs : ->  <  >  >>  &  ;\n"
             "Variables : $VAR, ${VAR}, $?, $!\n"
             "Substitution : $(commande) ou `commande`\n"
             "Scripts : if …; then …; else …; fi, for …; do …; done, while …; do …; done");
    } else {
        return -1;
    }
    return ferror(stdout) ? 1 : 0;
}
