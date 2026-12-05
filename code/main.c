#include "ocsh.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int run_file(Shell *shell, const char *path, bool optional)
{
    FILE *file = fopen(path, "re");
    if (!file) {
        if (optional && errno == ENOENT)
            return 0;
        perror(path);
        return 1;
    }

    char *source = NULL;
    size_t capacity = 0;
    int status = 0;
    /* Un octet NUL est invalide dans un fichier de commandes. */
    ssize_t length = getdelim(&source, &capacity, '\0', file);
    if (ferror(file)) {
        perror(path);
        status = 1;
    } else if (length > 0 && source[length - 1] == '\0') {
        fprintf(stderr, "ocsh: octet NUL dans %s\n", path);
        status = 2;
    } else if (length > 0) {
        status = run_text(shell, source);
    }
    free(source);
    fclose(file);
    return status;
}

static void run_rc(Shell *shell)
{
    const char *home = getenv("HOME");
    if (!home || !*home)
        return;
    const char suffix[] = "/.ocshrc";
    size_t length = strlen(home);
    char *path = resize(NULL, length + sizeof(suffix));
    memcpy(path, home, length);
    memcpy(path + length, suffix, sizeof(suffix));
    shell->status = run_file(shell, path, true);
    free(path);
}

static void run_session(Shell *shell, bool interactive)
{
    char *line = NULL;
    size_t capacity = 0;
    if (interactive)
        run_rc(shell);
    else
        /* Une commande peut elle-même lire stdin. */
        setvbuf(stdin, NULL, _IONBF, 0);

    while (!shell->exiting) {
        if (!interactive) {
            if (getline(&line, &capacity, stdin) < 0)
                break;
            run_text(shell, line);
            continue;
        }
        interrupted = 0;
        line = read_interactive();
        if (interrupted)
            shell->status = 130;
        else if (line) {
            remember(line);
            run_text(shell, line);
        } else {
            break;
        }
        free(line);
        line = NULL;
    }
    if (!interactive && ferror(stdin)) {
        perror("ocsh: stdin");
        shell->status = 1;
    }
    free(line);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        puts("usage: ocsh [script.ocsh]\n       ocsh -c 'commande'");
        return 0;
    }
    bool command = argc == 3 && strcmp(argv[1], "-c") == 0;
    if (argc > 2 && !command) {
        fputs("usage: ocsh [script.ocsh] ou ocsh -c 'commande'\n", stderr);
        return 2;
    }
    bool interactive = argc == 1 && isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    install_signals(interactive);
    Shell shell = {0};
    if (command)
        shell.status = run_text(&shell, argv[2]);
    else if (argc == 2)
        shell.status = run_file(&shell, argv[1], false);
    else
        run_session(&shell, interactive);
    free_history();
    free_variables(&shell);
    return shell.status;
}
