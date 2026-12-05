#include "ocsh.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static int report_error(const char *operation)
{
    perror(operation);
    return -1;
}

static pid_t wait_child(pid_t pid, int *status)
{
    pid_t result;
    do {
        result = waitpid(pid, status, 0);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
        perror("ocsh: waitpid");
    return result;
}

static int exit_code(int status)
{
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

static int move_fd(int fd, int target)
{
    if (fd == target)
        return 0;
    int result = dup2(fd, target);
    if (result < 0)
        report_error("ocsh: dup2");
    close(fd);
    return result;
}

static int redirect_to(const char *path, int target, int flags)
{
    int fd = open(path, flags, 0666);
    if (fd < 0)
        return report_error(path);
    return move_fd(fd, target);
}

static int apply_redirections(Shell *shell, const Command *command)
{
    for (const Token *op = command->first; op < command->end; ++op) {
        if (op->kind == WORD)
            continue;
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
        ++op;
    }
    return 0;
}

static int internal_command(Shell *shell, const Command *command)
{
    if (command->assignment)
        return assign_variable(shell, command->argv[0]);
    return builtin(shell, command->argc, command->argv);
}

/* Une commande interne seule au premier plan modifie le processus du shell. */
static int in_parent(Shell *shell, const Command *command)
{
    if ((size_t)(command->end - command->first) == command->argc)
        return internal_command(shell, command);
    fflush(stdout);
    int saved[] = {fcntl(0, F_DUPFD_CLOEXEC, 3), fcntl(1, F_DUPFD_CLOEXEC, 3)};
    int status = 1;
    if (saved[0] < 0 || saved[1] < 0)
        perror("ocsh: sauvegarde des descripteurs");
    else if (apply_redirections(shell, command) == 0)
        status = internal_command(shell, command);
    if (fflush(stdout) == EOF && status == 0)
        status = 1;
    clearerr(stdout);
    for (int fd = 0; fd <= 1; ++fd) {
        if (saved[fd] < 0)
            continue;
        if (dup2(saved[fd], fd) < 0) {
            perror("ocsh: restauration des descripteurs");
            shell->exiting = true;
            status = 1;
        }
        close(saved[fd]);
    }
    return status;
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

    if (output[0] >= 0)
        close(output[0]);
    if ((input >= 0 && move_fd(input, STDIN_FILENO) < 0) ||
        (output[1] >= 0 && move_fd(output[1], STDOUT_FILENO) < 0))
        _exit(1);
    if (input < 0 && background && redirect_to("/dev/null", STDIN_FILENO, O_RDONLY) < 0)
        _exit(1);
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

/* Attend aussi les enfants d'arrière-plan qui se terminent entre-temps. */
static int wait_pipeline(const pid_t *children, size_t count)
{
    int status = 0;
    for (size_t remaining = count; remaining;) {
        int result;
        pid_t pid = wait_child(-1, &result);
        if (pid < 0)
            return 1;
        for (size_t i = 0; i < count; ++i) {
            if (children[i] != pid)
                continue;
            --remaining;
            if (i + 1 == count)
                status = exit_code(result);
            break;
        }
    }
    return status;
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
    if (started < count) {
        for (size_t i = 0; i < started; ++i)
            kill(children[i], SIGKILL);
        wait_pipeline(children, started);
        status = 1;
    } else if (background) {
        shell->last_background = children[count - 1];
    } else {
        status = wait_pipeline(children, count);
    }
    sigprocmask(SIG_SETMASK, &previous, NULL);
    free(children);
    return status;
}

int execute(Shell *shell, const Tokens *tokens, size_t first, size_t end)
{
    const Token *token = tokens->items + first;
    const Token *limit = tokens->items + end;
    bool background = limit[-1].kind == BACKGROUND;
    limit -= background;
    size_t count = 1;
    for (const Token *p = token; p < limit; ++p)
        if (p->kind == PIPE)
            ++count;

    Command *commands = resize(NULL, count * sizeof(Command));
    char **args = resize(NULL, (end - first + count) * sizeof(char *));
    size_t used = 0;
    int status = 1;
    for (size_t i = 0; i < count; ++i) {
        Command *command = &commands[i];
        *command = (Command){.first = token, .argv = args + used};
        /* Les chemins des redirections restent dans les tokens d'origine. */
        for (; token < limit && token->kind != PIPE; ++token) {
            if (token->kind != WORD) {
                ++token;
                continue;
            }
            if (!command->argc)
                command->assignment = assignment_word(token->raw);
            char *word = expand(shell, token->raw);
            if (!word)
                goto cleanup;
            args[used++] = word;
            ++command->argc;
        }
        command->end = token;
        command->assignment = command->assignment && command->argc == 1;
        args[used++] = NULL;
        if (token < limit)
            ++token;
    }
    if (count == 1 && !background &&
        (commands[0].assignment || is_builtin(args[0])))
        status = in_parent(shell, commands);
    else
        status = launch(shell, commands, count, background);

cleanup:
    for (size_t i = 0; i < used; ++i)
        free(args[i]);
    free(args);
    free(commands);
    return status;
}

/* Lit la sortie avant d'attendre, même si elle dépasse la capacité du pipe. */
static char *read_capture(int fd)
{
    FILE *stream = fdopen(fd, "r");
    if (!stream) {
        perror("ocsh: fdopen");
        close(fd);
        return NULL;
    }
    Buffer output = {0};
    char *chunk = NULL;
    size_t capacity = 0;
    ssize_t count;
    while ((count = getdelim(&chunk, &capacity, '\0', stream)) > 0)
        append_text(&output, chunk, (size_t)count - (chunk[count - 1] == '\0'));
    free(chunk);
    int failed = ferror(stream);
    if (failed)
        report_error("ocsh: lecture de substitution");
    fclose(stream);
    if (failed) {
        free(output.text);
        return NULL;
    }
    while (output.length && output.text[output.length - 1] == '\n')
        output.text[--output.length] = '\0';
    return output.text ? output.text : copy_range("", 0);
}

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
        if (move_fd(descriptors[1], STDOUT_FILENO) < 0)
            _exit(1);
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
        close(descriptors[0]);
    } else {
        result = read_capture(descriptors[0]);
        int status;
        wait_child(pid, &status);
    }
    sigprocmask(SIG_SETMASK, &previous, NULL);
    return result;
}
