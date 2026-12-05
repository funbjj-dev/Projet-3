#ifndef OCSH_H
#define OCSH_H

#include <stdbool.h>
#include <stddef.h>
#include <signal.h>
#include <sys/types.h>

typedef enum {
    WORD, PIPE, INPUT, OUTPUT, APPEND, BACKGROUND, SEPARATOR, END
} TokenKind;

typedef struct {
    TokenKind kind;
    char *raw;
} Token;

typedef struct {
    Token *items;
    size_t count;
} Tokens;

typedef struct Variable Variable;

typedef struct {
    Variable *variables;
    int status;
    pid_t last_background;
    bool exiting;
    unsigned substitution_depth;
} Shell;

typedef struct {
    char **argv;
    size_t argc;
    bool assignment;
    const Token *first, *end;
} Command;

typedef struct {
    char *text;
    size_t length, capacity;
} Buffer;

void append_text(Buffer *buffer, const char *text, size_t length);
void *resize(void *memory, size_t bytes);
char *copy_range(const char *start, size_t length);
int tokenize(const char *text, Tokens *tokens);
void free_tokens(Tokens *tokens);
char *expand(Shell *shell, const char *raw);
bool variable_name(const char *name);
bool assignment_word(const char *raw);
const char *get_variable(const Shell *shell, const char *name);
int set_variable(Shell *shell, const char *name, const char *value, bool exported);
int assign_variable(Shell *shell, char *assignment);
void free_variables(Shell *shell);
int run_text(Shell *shell, const char *text);
int execute(Shell *shell, const Tokens *tokens, size_t first, size_t end);
char *capture(Shell *shell, const char *text);
void install_signals(bool interactive);
char *read_interactive(void);
void remember(const char *line);
void free_history(void);
void show_history(void);
extern volatile sig_atomic_t interrupted;
bool is_builtin(const char *name);
int builtin(Shell *shell, size_t argc, char **argv);
const char *alias_target(const char *name);
const char *alias_name(size_t index);
extern const char *const builtin_names[];

#endif
