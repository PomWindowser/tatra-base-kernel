/*
 * tbs_lexer.c - Tokenizer for Tatra Basic Script.
 *
 * Produces one flat token array for the parser. Newlines become statement
 * separators unless inside (), [] or a backslash continuation. Line numbers
 * are stored on every token for clean runtime diagnostics.
 *
 * Author: PomWindowser, 2026
 */
#include "tbs.h"

struct tbs_lexer {
    const char *src;
    unsigned int len;
    unsigned int pos;
    unsigned int line;
    int depth;
    struct tbs_error *err;
};

static void lex_err(struct tbs_lexer *lx, const char *msg)
{
    if (!lx->err->set) {
        lx->err->set = 1;
        lx->err->line = lx->line;
        lx->err->msg = msg;
    }
}

static int is_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_alnum(char c)
{
    return is_alpha(c) || is_digit(c);
}

static int kw(const char *s, unsigned int n, const char *word)
{
    unsigned int i = 0;
    while (word[i]) {
        if (i >= n || s[i] != word[i])
            return 0;
        i++;
    }
    return i == n;
}

static int push_token(const struct tat_api *api, struct tbs_token **items,
                      int *count, int *cap, struct tbs_token tok)
{
    if (*count >= *cap) {
        int ncap = *cap ? *cap * 2 : 128;
        struct tbs_token *next;
        int i;
        if (ncap > TBS_MAX_TOKENS)
            ncap = TBS_MAX_TOKENS;
        if (*count >= TBS_MAX_TOKENS)
            return -1;
        next = (struct tbs_token *)api->alloc((unsigned int)ncap *
                                              sizeof(struct tbs_token));
        if (!next)
            return -1;
        for (i = 0; i < *count; i++)
            next[i] = (*items)[i];
        if (*items)
            api->free(*items);
        *items = next;
        *cap = ncap;
    }
    (*items)[(*count)++] = tok;
    return 0;
}

int tbs_lex(const struct tat_api *api, const char *src, unsigned int len,
            struct tbs_token **out, int *out_count, struct tbs_error *err)
{
    struct tbs_lexer lx;
    struct tbs_token *items = 0;
    int count = 0, cap = 0;
    struct tbs_token tok;

    err->set = 0;
    err->line = 1;
    err->msg = "";
    lx.src = src;
    lx.len = len;
    lx.pos = 0;
    lx.line = 1;
    lx.depth = 0;
    lx.err = err;
    while (lx.pos < lx.len) {
        char c = lx.src[lx.pos];
        unsigned int start = lx.pos;
        unsigned short line = (unsigned short)lx.line;

        if (c == ' ' || c == '\t' || c == '\r') {
            lx.pos++;
            continue;
        }
        if (c == '\\' && lx.pos + 1u < lx.len &&
            (lx.src[lx.pos + 1u] == '\n' ||
             (lx.src[lx.pos + 1u] == '\r' && lx.pos + 2u < lx.len &&
              lx.src[lx.pos + 2u] == '\n'))) {
            lx.pos += (lx.src[lx.pos + 1u] == '\r') ? 3u : 2u;
            lx.line++;
            continue;
        }
        if (c == '#' ||
            (c == '/' && lx.pos + 1u < lx.len &&
             lx.src[lx.pos + 1u] == '/')) {
            while (lx.pos < lx.len && lx.src[lx.pos] != '\n')
                lx.pos++;
            continue;
        }
        if (c == '/' && lx.pos + 1u < lx.len &&
            lx.src[lx.pos + 1u] == '*') {
            lx.pos += 2u;
            while (lx.pos + 1u < lx.len &&
                   !(lx.src[lx.pos] == '*' && lx.src[lx.pos + 1u] == '/')) {
                if (lx.src[lx.pos] == '\n')
                    lx.line++;
                lx.pos++;
            }
            if (lx.pos + 1u >= lx.len) {
                lex_err(&lx, "unterminated block comment");
                goto fail;
            }
            lx.pos += 2u;
            continue;
        }
        if (c == '\n') {
            lx.pos++;
            lx.line++;
            if (lx.depth == 0) {
                tok.pos = start; tok.len = 1; tok.value = 0;
                tok.type = TOK_NEWLINE; tok.line = line;
                if (push_token(api, &items, &count, &cap, tok) != 0) {
                    lex_err(&lx, "script is too complex (token limit)");
                    goto fail;
                }
            }
            continue;
        }
        if (is_alpha(c)) {
            while (lx.pos < lx.len && is_alnum(lx.src[lx.pos]))
                lx.pos++;
            tok.pos = start;
            tok.len = lx.pos - start;
            tok.value = 0;
            tok.line = line;
            if (kw(src + start, tok.len, "if")) tok.type = TOK_IF;
            else if (kw(src + start, tok.len, "elif")) tok.type = TOK_ELIF;
            else if (kw(src + start, tok.len, "else")) tok.type = TOK_ELSE;
            else if (kw(src + start, tok.len, "end")) tok.type = TOK_END;
            else if (kw(src + start, tok.len, "while")) tok.type = TOK_WHILE;
            else if (kw(src + start, tok.len, "for")) tok.type = TOK_FOR;
            else if (kw(src + start, tok.len, "to")) tok.type = TOK_TO;
            else if (kw(src + start, tok.len, "step")) tok.type = TOK_STEP;
            else if (kw(src + start, tok.len, "fn")) tok.type = TOK_FN;
            else if (kw(src + start, tok.len, "return")) tok.type = TOK_RETURN;
            else if (kw(src + start, tok.len, "break")) tok.type = TOK_BREAK;
            else if (kw(src + start, tok.len, "continue")) tok.type = TOK_CONTINUE;
            else if (kw(src + start, tok.len, "and")) tok.type = TOK_AND;
            else if (kw(src + start, tok.len, "or")) tok.type = TOK_OR;
            else if (kw(src + start, tok.len, "not")) tok.type = TOK_NOT;
            else if (kw(src + start, tok.len, "true")) tok.type = TOK_TRUE;
            else if (kw(src + start, tok.len, "false")) tok.type = TOK_FALSE;
            else tok.type = TOK_IDENT;
            if (push_token(api, &items, &count, &cap, tok) != 0) {
                lex_err(&lx, "script is too complex (token limit)");
                goto fail;
            }
            continue;
        }
        if (is_digit(c)) {
            unsigned int v = 0;
            int base = 10;
            if (c == '0' && lx.pos + 1u < lx.len &&
                (lx.src[lx.pos + 1u] == 'x' || lx.src[lx.pos + 1u] == 'X')) {
                base = 16;
                lx.pos += 2u;
                if (lx.pos >= lx.len || !((lx.src[lx.pos] >= '0' && lx.src[lx.pos] <= '9') ||
                    (lx.src[lx.pos] >= 'a' && lx.src[lx.pos] <= 'f') ||
                    (lx.src[lx.pos] >= 'A' && lx.src[lx.pos] <= 'F'))) {
                    lex_err(&lx, "bad hexadecimal number");
                    goto fail;
                }
            }
            while (lx.pos < lx.len) {
                char d = lx.src[lx.pos];
                int digit = -1;
                if (d >= '0' && d <= '9') digit = d - '0';
                else if (base == 16 && d >= 'a' && d <= 'f') digit = d - 'a' + 10;
                else if (base == 16 && d >= 'A' && d <= 'F') digit = d - 'A' + 10;
                if (digit < 0)
                    break;
                v = v * (unsigned int)base + (unsigned int)digit;
                lx.pos++;
            }
            if (lx.pos < lx.len && is_alpha(lx.src[lx.pos])) {
                lex_err(&lx, "bad number suffix");
                goto fail;
            }
            tok.pos = start; tok.len = lx.pos - start; tok.value = (int)v;
            tok.type = TOK_INT; tok.line = line;
            if (push_token(api, &items, &count, &cap, tok) != 0) {
                lex_err(&lx, "script is too complex (token limit)");
                goto fail;
            }
            continue;
        }
        if (c == '"') {
            lx.pos++;
            start = lx.pos;
            while (lx.pos < lx.len) {
                char d = lx.src[lx.pos];
                if (d == '\\') {
                    lx.pos += 2u;
                    if (lx.pos > lx.len)
                        break;
                    continue;
                }
                if (d == '"')
                    break;
                if (d == '\n')
                    lx.line++;
                lx.pos++;
            }
            if (lx.pos >= lx.len || lx.src[lx.pos] != '"') {
                lex_err(&lx, "unterminated string literal");
                goto fail;
            }
            tok.pos = start; tok.len = lx.pos - start; tok.value = 0;
            tok.type = TOK_STR; tok.line = line;
            lx.pos++;
            if (push_token(api, &items, &count, &cap, tok) != 0) {
                lex_err(&lx, "script is too complex (token limit)");
                goto fail;
            }
            continue;
        }
        tok.pos = start; tok.len = 1; tok.value = 0;
        tok.type = TOK_ERROR; tok.line = line;
        switch (c) {
        case '(': tok.type = TOK_LPAREN; lx.depth++; break;
        case ')': tok.type = TOK_RPAREN; if (lx.depth) lx.depth--; break;
        case '[': tok.type = TOK_LBRACKET; lx.depth++; break;
        case ']': tok.type = TOK_RBRACKET; if (lx.depth) lx.depth--; break;
        case ',': tok.type = TOK_COMMA; break;
        case ':': tok.type = TOK_COLON; break;
        case ';': tok.type = TOK_SEMI; break;
        case '+': tok.type = TOK_PLUS; break;
        case '-': tok.type = TOK_MINUS; break;
        case '*': tok.type = TOK_STAR; break;
        case '/': tok.type = TOK_SLASH; break;
        case '%': tok.type = TOK_PERCENT; break;
        case '=':
            if (lx.pos + 1u < lx.len && lx.src[lx.pos + 1u] == '=') {
                tok.type = TOK_EQ; lx.pos++;
            } else tok.type = TOK_ASSIGN;
            break;
        case '!':
            if (lx.pos + 1u < lx.len && lx.src[lx.pos + 1u] == '=') {
                tok.type = TOK_NE; lx.pos++;
            } else {
                lex_err(&lx, "unexpected character '!' (use not or !=)");
                goto fail;
            }
            break;
        case '<':
            if (lx.pos + 1u < lx.len && lx.src[lx.pos + 1u] == '=') {
                tok.type = TOK_LE; lx.pos++;
            } else tok.type = TOK_LT;
            break;
        case '>':
            if (lx.pos + 1u < lx.len && lx.src[lx.pos + 1u] == '=') {
                tok.type = TOK_GE; lx.pos++;
            } else tok.type = TOK_GT;
            break;
        default:
            lex_err(&lx, "unexpected character");
            goto fail;
        }
        lx.pos++;
        if (push_token(api, &items, &count, &cap, tok) != 0) {
            lex_err(&lx, "script is too complex (token limit)");
            goto fail;
        }
    }
    tok.pos = lx.len; tok.len = 0; tok.value = 0;
    tok.type = TOK_EOF; tok.line = (unsigned short)lx.line;
    if (push_token(api, &items, &count, &cap, tok) != 0) {
        lex_err(&lx, "script is too complex (token limit)");
        goto fail;
    }
    *out = items;
    *out_count = count;
    return 0;
fail:
    if (items)
        api->free(items);
    return -1;
}
