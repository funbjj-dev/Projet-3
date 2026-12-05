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

void append_text(Buffer *buffer, const char *text, size_t length)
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
    if (strncmp(text, "->", 2) == 0 || strncmp(text, ">>", 2) == 0) {
        *width = 2;
        return *text == '-' ? PIPE : APPEND;
    }
    switch (*text) {
    case '\0': return END;
    case '&': return BACKGROUND;
    case '<': return INPUT;
    case '>': return OUTPUT;
    case ';': case '\n': return SEPARATOR;
    default: return WORD;
    }
}

/* La même analyse des guillemets sert aux mots et aux substitutions. */
static const char *scan_word(const char *p, char delimiter, unsigned depth)
{
    if (depth > 65)
        return NULL;
    char quote = 0;
    for (; *p; ++p) {
        size_t width;
        if (!quote && (delimiter ? *p == delimiter :
                       isspace((unsigned char)*p) || operator_at(p, &width) != WORD))
            return p;
        if (*p == '\\' && quote != '\'') {
            if (!*++p)
                return NULL;
        } else if (*p == quote) {
            quote = 0;
        } else if (!quote && (*p == '\'' || *p == '"')) {
            quote = *p;
        } else if (quote != '\'' && (*p == '\x60' || strncmp(p, "$(", 2) == 0)) {
            bool backtick = *p == '\x60';
            p = scan_word(p + (backtick ? 1 : 2), backtick ? '\x60' : ')', depth + 1);
            if (!p)
                return NULL;
        }
    }
    return quote || delimiter ? NULL : p;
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
            const char *end = scan_word(p, 0, 0);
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

static const char *name_end(const char *name)
{
    if (name_start(*name))
        while (name_byte(*++name))
            ;
    return name;
}

bool variable_name(const char *name)
{
    const char *end = name_end(name);
    return end != name && !*end;
}

bool assignment_word(const char *raw)
{
    const char *end = name_end(raw);
    return end != raw && *end == '=';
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
                append_text(&result, p, 1);
            continue;
        }
        if (quote != '\'' && (*p == '`' || (*p == '$' && p[1] == '('))) {
            bool backtick = *p == '`';
            const char *start = p + (backtick ? 1 : 2);
            const char *end = scan_word(start, backtick ? '`' : ')', 0);
            char *command = copy_range(start, (size_t)(end - start));
            char *output = capture(shell, command);
            free(command);
            if (!output) {
                free(result.text);
                return NULL;
            }
            append_text(&result, output, strlen(output));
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
                append_text(&result, number, strlen(number));
                ++p;
                continue;
            }
            bool braced = p[1] == '{';
            const char *start = p + (braced ? 2 : 1);
            const char *end = braced ? strchr(start, '}') : name_end(start);
            if (!end)
                goto invalid_variable;
            if (braced || end > start) {
                char *name = copy_range(start, (size_t)(end - start));
                if (!variable_name(name)) {
                    free(name);
                    goto invalid_variable;
                }
                const char *value = get_variable(shell, name);
                if (value)
                    append_text(&result, value, strlen(value));
                free(name);
                p = braced ? end : end - 1;
                continue;
            }
        }
        append_text(&result, p, 1);
    }
    return result.text ? result.text : copy_range("", 0);

invalid_variable:
    fputs("ocsh: nom de variable invalide dans l'expansion\n", stderr);
    free(result.text);
    return NULL;
}
