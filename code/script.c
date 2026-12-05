#include "ocsh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { COMMAND, IF, WHILE, FOR } NodeKind;

typedef struct Node {
    NodeKind kind;
    size_t first, end;
    struct Node *condition;
    struct Node *body;
    struct Node *otherwise;
    struct Node *next;
} Node;

typedef struct {
    Tokens tokens;
    size_t position;
    const char *error;
} Parser;

static const Token *current(const Parser *parser)
{
    return &parser->tokens.items[parser->position];
}

static bool word_is(const Parser *parser, const char *word)
{
    const Token *token = current(parser);
    return word && token->kind == WORD && strcmp(token->raw, word) == 0;
}

static bool take_word(Parser *parser, const char *word)
{
    if (!word_is(parser, word))
        return false;
    ++parser->position;
    return true;
}

static void skip_separators(Parser *parser)
{
    while (current(parser)->kind == SEPARATOR)
        ++parser->position;
}

static void free_nodes(Node *node)
{
    while (node) {
        Node *next = node->next;
        free_nodes(node->condition);
        free_nodes(node->body);
        free_nodes(node->otherwise);
        free(node);
        node = next;
    }
}

/* Valide toute la liste avant de lancer la moindre commande. */
static void parse_command(Parser *parser, Node *node)
{
    bool have_word = false;
    node->first = parser->position;
    TokenKind kind;
    while ((kind = current(parser)->kind) != BACKGROUND &&
           kind != END && kind != SEPARATOR) {
        ++parser->position;
        if (kind == WORD) {
            have_word = true;
        } else if (kind == PIPE) {
            if (!have_word)
                break;
            have_word = false;
        } else {
            if (current(parser)->kind != WORD) {
                parser->error = "une redirection attend un chemin";
                return;
            }
            ++parser->position;
        }
    }
    if (!have_word) {
        parser->error = "commande manquante";
        return;
    }
    if (current(parser)->kind == BACKGROUND)
        ++parser->position;
    node->end = parser->position;
}

static Node *parse_list(Parser *parser, const char *stop, const char *other,
                        unsigned depth);

static bool require_word(Parser *parser, const char *word)
{
    if (parser->error)
        return false;
    if (take_word(parser, word))
        return true;
    parser->error = word;
    return false;
}

static void parse_control(Parser *parser, Node *node, unsigned depth)
{
    bool conditional = node->kind == IF;
    const char *closing = conditional ? "fi" : "done";
    if (node->kind == FOR) {
        node->first = parser->position;
        if (current(parser)->kind != WORD || !variable_name(current(parser)->raw)) {
            parser->error = "for attend un nom de variable";
            return;
        }
        ++parser->position;
        if (!require_word(parser, "in"))
            return;
        while (current(parser)->kind == WORD)
            ++parser->position;
        node->end = parser->position;
        if (current(parser)->kind != SEPARATOR) {
            parser->error = "for attend un séparateur avant do";
            return;
        }
        skip_separators(parser);
    } else {
        node->condition = parse_list(parser, conditional ? "then" : "do", NULL, depth);
        if (!node->condition && !parser->error)
            parser->error = "condition manquante";
    }
    if (!require_word(parser, conditional ? "then" : "do"))
        return;
    node->body = parse_list(parser, closing, conditional ? "else" : NULL, depth);
    if (!parser->error && take_word(parser, "else"))
        node->otherwise = parse_list(parser, closing, NULL, depth);
    if (require_word(parser, closing) && current(parser)->kind != END &&
        current(parser)->kind != SEPARATOR)
        parser->error = "séparateur attendu après fi ou done";
}

static Node *parse_list(Parser *parser, const char *stop, const char *other,
                        unsigned depth)
{
    if (depth > 64) {
        parser->error = "blocs trop imbriqués";
        return NULL;
    }
    Node *list = NULL;
    Node **tail = &list;
    skip_separators(parser);
    while (current(parser)->kind != END && !word_is(parser, stop) &&
           !word_is(parser, other)) {
        NodeKind kind = COMMAND;
        if (take_word(parser, "if"))
            kind = IF;
        else if (take_word(parser, "while"))
            kind = WHILE;
        else if (take_word(parser, "for"))
            kind = FOR;
        else if (word_is(parser, "then") || word_is(parser, "else") ||
                 word_is(parser, "fi") || word_is(parser, "do") ||
                 word_is(parser, "done")) {
            parser->error = "mot réservé inattendu";
            break;
        }

        Node *node = resize(NULL, sizeof(Node));
        *node = (Node){.kind = kind};
        *tail = node;
        tail = &node->next;
        if (kind == COMMAND)
            parse_command(parser, node);
        else
            parse_control(parser, node, depth + 1);
        if (parser->error)
            break;
        skip_separators(parser);
    }
    return list;
}

static int run_list(Shell *shell, const Tokens *tokens, const Node *node);

static int run_for(Shell *shell, const Tokens *tokens, const Node *node)
{
    const char *name = tokens->items[node->first].raw;
    size_t start = node->first + 2;
    size_t count = node->end - start;
    /* Calcule les valeurs avant de changer la variable de boucle. */
    char **values = resize(NULL, (count + 1) * sizeof(char *));
    size_t ready = 0;
    for (; ready < count; ++ready) {
        values[ready] = expand(shell, tokens->items[start + ready].raw);
        if (!values[ready])
            break;
    }
    int status = ready == count ? 0 : 1;
    for (size_t i = 0; ready == count && i < count &&
                       !shell->exiting && !interrupted; ++i) {
        if (set_variable(shell, name, values[i], false) < 0) {
            status = 1;
            break;
        }
        status = run_list(shell, tokens, node->body);
    }
    for (size_t i = 0; i < ready; ++i)
        free(values[i]);
    free(values);
    return status;
}

static int run_list(Shell *shell, const Tokens *tokens, const Node *node)
{
    int status = 0;
    for (; node && !shell->exiting && !interrupted; node = node->next) {
        switch (node->kind) {
        case COMMAND:
            status = execute(shell, tokens, node->first, node->end);
            break;
        case IF:
        case WHILE: {
            status = 0;
            do {
                int condition = run_list(shell, tokens, node->condition);
                if (shell->exiting || interrupted)
                    return condition;
                if (condition && node->kind == WHILE)
                    break;
                status = run_list(shell, tokens, condition ? node->otherwise : node->body);
            } while (node->kind == WHILE && !shell->exiting && !interrupted);
            break;
        }
        case FOR:
            status = run_for(shell, tokens, node);
            break;
        }
        shell->status = status;
    }
    return interrupted ? 130 : status;
}

int run_text(Shell *shell, const char *text)
{
    Parser parser = {0};
    if (tokenize(text, &parser.tokens) < 0)
        return shell->status = 2;
    Node *list = parse_list(&parser, NULL, NULL, 0);
    if (parser.error)
        fprintf(stderr, "ocsh: syntaxe: %s\n", parser.error);
    else if (list)
        shell->status = run_list(shell, &parser.tokens, list);
    free_nodes(list);
    free_tokens(&parser.tokens);
    return parser.error ? (shell->status = 2) : shell->status;
}
