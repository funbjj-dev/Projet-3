#include "ocsh.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

volatile sig_atomic_t interrupted;

static void reap_background(int signal_number)
{
    (void)signal_number;
    int saved_errno = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;
    errno = saved_errno;
}

static void on_interrupt(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static void set_handler(int number, void (*handler)(int), int flags)
{
    struct sigaction action = {.sa_handler = handler, .sa_flags = flags};
    sigemptyset(&action.sa_mask);
    if (sigaction(number, &action, NULL) < 0) {
        perror("ocsh: sigaction");
        exit(1);
    }
}

void install_signals(bool interactive)
{
    set_handler(SIGCHLD, reap_background, SA_RESTART | SA_NOCLDSTOP);
    if (interactive)
        set_handler(SIGINT, on_interrupt, 0);
}

/* Le gestionnaire SIGCHLD ne doit pas récupérer les processus attendus ici. */
static sigset_t block_children(void)
{
    sigset_t children, previous;
    sigemptyset(&children);
    sigaddset(&children, SIGCHLD);
    sigprocmask(SIG_BLOCK, &children, &previous);
    return previous;
}

static int wait_for(pid_t pid)
{
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            perror("ocsh: waitpid");
            return 1;
        }
    }
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return WEXITSTATUS(status);
}

static int redirect_to(const char *path, int target, int flags)
{
    int fd = open(path, flags, 0666);
    if (fd < 0) {
        perror(path);
        return -1;
    }
    if (fd != target) {
        int result = dup2(fd, target);
        close(fd);
        if (result < 0) {
            perror("ocsh: dup2");
            return -1;
        }
    }
    return 0;
}

static int apply_redirections(Shell *shell, const Command *command)
{
    for (size_t i = 0; i < command->redirection_count; ++i) {
        const Token *op = command->redirections[i];
        char *path = expand(shell, op[1].raw);
        if (!path)
            return -1;
        bool input = op->kind == INPUT;
        int flags = input ? O_RDONLY : O_WRONLY | O_CREAT |
                    (op->kind == APPEND ? O_APPEND : O_TRUNC);
        int result = redirect_to(path, input ? STDIN_FILENO : STDOUT_FILENO, flags);
        free(path);
        if (result < 0)
            return -1;
    }
    return 0;
}

static bool prepare(Shell *shell, const Tokens *tokens, size_t first,
                    size_t end, Command *command)
{
    command->argv = resize(NULL, (end - first + 1) * sizeof(char *));
    command->redirections = resize(NULL, (end - first) * sizeof(Token *));
    for (size_t i = first; i < end; ++i) {
        const Token *token = &tokens->items[i];
        if (token->kind == WORD) {
            char *word = expand(shell, token->raw);
            if (!word)
                return false;
            if (!command->argc)
                command->assignment = assignment_word(token->raw);
            command->argv[command->argc++] = word;
        } else {
            command->redirections[command->redirection_count++] = token;
            ++i;
        }
    }
    command->argv[command->argc] = NULL;
    command->assignment = command->assignment && command->argc == 1;
    return true;
}

static int internal_command(Shell *shell, const Command *command)
{
    if (command->assignment)
        return assign_variable(shell, command->argv[0]);
    return builtin(shell, command->argc, command->argv);
}

/* Les builtins au premier plan s'exécutent dans le shell lui-même. */
static int in_parent(Shell *shell, const Command *command)
{
    if (!command->redirection_count)
        return internal_command(shell, command);

    fflush(NULL);
    int saved_input = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
    int saved_output = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    int result = 1;
    if (saved_input < 0 || saved_output < 0) {
        perror("ocsh: sauvegarde des descripteurs");
    } else {
        if (apply_redirections(shell, command) == 0)
            result = internal_command(shell, command);
        if (fflush(stdout) == EOF && result == 0)
            result = 1;
        if (dup2(saved_input, STDIN_FILENO) < 0 ||
            dup2(saved_output, STDOUT_FILENO) < 0) {
            perror("ocsh: restauration des descripteurs");
            shell->exiting = true;
            result = 1;
        }
        clearerr(stdout);
    }
    if (saved_input >= 0)
        close(saved_input);
    if (saved_output >= 0)
        close(saved_output);
    return result;
}

static void child_command(Shell *shell, Command *command, int input,
                          int output[2], bool background, pid_t group,
                          const sigset_t *previous)
{
    if (background && setpgid(0, group) < 0) {
        perror("ocsh: setpgid");
        _exit(1);
    }
    set_handler(SIGINT, SIG_DFL, 0);
    set_handler(SIGQUIT, SIG_DFL, 0);
    set_handler(SIGTSTP, SIG_IGN, 0);
    sigprocmask(SIG_SETMASK, previous, NULL);

    if ((input >= 0 && dup2(input, STDIN_FILENO) < 0) ||
        (output[1] >= 0 && dup2(output[1], STDOUT_FILENO) < 0)) {
        perror("ocsh: pipe");
        _exit(1);
    }
    if (input >= 0)
        close(input);
    else if (background && redirect_to("/dev/null", STDIN_FILENO, O_RDONLY) < 0)
        _exit(1);
    if (output[0] >= 0) {
        close(output[0]);
        close(output[1]);
    }
    if (apply_redirections(shell, command) < 0)
        _exit(1);
    int status = internal_command(shell, command);
    if (status >= 0) {
        if (fflush(stdout) == EOF && status == 0)
            status = 1;
        _exit(status);
    }

    const char *program = alias_target(command->argv[0]);
    if (program)
        command->argv[0] = (char *)program;
    execvp(command->argv[0], command->argv);
    int error = errno;
    perror(command->argv[0]);
    _exit(error == ENOENT ? 127 : 126);
}

static int launch(Shell *shell, Command *commands, size_t count, bool background)
{
    pid_t *children = resize(NULL, count * sizeof(pid_t));
    sigset_t previous = block_children();
    size_t started = 0;
    int input = -1;
    pid_t group = 0;
    fflush(NULL);

    /* Le parent ne conserve que l'extrémité lue par la prochaine commande. */
    for (size_t i = 0; i < count; ++i) {
        int output[2] = {-1, -1};
        if (i + 1 < count && pipe(output) < 0) {
            perror("ocsh: pipe");
            break;
        }
        pid_t pid = fork();
        if (pid == 0)
            child_command(shell, &commands[i], input, output, background, group, &previous);
        if (input >= 0)
            close(input);
        if (output[1] >= 0)
            close(output[1]);
        input = output[0];

        if (pid < 0) {
            perror("ocsh: fork");
            break;
        }
        children[started++] = pid;
        if (background) {
            if (!group)
                group = pid;
            /* Les deux côtés appellent setpgid pour couvrir l'ordre du fork. */
            if (setpgid(pid, group) < 0 && errno != EACCES && errno != ESRCH)
                perror("ocsh: setpgid");
        }
    }
    if (input >= 0)
        close(input);

    int status = 0;
    if (started != count) {
        for (size_t i = 0; i < started; ++i)
            kill(children[i], SIGKILL);
    }
    if (started != count || !background) {
        /* Attend tout enfant terminé : un job en arrière-plan ne reste pas
           zombie pendant une longue commande au premier plan. */
        size_t remaining = started;
        while (remaining) {
            int result;
            pid_t pid = waitpid(-1, &result, 0);
            if (pid < 0) {
                if (errno == EINTR)
                    continue;
                perror("ocsh: waitpid");
                status = 1;
                break;
            }
            for (size_t i = 0; i < started; ++i) {
                if (children[i] != pid)
                    continue;
                --remaining;
                if (i + 1 == started)
                    status = WIFSIGNALED(result) ? 128 + WTERMSIG(result) :
                             WEXITSTATUS(result);
                break;
            }
        }
        if (started != count)
            status = 1;
    } else {
        shell->last_background = children[count - 1];
    }
    sigprocmask(SIG_SETMASK, &previous, NULL);
    free(children);
    return status;
}

int execute(Shell *shell, const Tokens *tokens, size_t first, size_t end)
{
    bool background = tokens->items[end - 1].kind == BACKGROUND;
    if (background)
        --end;
    size_t count = 1;
    for (size_t i = first; i < end; ++i)
        if (tokens->items[i].kind == PIPE)
            ++count;

    Command *commands = resize(NULL, count * sizeof(Command));
    size_t prepared = 0;
    int status = 1;
    for (size_t i = first; i <= end; ++i) {
        if (i < end && tokens->items[i].kind != PIPE)
            continue;
        Command *command = &commands[prepared++];
        *command = (Command){0};
        if (!prepare(shell, tokens, first, i, command))
            goto cleanup;
        first = i + 1;
    }
    if (count == 1 && !background &&
        (commands[0].assignment || is_builtin(commands[0].argv[0])))
        status = in_parent(shell, &commands[0]);
    else
        status = -1;
    if (status < 0)
        status = launch(shell, commands, count, background);

cleanup:
    for (size_t i = 0; i < prepared; ++i) {
        for (size_t j = 0; j < commands[i].argc; ++j)
            free(commands[i].argv[j]);
        free(commands[i].argv);
        free(commands[i].redirections);
    }
    free(commands);
    return status;
}

/* Drainage du pipe avant waitpid, même si la sortie dépasse sa capacité. */
char *capture(Shell *shell, const char *text)
{
    if (shell->substitution_depth >= 64) {
        fputs("ocsh: substitutions trop imbriquées\n", stderr);
        return NULL;
    }
    int descriptors[2];
    if (pipe(descriptors) < 0) {
        perror("ocsh: pipe");
        return NULL;
    }
    sigset_t previous = block_children();
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        close(descriptors[0]);
        if (dup2(descriptors[1], STDOUT_FILENO) < 0) {
            perror("ocsh: dup2");
            _exit(1);
        }
        close(descriptors[1]);
        set_handler(SIGINT, SIG_DFL, 0);
        sigprocmask(SIG_SETMASK, &previous, NULL);
        ++shell->substitution_depth;
        int status = run_text(shell, text);
        fflush(stdout);
        _exit(status);
    }
    close(descriptors[1]);
    char *result = NULL;
    if (pid < 0) {
        perror("ocsh: fork");
    } else {
        FILE *stream = fdopen(descriptors[0], "r");
        if (!stream) {
            perror("ocsh: fdopen");
        } else {
            descriptors[0] = -1;
            size_t length = 0, capacity = 256;
            result = resize(NULL, capacity);
            int byte;
            while ((byte = fgetc(stream)) != EOF) {
                if (byte == 0)
                    continue;
                if (length + 1 == capacity) {
                    capacity *= 2;
                    result = resize(result, capacity);
                }
                result[length++] = (char)byte;
            }
            if (ferror(stream)) {
                perror("ocsh: lecture de substitution");
                free(result);
                result = NULL;
            } else {
                while (length && result[length - 1] == '\n')
                    --length;
                result[length] = '\0';
            }
            fclose(stream);
        }
    }
    if (descriptors[0] >= 0)
        close(descriptors[0]);
    if (pid > 0)
        wait_for(pid);
    sigprocmask(SIG_SETMASK, &previous, NULL);
    return result;
}
