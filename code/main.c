#include "ocsh.h"

#include <errno.h>
#include <fcntl.h>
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

static int read_stream(Shell *shell)
{
    char *line = NULL;
    size_t capacity = 0;
    /* Une commande peut lire sur stdin, donc le shell évite la lecture anticipée. */
    setvbuf(stdin, NULL, _IONBF, 0);
    while (!shell->exiting && getline(&line, &capacity, stdin) >= 0)
        run_text(shell, line);
    if (ferror(stdin)) {
        perror("ocsh: stdin");
        shell->status = 1;
    }
    free(line);
    return shell->status;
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
    if (!interactive) {
        int status;
        if (command)
            status = run_text(&shell, argv[2]);
        else if (argc == 2)
            status = run_file(&shell, argv[1], false);
        else
            status = read_stream(&shell);
        free_variables(&shell);
        return status;
    }

    run_rc(&shell);
    while (!shell.exiting) {
        interrupted = 0;
        char *line = read_interactive();
        if (interrupted) {
            free(line);
            shell.status = 130;
            continue;
        }
        if (!line)
            break;
        remember(line);
        run_text(&shell, line);
        free(line);
    }
    free_history();
    free_variables(&shell);
    return shell.status;
}
