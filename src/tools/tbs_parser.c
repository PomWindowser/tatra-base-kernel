/*
 * tbs_parser.c - Recursive-descent parser producing a line-tagged AST.
 *
 * Author: PomWindowser, 2026
 */
#include "tbs.h"

struct node_vec {
    struct tbs_node **items;
    int count;
    int cap;
};

struct parser {
    struct tbs_arena *arena;
    struct tat_api *api;
    const char *src;
    struct tbs_token *tokens;
    int count;
    int pos;
    struct tbs_error *err;
};

static struct tbs_token *cur(struct parser *p)
{
    return &p->tokens[p->pos < p->count ? p->pos : p->count - 1];
}

static struct tbs_token *look(struct parser *p)
{
    int i = p->pos + 1;
    return &p->tokens[i < p->count ? i : p->count - 1];
}

static void advance(struct parser *p)
{
    if (p->pos < p->count - 1)
        p->pos++;
}

static void perr(struct parser *p, unsigned int line, const char *msg)
{
    if (!p->err->set) {
        p->err->set = 1;
        p->err->line = line;
        p->err->msg = msg;
    }
}

static struct tbs_node *node_new(struct parser *p, int kind,
                                 unsigned int line)
{
    struct tbs_node *n = (struct tbs_node *)tbs_arena_alloc(p->arena,
                                                           sizeof(*n));
    if (!n) {
        perr(p, line, "out of memory while parsing script");
        return 0;
    }
    n->kind = (unsigned short)kind;
    n->line = (unsigned short)line;
    return n;
}

static int vec_push(struct parser *p, struct node_vec *v, struct tbs_node *n)
{
    if (v->count >= v->cap) {
        int ncap = v->cap ? v->cap * 2 : 8;
        struct tbs_node **items;
        int i;
        if (ncap > 2048) {
            perr(p, n ? n->line : cur(p)->line, "statement or argument list too large");
            return -1;
        }
        /* Lists live in the AST arena so every parsed vector is released
         * when the arena is destroyed, including on parse errors. */
        items = (struct tbs_node **)tbs_arena_alloc(p->arena,
                                                   (unsigned int)ncap *
                                                   sizeof(*items));
        if (!items) {
            perr(p, n ? n->line : cur(p)->line, "out of memory");
            return -1;
        }
        for (i = 0; i < v->count; i++)
            items[i] = v->items[i];
        v->items = items;
        v->cap = ncap;
    }
    v->items[v->count++] = n;
    return 0;
}

static int span_eq(const struct parser *p, const struct tbs_token *t,
                   const char *word)
{
    unsigned int i = 0;
    while (word[i]) {
        if (i >= t->len || p->src[t->pos + i] != word[i])
            return 0;
        i++;
    }
    return i == t->len;
}

static const char *tok_name(struct parser *p, const struct tbs_token *t)
{
    return tbs_arena_strndup(p->arena, p->src + t->pos, t->len);
}

static void expect(struct parser *p, int type, const char *msg)
{
    if (p->err->set)
        return;
    if (cur(p)->type != type) {
        perr(p, cur(p)->line, msg);
        return;
    }
    advance(p);
}

static struct tbs_node *parse_expr(struct parser *p);

static char *parse_string_literal(struct parser *p, const struct tbs_token *t)
{
    char *out = (char *)tbs_arena_alloc(p->arena, t->len + 1u);
    unsigned int i = 0, j = 0;
    if (!out) {
        perr(p, t->line, "out of memory");
        return 0;
    }
    while (i < t->len) {
        char c = p->src[t->pos + i++];
        if (c == '\\' && i < t->len) {
            char e = p->src[t->pos + i++];
            if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else if (e == 'r') c = '\r';
            else if (e == '\\') c = '\\';
            else if (e == '"') c = '"';
            else c = e;
        }
        out[j++] = c;
    }
    out[j] = '\0';
    return out;
}

static struct tbs_node *parse_primary(struct parser *p)
{
    struct tbs_token *t = cur(p);
    struct tbs_node *n;

    if (p->err->set)
        return 0;
    if (t->type == TOK_INT) {
        n = node_new(p, N_INT, t->line);
        if (n) n->op = t->value;
        advance(p);
        return n;
    }
    if (t->type == TOK_TRUE || t->type == TOK_FALSE) {
        n = node_new(p, N_BOOL, t->line);
        if (n) n->op = (t->type == TOK_TRUE) ? 1 : 0;
        advance(p);
        return n;
    }
    if (t->type == TOK_STR) {
        n = node_new(p, N_STR, t->line);
        if (n) n->name = parse_string_literal(p, t);
        advance(p);
        return n;
    }
    if (t->type == TOK_IDENT) {
        n = node_new(p, N_VAR, t->line);
        if (n) n->name = tok_name(p, t);
        advance(p);
        return n;
    }
    if (t->type == TOK_LPAREN) {
        advance(p);
        n = parse_expr(p);
        expect(p, TOK_RPAREN, "expected ')' after expression");
        return n;
    }
    perr(p, t->line, "expected an expression");
    return 0;
}

static struct tbs_node *parse_postfix(struct parser *p)
{
    struct tbs_node *n = parse_primary(p);
    while (n && !p->err->set) {
        struct tbs_token *t = cur(p);
        if (t->type == TOK_LBRACKET) {
            unsigned int line = t->line;
            struct tbs_node *idx, *ix;
            advance(p);
            idx = parse_expr(p);
            expect(p, TOK_RBRACKET, "expected ']' after index");
            if (p->err->set) return 0;
            ix = node_new(p, N_INDEX, line);
            if (!ix) return 0;
            ix->x = n;
            ix->y = idx;
            n = ix;
        } else if (t->type == TOK_LPAREN) {
            unsigned int line = t->line;
            struct node_vec args = { 0, 0, 0 };
            struct tbs_node *call;
            if (n->kind != N_VAR) {
                perr(p, line, "only named functions can be called");
                return 0;
            }
            advance(p);
            if (cur(p)->type != TOK_RPAREN) {
                for (;;) {
                    struct tbs_node *arg = parse_expr(p);
                    if (!arg || vec_push(p, &args, arg) != 0)
                        return 0;
                    if (cur(p)->type != TOK_COMMA)
                        break;
                    advance(p);
                }
            }
            expect(p, TOK_RPAREN, "expected ')' after arguments");
            if (p->err->set) return 0;
            call = node_new(p, N_CALL, line);
            if (!call) return 0;
            call->name = n->name;
            call->list = args.items;
            call->count = args.count;
            n = call;
        } else {
            break;
        }
    }
    return n;
}

static struct tbs_node *parse_unary(struct parser *p)
{
    struct tbs_token *t = cur(p);
    if (t->type == TOK_MINUS || t->type == TOK_PLUS || t->type == TOK_NOT) {
        int op = t->type;
        unsigned int line = t->line;
        struct tbs_node *a, *n;
        advance(p);
        a = parse_unary(p);
        if (!a) return 0;
        n = node_new(p, N_UNARY, line);
        if (!n) return 0;
        n->op = op;
        n->x = a;
        return n;
    }
    return parse_postfix(p);
}

static struct tbs_node *make_binary(struct parser *p, int op,
                                    unsigned int line,
                                    struct tbs_node *a, struct tbs_node *b)
{
    struct tbs_node *n = node_new(p, N_BINARY, line);
    if (!n) return 0;
    n->op = op;
    n->x = a;
    n->y = b;
    return n;
}

static struct tbs_node *parse_mul(struct parser *p)
{
    struct tbs_node *n = parse_unary(p);
    while (n && !p->err->set &&
           (cur(p)->type == TOK_STAR || cur(p)->type == TOK_SLASH ||
            cur(p)->type == TOK_PERCENT)) {
        int op = cur(p)->type;
        unsigned int line = cur(p)->line;
        struct tbs_node *rhs;
        advance(p);
        rhs = parse_unary(p);
        if (!rhs) return 0;
        n = make_binary(p, op, line, n, rhs);
    }
    return n;
}

static struct tbs_node *parse_add(struct parser *p)
{
    struct tbs_node *n = parse_mul(p);
    while (n && !p->err->set &&
           (cur(p)->type == TOK_PLUS || cur(p)->type == TOK_MINUS)) {
        int op = cur(p)->type;
        unsigned int line = cur(p)->line;
        struct tbs_node *rhs;
        advance(p);
        rhs = parse_mul(p);
        if (!rhs) return 0;
        n = make_binary(p, op, line, n, rhs);
    }
    return n;
}

static struct tbs_node *parse_cmp(struct parser *p)
{
    struct tbs_node *n = parse_add(p);
    while (n && !p->err->set &&
           (cur(p)->type == TOK_EQ || cur(p)->type == TOK_NE ||
            cur(p)->type == TOK_LT || cur(p)->type == TOK_LE ||
            cur(p)->type == TOK_GT || cur(p)->type == TOK_GE)) {
        int op = cur(p)->type;
        unsigned int line = cur(p)->line;
        struct tbs_node *rhs;
        advance(p);
        rhs = parse_add(p);
        if (!rhs) return 0;
        n = make_binary(p, op, line, n, rhs);
    }
    return n;
}

static struct tbs_node *parse_and(struct parser *p)
{
    struct tbs_node *n = parse_cmp(p);
    while (n && !p->err->set && cur(p)->type == TOK_AND) {
        unsigned int line = cur(p)->line;
        struct tbs_node *rhs;
        advance(p);
        rhs = parse_cmp(p);
        if (!rhs) return 0;
        n = make_binary(p, TOK_AND, line, n, rhs);
    }
    return n;
}

static struct tbs_node *parse_or(struct parser *p)
{
    struct tbs_node *n = parse_and(p);
    while (n && !p->err->set && cur(p)->type == TOK_OR) {
        unsigned int line = cur(p)->line;
        struct tbs_node *rhs;
        advance(p);
        rhs = parse_and(p);
        if (!rhs) return 0;
        n = make_binary(p, TOK_OR, line, n, rhs);
    }
    return n;
}

static struct tbs_node *parse_expr(struct parser *p)
{
    /* `not` is a unary operator handled by the expression chain; and/or
     * short-circuit at evaluation time. */
    return parse_or(p);
}

static int is_stop(struct parser *p, int stop_mask)
{
    int t = cur(p)->type;
    if (t == TOK_EOF) return 1;
    if ((stop_mask & 1) && t == TOK_END) return 1;
    if ((stop_mask & 2) && t == TOK_ELIF) return 1;
    if ((stop_mask & 4) && t == TOK_ELSE) return 1;
    return 0;
}

static struct tbs_node *parse_block(struct parser *p, int stop_mask);

static struct tbs_node *parse_print_command(struct parser *p, const char *name)
{
    struct tbs_token *t = cur(p);
    unsigned int line = t->line;
    struct node_vec args = { 0, 0, 0 };
    struct tbs_node *call = node_new(p, N_CALL, line);
    struct tbs_node *stmt;
    if (!call) return 0;
    call->name = name;
    advance(p);
    if (cur(p)->type != TOK_NEWLINE && cur(p)->type != TOK_SEMI &&
        cur(p)->type != TOK_EOF && cur(p)->type != TOK_END &&
        cur(p)->type != TOK_ELIF && cur(p)->type != TOK_ELSE) {
        for (;;) {
            struct tbs_node *arg = parse_expr(p);
            if (!arg || vec_push(p, &args, arg) != 0)
                return 0;
            if (cur(p)->type != TOK_COMMA)
                break;
            advance(p);
        }
    }
    call->list = args.items;
    call->count = args.count;
    stmt = node_new(p, N_EXPR, line);
    if (!stmt) return 0;
    stmt->x = call;
    return stmt;
}

static struct tbs_node *parse_if_tail(struct parser *p, unsigned int line)
{
    struct tbs_node *cond = parse_expr(p);
    struct tbs_node *then_block, *else_node = 0, *n;
    if (!cond) return 0;
    then_block = parse_block(p, 1 | 2 | 4);
    if (!then_block) return 0;
    if (cur(p)->type == TOK_ELIF) {
        advance(p);
        else_node = parse_if_tail(p, cur(p)->line);
        if (!else_node) return 0;
    } else if (cur(p)->type == TOK_ELSE) {
        advance(p);
        else_node = parse_block(p, 1);
        if (!else_node) return 0;
        expect(p, TOK_END, "expected 'end' after if/else");
    } else {
        expect(p, TOK_END, "expected 'end' after if");
    }
    if (p->err->set) return 0;
    n = node_new(p, N_IF, line);
    if (!n) return 0;
    n->x = cond;
    n->y = then_block;
    n->z = else_node;
    return n;
}

static struct tbs_node *parse_statement(struct parser *p)
{
    struct tbs_token *t = cur(p);
    struct tbs_node *n;

    if (t->type == TOK_IF) {
        unsigned int line = t->line;
        advance(p);
        return parse_if_tail(p, line);
    }
    if (t->type == TOK_WHILE) {
        unsigned int line = t->line;
        struct tbs_node *cond, *body;
        advance(p);
        cond = parse_expr(p);
        if (!cond) return 0;
        body = parse_block(p, 1);
        if (!body) return 0;
        expect(p, TOK_END, "expected 'end' after while");
        n = node_new(p, N_WHILE, line);
        if (!n) return 0;
        n->x = cond;
        n->y = body;
        return n;
    }
    if (t->type == TOK_FOR) {
        unsigned int line = t->line;
        struct tbs_node *start, *end, *step = 0, *body;
        const char *name;
        advance(p);
        if (cur(p)->type != TOK_IDENT) {
            perr(p, cur(p)->line, "expected loop variable after for");
            return 0;
        }
        name = tok_name(p, cur(p));
        advance(p);
        expect(p, TOK_ASSIGN, "expected '=' after for variable");
        start = parse_expr(p);
        if (!start) return 0;
        expect(p, TOK_TO, "expected 'to' in for loop");
        end = parse_expr(p);
        if (!end) return 0;
        if (cur(p)->type == TOK_STEP) {
            advance(p);
            step = parse_expr(p);
            if (!step) return 0;
        }
        body = parse_block(p, 1);
        if (!body) return 0;
        expect(p, TOK_END, "expected 'end' after for");
        n = node_new(p, N_FOR, line);
        if (!n) return 0;
        n->name = name;
        n->x = start;
        n->y = end;
        n->z = step;
        n->w = body;
        return n;
    }
    if (t->type == TOK_FN) {
        unsigned int line = t->line;
        struct node_vec params = { 0, 0, 0 };
        struct tbs_node *body;
        const char *name;
        advance(p);
        if (cur(p)->type != TOK_IDENT) {
            perr(p, cur(p)->line, "expected function name after fn");
            return 0;
        }
        name = tok_name(p, cur(p));
        advance(p);
        expect(p, TOK_LPAREN, "expected '(' after function name");
        if (cur(p)->type != TOK_RPAREN) {
            for (;;) {
                struct tbs_node *param;
                if (cur(p)->type != TOK_IDENT) {
                    perr(p, cur(p)->line, "expected parameter name");
                    return 0;
                }
                param = node_new(p, N_VAR, cur(p)->line);
                if (!param) return 0;
                param->name = tok_name(p, cur(p));
                if (vec_push(p, &params, param) != 0)
                    return 0;
                advance(p);
                if (cur(p)->type != TOK_COMMA)
                    break;
                advance(p);
            }
        }
        expect(p, TOK_RPAREN, "expected ')' after parameters");
        if (cur(p)->type == TOK_COLON)
            advance(p);
        body = parse_block(p, 1);
        if (!body) return 0;
        expect(p, TOK_END, "expected 'end' after function");
        n = node_new(p, N_FN, line);
        if (!n) return 0;
        n->name = name;
        n->list = params.items;
        n->count = params.count;
        n->x = body;
        return n;
    }
    if (t->type == TOK_RETURN) {
        unsigned int line = t->line;
        struct tbs_node *val = 0;
        advance(p);
        if (cur(p)->type != TOK_NEWLINE && cur(p)->type != TOK_SEMI &&
            cur(p)->type != TOK_EOF && cur(p)->type != TOK_END &&
            cur(p)->type != TOK_ELIF && cur(p)->type != TOK_ELSE)
            val = parse_expr(p);
        n = node_new(p, N_RETURN, line);
        if (!n) return 0;
        n->x = val;
        return n;
    }
    if (t->type == TOK_BREAK || t->type == TOK_CONTINUE) {
        n = node_new(p, t->type == TOK_BREAK ? N_BREAK : N_CONTINUE, t->line);
        advance(p);
        return n;
    }
    if (t->type == TOK_IDENT &&
        (span_eq(p, t, "print") || span_eq(p, t, "echo") ||
         span_eq(p, t, "write")) &&
        look(p)->type != TOK_LPAREN && look(p)->type != TOK_ASSIGN &&
        look(p)->type != TOK_LBRACKET) {
        return parse_print_command(p, span_eq(p, t, "write") ? "write" : "print");
    }
    {
        struct tbs_node *lhs = parse_expr(p);
        if (!lhs) return 0;
        if (cur(p)->type == TOK_ASSIGN) {
            struct tbs_node *rhs;
            if (lhs->kind != N_VAR && lhs->kind != N_INDEX) {
                perr(p, cur(p)->line, "invalid assignment target");
                return 0;
            }
            advance(p);
            rhs = parse_expr(p);
            if (!rhs) return 0;
            n = node_new(p, N_ASSIGN, lhs->line);
            if (!n) return 0;
            n->x = lhs;
            n->y = rhs;
            return n;
        }
        n = node_new(p, N_EXPR, lhs->line);
        if (!n) return 0;
        n->x = lhs;
        return n;
    }
}

static struct tbs_node *parse_block(struct parser *p, int stop_mask)
{
    struct node_vec stmts = { 0, 0, 0 };
    struct tbs_node *block;
    for (;;) {
        if (p->err->set)
            return 0;
        while (cur(p)->type == TOK_NEWLINE || cur(p)->type == TOK_SEMI)
            advance(p);
        if (is_stop(p, stop_mask))
            break;
        if (cur(p)->type == TOK_ELIF || cur(p)->type == TOK_ELSE ||
            cur(p)->type == TOK_END) {
            perr(p, cur(p)->line, "unexpected block keyword");
            return 0;
        }
        {
            struct tbs_node *st = parse_statement(p);
            if (!st) return 0;
            if (vec_push(p, &stmts, st) != 0)
                return 0;
        }
    }
    block = node_new(p, N_BLOCK, cur(p)->line);
    if (!block) return 0;
    block->list = stmts.items;
    block->count = stmts.count;
    return block;
}

struct tbs_node *tbs_parse(struct tbs_arena *arena, const struct tat_api *api,
                           const char *src, struct tbs_token *tokens,
                           int token_count, struct tbs_error *err)
{
    struct parser p;
    struct tbs_node *program;

    err->set = 0;
    err->line = 1;
    err->msg = "";
    p.arena = arena;
    p.api = (struct tat_api *)api;
    p.src = src;
    p.tokens = tokens;
    p.count = token_count;
    p.pos = 0;
    p.err = err;
    program = parse_block(&p, 0);
    if (!program)
        return 0;
    if (cur(&p)->type != TOK_EOF) {
        perr(&p, cur(&p)->line, "unexpected token after program");
        return 0;
    }
    program->kind = N_PROGRAM;
    return program;
}
