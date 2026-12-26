/*
 * tbs.h - Shared contracts for the Tatra Basic Script interpreter (run.tat).
 *
 * Author: PomWindowser, 2026
 */
#ifndef TBS_H
#define TBS_H

#include "tat_api.h"

#define TBS_MAX_TOKENS 2048
#define TBS_SOURCE_MAX 32768u
#define TBS_MAX_ARRAY  8192
#define TBS_MAX_DEPTH  64

enum tbs_token_type {
    TOK_EOF = 0, TOK_ERROR, TOK_NEWLINE,
    TOK_IDENT, TOK_INT, TOK_STR,
    TOK_IF, TOK_ELIF, TOK_ELSE, TOK_END,
    TOK_WHILE, TOK_FOR, TOK_TO, TOK_STEP,
    TOK_FN, TOK_RETURN, TOK_BREAK, TOK_CONTINUE,
    TOK_AND, TOK_OR, TOK_NOT, TOK_TRUE, TOK_FALSE,
    TOK_LPAREN, TOK_RPAREN, TOK_LBRACKET, TOK_RBRACKET,
    TOK_COMMA, TOK_COLON, TOK_SEMI,
    TOK_ASSIGN, TOK_EQ, TOK_NE, TOK_LT, TOK_LE, TOK_GT, TOK_GE,
    TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH, TOK_PERCENT
};

struct tbs_token {
    unsigned int pos;
    unsigned int len;
    int value;
    unsigned short type;
    unsigned short line;
};

struct tbs_error {
    int set;
    unsigned int line;
    const char *msg;
};

/* ---------------------------------------------------------------- arena */
struct tbs_arena_chunk {
    struct tbs_arena_chunk *next;
    unsigned int used;
    unsigned int size;
    unsigned char data[];
};

struct tbs_arena {
    struct tat_api *api;
    struct tbs_arena_chunk *head;
};

void tbs_arena_init(struct tbs_arena *a, struct tat_api *api);
void *tbs_arena_alloc(struct tbs_arena *a, unsigned int size);
char *tbs_arena_strndup(struct tbs_arena *a, const char *s, unsigned int n);

/* --------------------------------------------------------------- values */
enum tbs_value_type { VT_NONE = 0, VT_INT, VT_BOOL, VT_STR, VT_ARR };

struct tbs_str {
    unsigned int refs;
    unsigned int len;
    char data[];
};

struct tbs_value;

struct tbs_array {
    unsigned int refs;
    int len;
    struct tbs_value *items;
};

struct tbs_value {
    int type;
    union {
        int i;
        struct tbs_str *s;
        struct tbs_array *a;
    } u;
};

struct tbs_value tbs_val_none(void);
struct tbs_value tbs_val_int(int i);
struct tbs_value tbs_val_bool(int b);
struct tbs_value tbs_val_str(struct tbs_str *s);
struct tbs_value tbs_val_arr(struct tbs_array *a);
struct tbs_value tbs_val_retain(struct tbs_value v);
void tbs_val_release(struct tat_api *api, struct tbs_value *v);
struct tbs_str *tbs_str_new(struct tat_api *api, const char *s, unsigned int len);
struct tbs_str *tbs_int_str(struct tat_api *api, int value);
struct tbs_array *tbs_array_new(struct tat_api *api, int len);
int tbs_val_truthy(struct tbs_value v);
struct tbs_str *tbs_value_to_str(struct tat_api *api, struct tbs_value v);

/* ------------------------------------------------------------- AST/parse */
enum tbs_node_kind {
    N_PROGRAM = 1, N_BLOCK, N_INT, N_BOOL, N_STR, N_VAR,
    N_INDEX, N_CALL, N_UNARY, N_BINARY, N_ASSIGN, N_EXPR,
    N_IF, N_WHILE, N_FOR, N_FN, N_RETURN, N_BREAK, N_CONTINUE
};

struct tbs_node {
    unsigned short kind;
    unsigned short line;
    int op;
    int count;
    const char *name;
    struct tbs_node *x;
    struct tbs_node *y;
    struct tbs_node *z;
    struct tbs_node *w;
    struct tbs_node **list;
};

int tbs_lex(const struct tat_api *api, const char *src, unsigned int len,
            struct tbs_token **out, int *out_count, struct tbs_error *err);

struct tbs_node *tbs_parse(struct tbs_arena *arena, const struct tat_api *api,
                           const char *src, struct tbs_token *tokens,
                           int token_count, struct tbs_error *err);

/* --------------------------------------------------------------- runtime */
struct tbs_var {
    const char *name;
    struct tbs_value val;
};

struct tbs_scope {
    struct tbs_var *items;
    int count;
    int cap;
};

struct tbs_func {
    const char *name;
    const char **params;
    int param_count;
    struct tbs_node *body;
};

struct tbs_runtime {
    struct tat_api *api;
    struct tbs_arena *arena;
    struct tbs_scope globals;
    struct tbs_scope *locals;
    struct tbs_func *funcs;
    int func_count;
    int func_cap;
    unsigned int rng;
    int call_depth;
    int loop_depth;
    struct tbs_scope *local_scope;
    struct tbs_value retval;
    struct tbs_error err;
};

void tbs_runtime_error(struct tbs_runtime *rt, unsigned int line,
                       const char *msg);
int tbs_run(struct tat_api *api, struct tbs_arena *arena,
            struct tbs_node *program, int script_argc, char **script_argv,
            struct tbs_error *err);

/* Builtins (tbs_os.c). */
int tbs_builtin_call(struct tbs_runtime *rt, const struct tbs_node *call,
                     struct tbs_value *args, int argc, struct tbs_value *out);

#endif
