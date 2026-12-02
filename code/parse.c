#include "ocsh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *resize(void *memory, size_t bytes)
{
    void *result = realloc(memory, bytes);
    if (!result) {
        perror("ocsh: allocation");
        exit(1);
    }
    return result;
}

char *copy_range(const char *start, size_t length)
{
    char *copy = resize(NULL, length + 1);
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}

typedef struct {
    char *text;
    size_t length;
    size_t capacity;
} Buffer;

static void append(Buffer *buffer, const char *text, size_t length)
{
    size_t required = buffer->length + length + 1;
    if (required > buffer->capacity) {
        buffer->capacity = required * 2;
        buffer->text = resize(buffer->text, buffer->capacity);
    }
    memcpy(buffer->text + buffer->length, text, length);
    buffer->length += length;
    buffer->text[buffer->length] = '\0';
}

static TokenKind operator_at(const char *text, size_t *width)
{
    *width = 1;
    switch (*text) {
    case '\0': return END;
    case '&': return BACKGROUND;
    case '<': return INPUT;
    case ';': case '\n': return SEPARATOR;
    case '>':
        if (text[1] == '>') {
            *width = 2;
            return APPEND;
        }
        return OUTPUT;
    case '-':
        if (text[1] == '>') {
            *width = 2;
            return PIPE;
        }
        break;
    }
    return WORD;
}

/* Repère la fermeture en ignorant les guillemets et substitutions imbriquées. */
static const char *closing(const char *text, char delimiter, unsigned depth)
{
    if (depth > 64)
        return NULL;
    char quote = 0;
    for (const char *p = text; *p; ++p) {
        if (*p == '\\' && quote != '\'' && p[1]) {
            ++p;
            continue;
        }
        if (!quote && *p == delimiter)
            return p;
        if (*p == quote) {
            quote = 0;
            continue;
        }
        if (quote != '\'' && (*p == '`' || (*p == '$' && p[1] == '('))) {
            bool backtick = *p == '`';
            const char *end = closing(p + (backtick ? 1 : 2),
                                      backtick ? '`' : ')', depth + 1);
            if (!end)
                return NULL;
            p = end;
            continue;
        }
        if (!quote && (*p == '\'' || *p == '"'))
            quote = *p;
    }
    return NULL;
}

static const char *word_end(const char *text)
{
    char quote = 0;
    for (const char *p = text; ; ++p) {
        size_t width;
        if (!*p)
            return quote ? NULL : p;
        if (!quote && (isspace((unsigned char)*p) ||
                       operator_at(p, &width) != WORD))
            return p;
        if (*p == '\\' && quote != '\'') {
            if (!p[1])
                return NULL;
            ++p;
            continue;
        }
        if (*p == quote) {
            quote = 0;
            continue;
        }
        if (quote != '\'' && (*p == '`' || (*p == '$' && p[1] == '('))) {
            bool backtick = *p == '`';
            p = closing(p + (backtick ? 1 : 2), backtick ? '`' : ')', 0);
            if (!p)
                return NULL;
            continue;
        }
        if (!quote && (*p == '\'' || *p == '"'))
            quote = *p;
    }
}

int tokenize(const char *text, Tokens *tokens)
{
    size_t capacity = 0;
    for (const char *p = text; ; ) {
        if (isspace((unsigned char)*p) && *p != '\n') {
            ++p;
            continue;
        }
        if (*p == '#') {
            while (*p && *p != '\n')
                ++p;
            continue;
        }
        size_t width;
        TokenKind kind = operator_at(p, &width);
        if (kind == WORD) {
            const char *end = word_end(p);
            if (!end) {
                fputs("ocsh: guillemet, échappement ou substitution incomplet\n", stderr);
                free_tokens(tokens);
                return -1;
            }
            width = (size_t)(end - p);
        }
        if (tokens->count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            tokens->items = resize(tokens->items, capacity * sizeof(Token));
        }
        tokens->items[tokens->count++] = (Token){
            kind, kind == WORD ? copy_range(p, width) : NULL
        };
        if (kind == END)
            return 0;
        p += width;
    }
}

void free_tokens(Tokens *tokens)
{
    for (size_t i = 0; i < tokens->count; ++i)
        free(tokens->items[i].raw);
    free(tokens->items);
    *tokens = (Tokens){0};
}

static bool name_start(char value)
{
    return value == '_' || isalpha((unsigned char)value);
}

static bool name_byte(char value)
{
    return name_start(value) || isdigit((unsigned char)value);
}

bool variable_name(const char *name)
{
    if (!name_start(*name))
        return false;
    while (*++name)
        if (!name_byte(*name))
            return false;
    return true;
}

bool assignment_word(const char *raw)
{
    if (!name_start(*raw))
        return false;
    while (name_byte(*++raw))
        ;
    return *raw == '=';
}

char *expand(Shell *shell, const char *raw)
{
    Buffer result = {0};
    char quote = 0;
    for (const char *p = raw; *p; ++p) {
        if (*p == quote) {
            quote = 0;
            continue;
        }
        if (!quote && (*p == '\'' || *p == '"')) {
            quote = *p;
            continue;
        }
        if (*p == '\\' && quote != '\'' && p[1] &&
            (!quote || strchr("$`\\\"\n", p[1]))) {
            if (*++p != '\n')
                append(&result, p, 1);
            continue;
        }
        if (quote != '\'' && (*p == '`' || (*p == '$' && p[1] == '('))) {
            bool backtick = *p == '`';
            const char *start = p + (backtick ? 1 : 2);
            const char *end = closing(start, backtick ? '`' : ')', 0);
            char *command = copy_range(start, (size_t)(end - start));
            char *output = capture(shell, command);
            free(command);
            if (!output) {
                free(result.text);
                return NULL;
            }
            append(&result, output, strlen(output));
            free(output);
            p = end;
            continue;
        }
        if (quote != '\'' && *p == '$') {
            if (p[1] == '?' || p[1] == '!') {
                char number[32] = "";
                if (p[1] == '?' || shell->last_background)
                    snprintf(number, sizeof(number), "%ld", p[1] == '?' ?
                             (long)shell->status : (long)shell->last_background);
                append(&result, number, strlen(number));
                ++p;
                continue;
            }
            const char *start = p + 1;
            const char *end = start;
            bool braced = *start == '{';
            if (braced) {
                ++start;
                end = strchr(start, '}');
                if (!end)
                    goto invalid_variable;
            } else if (name_start(*start)) {
                do {
                    ++end;
                } while (name_byte(*end));
            }
            if (braced || end > start) {
                char *name = copy_range(start, (size_t)(end - start));
                if (!variable_name(name)) {
                    free(name);
                    goto invalid_variable;
                }
                const char *value = get_variable(shell, name);
                if (value)
                    append(&result, value, strlen(value));
                free(name);
                p = braced ? end : end - 1;
                continue;
            }
        }
        append(&result, p, 1);
    }
    return result.text ? result.text : copy_range("", 0);

invalid_variable:
    fputs("ocsh: nom de variable invalide dans l'expansion\n", stderr);
    free(result.text);
    return NULL;
}
