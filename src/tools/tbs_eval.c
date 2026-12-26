/*
 * tbs_eval.c - Values, scopes, arena and tree-walking evaluator for .tbs.
 *
 * Every runtime value is reference counted so scripts can build strings and
 * arrays in loops without leaking or exhausting the 256 KiB user heap. Any
 * failed operation records a line-numbered TBS error and unwinds to run.tat.
 *
 * Author: PomWindowser, 2026
 */
#include "tbs.h"

static int bytes_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static unsigned int cstr_len(const char *s)
{
    unsigned int n = 0;
    while (s[n])
        n++;
    return n;
}

/* Script integers are explicitly 32-bit wrapping values.  Do the arithmetic
 * in unsigned space so the C implementation never invokes signed-overflow
 * undefined behaviour, then reinterpret the resulting bit pattern. */
static int wrap_u32(unsigned int value)
{
    if (value <= 0x7FFFFFFFu)
        return (int)value;
    return -1 - (int)(0xFFFFFFFFu - value);
}

/* ---------------------------------------------------------------- arena */
void tbs_arena_init(struct tbs_arena *a, struct tat_api *api)
{
    a->api = api;
    a->head = 0;
}

void *tbs_arena_alloc(struct tbs_arena *a, unsigned int size)
{
    unsigned int need = (size + 7u) & ~7u;
    struct tbs_arena_chunk *c = a->head;
    if (need == 0)
        need = 8u;
    if (!c || c->used + need > c->size) {
        unsigned int chunk_size = need > 4096u ? need : 4096u;
        c = (struct tbs_arena_chunk *)a->api->alloc(
            (unsigned int)sizeof(*c) + chunk_size);
        if (!c)
            return 0;
        c->next = a->head;
        c->used = 0;
        c->size = chunk_size;
        a->head = c;
    }
    {
        void *p = c->data + c->used;
        c->used += need;
        return p;
    }
}

char *tbs_arena_strndup(struct tbs_arena *a, const char *s, unsigned int n)
{
    char *out = (char *)tbs_arena_alloc(a, n + 1u);
    unsigned int i;
    if (!out)
        return 0;
    for (i = 0; i < n; i++)
        out[i] = s[i];
    out[n] = '\0';
    return out;
}

/* --------------------------------------------------------------- values */
struct tbs_value tbs_val_none(void)
{
    struct tbs_value v;
    v.type = VT_NONE;
    v.u.i = 0;
    return v;
}

struct tbs_value tbs_val_int(int i)
{
    struct tbs_value v;
    v.type = VT_INT;
    v.u.i = i;
    return v;
}

struct tbs_value tbs_val_bool(int b)
{
    struct tbs_value v;
    v.type = VT_BOOL;
    v.u.i = b ? 1 : 0;
    return v;
}

struct tbs_value tbs_val_str(struct tbs_str *s)
{
    struct tbs_value v = tbs_val_none();
    if (s) {
        v.type = VT_STR;
        v.u.s = s;
    }
    return v;
}

struct tbs_value tbs_val_arr(struct tbs_array *a)
{
    struct tbs_value v = tbs_val_none();
    if (a) {
        v.type = VT_ARR;
        v.u.a = a;
    }
    return v;
}

struct tbs_str *tbs_str_new(struct tat_api *api, const char *s, unsigned int len)
{
    struct tbs_str *str = (struct tbs_str *)api->alloc(
        (unsigned int)sizeof(*str) + len + 1u);
    unsigned int i;
    if (!str)
        return 0;
    str->refs = 1u;
    str->len = len;
    for (i = 0; i < len; i++)
        str->data[i] = s[i];
    str->data[len] = '\0';
    return str;
}

struct tbs_str *tbs_int_str(struct tat_api *api, int value)
{
    char buf[16];
    int n = 0;
    unsigned int u;
    if (value < 0) {
        buf[n++] = '-';
        u = (unsigned int)(-(value + 1)) + 1u;
    } else {
        u = (unsigned int)value;
    }
    {
        char rev[12];
        int r = 0;
        if (u == 0)
            rev[r++] = '0';
        while (u) {
            rev[r++] = (char)('0' + (u % 10u));
            u /= 10u;
        }
        while (r && n < 15)
            buf[n++] = rev[--r];
    }
    return tbs_str_new(api, buf, (unsigned int)n);
}

struct tbs_array *tbs_array_new(struct tat_api *api, int len)
{
    struct tbs_array *a;
    int i;
    if (len < 0 || len > (int)TBS_MAX_ARRAY)
        return 0;
    a = (struct tbs_array *)api->alloc((unsigned int)sizeof(*a));
    if (!a)
        return 0;
    a->refs = 1u;
    a->len = len;
    a->items = 0;
    if (len > 0) {
        a->items = (struct tbs_value *)api->alloc((unsigned int)len *
                                                  (unsigned int)sizeof(*a->items));
        if (!a->items) {
            api->free(a);
            return 0;
        }
        for (i = 0; i < len; i++)
            a->items[i] = tbs_val_int(0);
    }
    return a;
}

struct tbs_value tbs_val_retain(struct tbs_value v)
{
    if (v.type == VT_STR && v.u.s)
        v.u.s->refs++;
    else if (v.type == VT_ARR && v.u.a)
        v.u.a->refs++;
    return v;
}

void tbs_val_release(struct tat_api *api, struct tbs_value *v)
{
    if (v->type == VT_STR && v->u.s) {
        if (--v->u.s->refs == 0)
            api->free(v->u.s);
    } else if (v->type == VT_ARR && v->u.a) {
        struct tbs_array *a = v->u.a;
        if (--a->refs == 0) {
            int i;
            for (i = 0; i < a->len; i++)
                tbs_val_release(api, &a->items[i]);
            if (a->items)
                api->free(a->items);
            api->free(a);
        }
    }
    *v = tbs_val_none();
}

int tbs_val_truthy(struct tbs_value v)
{
    switch (v.type) {
    case VT_INT:
    case VT_BOOL:
        return v.u.i != 0;
    case VT_STR:
        return v.u.s && v.u.s->len != 0;
    case VT_ARR:
        return v.u.a && v.u.a->len != 0;
    default:
        return 0;
    }
}

struct tbs_str *tbs_value_to_str(struct tat_api *api, struct tbs_value v)
{
    if (v.type == VT_STR && v.u.s) {
        v.u.s->refs++;
        return v.u.s;
    }
    if (v.type == VT_INT)
        return tbs_int_str(api, v.u.i);
    if (v.type == VT_BOOL)
        return tbs_str_new(api, v.u.i ? "true" : "false",
                           v.u.i ? 4u : 5u);
    if (v.type == VT_NONE)
        return tbs_str_new(api, "none", 4u);
    return tbs_str_new(api, "<array>", 7u);
}

/* --------------------------------------------------------------- runtime */
void tbs_runtime_error(struct tbs_runtime *rt, unsigned int line,
                       const char *msg)
{
    if (!rt->err.set) {
        rt->err.set = 1;
        rt->err.line = line;
        rt->err.msg = msg;
    }
}

static void fill_line(struct tbs_runtime *rt, unsigned int line)
{
    if (rt->err.set && rt->err.line == 0)
        rt->err.line = line;
}

static struct tbs_var *scope_find(struct tbs_scope *s, const char *name)
{
    int i;
    if (!s)
        return 0;
    for (i = 0; i < s->count; i++) {
        if (bytes_eq(s->items[i].name, name))
            return &s->items[i];
    }
    return 0;
}

static void scope_clear(struct tat_api *api, struct tbs_scope *s)
{
    int i;
    for (i = 0; i < s->count; i++)
        tbs_val_release(api, &s->items[i].val);
    if (s->items)
        api->free(s->items);
    s->items = 0;
    s->count = 0;
    s->cap = 0;
}

static int scope_put_owned(struct tbs_runtime *rt, struct tbs_scope *s,
                           const char *name, struct tbs_value val)
{
    struct tbs_var *v = scope_find(s, name);
    if (v) {
        tbs_val_release(rt->api, &v->val);
        v->val = val;
        return 0;
    }
    if (s->count >= s->cap) {
        int ncap = s->cap ? s->cap * 2 : 8;
        struct tbs_var *next = (struct tbs_var *)rt->api->alloc(
            (unsigned int)ncap * (unsigned int)sizeof(*next));
        int i;
        if (!next) {
            tbs_val_release(rt->api, &val);
            tbs_runtime_error(rt, 0, "out of memory for variables");
            return -1;
        }
        for (i = 0; i < s->count; i++)
            next[i] = s->items[i];
        if (s->items)
            rt->api->free(s->items);
        s->items = next;
        s->cap = ncap;
    }
    s->items[s->count].name = name;
    s->items[s->count].val = val;
    s->count++;
    return 0;
}

static struct tbs_scope *current_scope(struct tbs_runtime *rt)
{
    return rt->local_scope ? rt->local_scope : &rt->globals;
}

static int var_assign(struct tbs_runtime *rt, const char *name,
                      struct tbs_value val)
{
    struct tbs_var *v;
    if (rt->local_scope) {
        v = scope_find(rt->local_scope, name);
        if (v) {
            tbs_val_release(rt->api, &v->val);
            v->val = val;
            return 0;
        }
    }
    v = scope_find(&rt->globals, name);
    if (v) {
        tbs_val_release(rt->api, &v->val);
        v->val = val;
        return 0;
    }
    return scope_put_owned(rt, current_scope(rt), name, val);
}

static int var_get(struct tbs_runtime *rt, const char *name,
                   struct tbs_value *out)
{
    struct tbs_var *v = 0;
    if (rt->local_scope)
        v = scope_find(rt->local_scope, name);
    if (!v)
        v = scope_find(&rt->globals, name);
    if (!v) {
        tbs_runtime_error(rt, 0, "unknown variable");
        return -1;
    }
    *out = tbs_val_retain(v->val);
    return 0;
}

/* ------------------------------------------------------------- registry */
static int register_function(struct tbs_runtime *rt, struct tbs_node *fn)
{
    struct tbs_func *f;
    int i;
    for (i = 0; i < rt->func_count; i++) {
        if (bytes_eq(rt->funcs[i].name, fn->name)) {
            tbs_runtime_error(rt, fn->line, "duplicate function name");
            return -1;
        }
    }
    if (rt->func_count >= rt->func_cap) {
        int ncap = rt->func_cap ? rt->func_cap * 2 : 8;
        struct tbs_func *next = (struct tbs_func *)rt->api->alloc(
            (unsigned int)ncap * (unsigned int)sizeof(*next));
        if (!next) {
            tbs_runtime_error(rt, fn->line, "out of memory for functions");
            return -1;
        }
        for (i = 0; i < rt->func_count; i++)
            next[i] = rt->funcs[i];
        if (rt->funcs)
            rt->api->free(rt->funcs);
        rt->funcs = next;
        rt->func_cap = ncap;
    }
    f = &rt->funcs[rt->func_count];
    f->name = fn->name;
    f->body = fn->x;
    f->param_count = fn->count;
    f->params = 0;
    if (fn->count > 0) {
        f->params = (const char **)rt->api->alloc(
            (unsigned int)fn->count * (unsigned int)sizeof(const char *));
        if (!f->params) {
            tbs_runtime_error(rt, fn->line, "out of memory for parameters");
            return -1;
        }
        for (i = 0; i < fn->count; i++)
            f->params[i] = fn->list[i] ? fn->list[i]->name : "";
    }
    rt->func_count++;
    return 0;
}

static struct tbs_func *find_function(struct tbs_runtime *rt, const char *name)
{
    int i;
    for (i = 0; i < rt->func_count; i++) {
        if (bytes_eq(rt->funcs[i].name, name))
            return &rt->funcs[i];
    }
    return 0;
}

/* ------------------------------------------------------------ evaluation */
enum eval_signal {
    SIG_ERROR = -1,
    SIG_OK = 0,
    SIG_RETURN = 1,
    SIG_BREAK = 2,
    SIG_CONTINUE = 3
};

static int eval_expr(struct tbs_runtime *rt, const struct tbs_node *n,
                     struct tbs_value *out);
static int eval_stmt(struct tbs_runtime *rt, const struct tbs_node *n);

static int eval_block(struct tbs_runtime *rt, const struct tbs_node *n)
{
    int i;
    if (!n)
        return SIG_OK;
    if (n->kind == N_BLOCK || n->kind == N_PROGRAM) {
        for (i = 0; i < n->count; i++) {
            int s = eval_stmt(rt, n->list[i]);
            if (s != SIG_OK)
                return s;
        }
        return SIG_OK;
    }
    return eval_stmt(rt, n);
}

static int eval_index_get(struct tbs_runtime *rt, const struct tbs_node *n,
                          struct tbs_value *out)
{
    struct tbs_value base, idx;
    struct tbs_array *arr;
    int i;

    if (eval_expr(rt, n->x, &base) != 0)
        return SIG_ERROR;
    if (eval_expr(rt, n->y, &idx) != 0) {
        tbs_val_release(rt->api, &base);
        return SIG_ERROR;
    }
    if (base.type != VT_ARR || !base.u.a) {
        tbs_runtime_error(rt, n->line, "indexing a non-array value");
        goto fail;
    }
    if (idx.type != VT_INT) {
        tbs_runtime_error(rt, n->line, "array index must be an integer");
        goto fail;
    }
    arr = base.u.a;
    i = idx.u.i;
    if (i < 0 || i >= arr->len) {
        tbs_runtime_error(rt, n->line, "array index out of bounds");
        goto fail;
    }
    *out = tbs_val_retain(arr->items[i]);
    tbs_val_release(rt->api, &idx);
    tbs_val_release(rt->api, &base);
    return SIG_OK;
fail:
    tbs_val_release(rt->api, &idx);
    tbs_val_release(rt->api, &base);
    fill_line(rt, n->line);
    return SIG_ERROR;
}

static int assign_target(struct tbs_runtime *rt, const struct tbs_node *lhs,
                         struct tbs_value rhs)
{
    if (lhs->kind == N_VAR) {
        if (var_assign(rt, lhs->name, rhs) != 0) {
            fill_line(rt, lhs->line);
            return SIG_ERROR;
        }
        return SIG_OK;
    }
    if (lhs->kind == N_INDEX) {
        struct tbs_value base, idx;
        struct tbs_array *arr;
        int i;
        if (eval_expr(rt, lhs->x, &base) != 0) {
            tbs_val_release(rt->api, &rhs);
            return SIG_ERROR;
        }
        if (eval_expr(rt, lhs->y, &idx) != 0) {
            tbs_val_release(rt->api, &base);
            tbs_val_release(rt->api, &rhs);
            return SIG_ERROR;
        }
        if (base.type != VT_ARR || !base.u.a) {
            tbs_runtime_error(rt, lhs->line, "indexing a non-array value");
            goto fail;
        }
        if (idx.type != VT_INT) {
            tbs_runtime_error(rt, lhs->line, "array index must be an integer");
            goto fail;
        }
        arr = base.u.a;
        i = idx.u.i;
        if (i < 0 || i >= arr->len) {
            tbs_runtime_error(rt, lhs->line, "array index out of bounds");
            goto fail;
        }
        tbs_val_release(rt->api, &idx);
        tbs_val_release(rt->api, &arr->items[i]);
        arr->items[i] = rhs;
        tbs_val_release(rt->api, &base);
        return SIG_OK;
    fail:
        fill_line(rt, lhs->line);
        tbs_val_release(rt->api, &idx);
        tbs_val_release(rt->api, &base);
        tbs_val_release(rt->api, &rhs);
        return SIG_ERROR;
    }
    tbs_runtime_error(rt, lhs->line, "invalid assignment target");
    tbs_val_release(rt->api, &rhs);
    return SIG_ERROR;
}

static int as_number(struct tbs_value v, int *out)
{
    if (v.type == VT_INT || v.type == VT_BOOL) {
        *out = v.u.i;
        return 0;
    }
    return -1;
}

static struct tbs_str *join_strings(struct tat_api *api, struct tbs_str *a,
                                    struct tbs_str *b)
{
    struct tbs_str *s = (struct tbs_str *)api->alloc(
        (unsigned int)sizeof(*s) + a->len + b->len + 1u);
    unsigned int i;
    if (!s)
        return 0;
    s->refs = 1u;
    s->len = a->len + b->len;
    for (i = 0; i < a->len; i++)
        s->data[i] = a->data[i];
    for (i = 0; i < b->len; i++)
        s->data[a->len + i] = b->data[i];
    s->data[s->len] = '\0';
    return s;
}

static int eval_binary(struct tbs_runtime *rt, const struct tbs_node *n,
                       struct tbs_value *out)
{
    struct tbs_value a, b;
    int x, y;

    if (n->op == TOK_AND || n->op == TOK_OR) {
        if (eval_expr(rt, n->x, &a) != 0)
            return SIG_ERROR;
        if (n->op == TOK_AND) {
            if (!tbs_val_truthy(a)) {
                tbs_val_release(rt->api, &a);
                *out = tbs_val_bool(0);
                return SIG_OK;
            }
        } else {
            if (tbs_val_truthy(a)) {
                tbs_val_release(rt->api, &a);
                *out = tbs_val_bool(1);
                return SIG_OK;
            }
        }
        tbs_val_release(rt->api, &a);
        if (eval_expr(rt, n->y, &b) != 0)
            return SIG_ERROR;
        *out = tbs_val_bool(tbs_val_truthy(b));
        tbs_val_release(rt->api, &b);
        return SIG_OK;
    }
    if (eval_expr(rt, n->x, &a) != 0)
        return SIG_ERROR;
    if (eval_expr(rt, n->y, &b) != 0) {
        tbs_val_release(rt->api, &a);
        return SIG_ERROR;
    }
    if (n->op == TOK_PLUS &&
        (a.type == VT_STR || b.type == VT_STR)) {
        struct tbs_str *sa = tbs_value_to_str(rt->api, a);
        struct tbs_str *sb = tbs_value_to_str(rt->api, b);
        struct tbs_str *joined = 0;
        if (sa && sb)
            joined = join_strings(rt->api, sa, sb);
        if (sa)
            tbs_val_release(rt->api, &(struct tbs_value){ VT_STR, { .s = sa } });
        if (sb)
            tbs_val_release(rt->api, &(struct tbs_value){ VT_STR, { .s = sb } });
        tbs_val_release(rt->api, &a);
        tbs_val_release(rt->api, &b);
        if (!sa || !sb || !joined) {
            tbs_runtime_error(rt, n->line, "out of memory joining strings");
            return SIG_ERROR;
        }
        out->type = VT_STR;
        out->u.s = joined;
        return SIG_OK;
    }
    if (n->op == TOK_EQ || n->op == TOK_NE) {
        int eq = 0;
        if (a.type == VT_STR && b.type == VT_STR) {
            eq = a.u.s && b.u.s && a.u.s->len == b.u.s->len &&
                 (a.u.s->len == 0 ||
                  __builtin_memcmp(a.u.s->data, b.u.s->data, a.u.s->len) == 0);
        } else if (as_number(a, &x) == 0 && as_number(b, &y) == 0) {
            eq = x == y;
        } else {
            tbs_runtime_error(rt, n->line, "cannot compare these values");
            tbs_val_release(rt->api, &a);
            tbs_val_release(rt->api, &b);
            return SIG_ERROR;
        }
        tbs_val_release(rt->api, &a);
        tbs_val_release(rt->api, &b);
        *out = tbs_val_bool(n->op == TOK_EQ ? eq : !eq);
        return SIG_OK;
    }
    if (as_number(a, &x) != 0 || as_number(b, &y) != 0) {
        tbs_runtime_error(rt, n->line, "operator requires integer values");
        tbs_val_release(rt->api, &a);
        tbs_val_release(rt->api, &b);
        return SIG_ERROR;
    }
    tbs_val_release(rt->api, &a);
    tbs_val_release(rt->api, &b);
    switch (n->op) {
    case TOK_PLUS: *out = tbs_val_int(wrap_u32((unsigned int)x + (unsigned int)y)); break;
    case TOK_MINUS: *out = tbs_val_int(wrap_u32((unsigned int)x - (unsigned int)y)); break;
    case TOK_STAR: *out = tbs_val_int(wrap_u32((unsigned int)x * (unsigned int)y)); break;
    case TOK_SLASH:
        if (y == 0) {
            tbs_runtime_error(rt, n->line, "division by zero");
            return SIG_ERROR;
        }
        *out = tbs_val_int((x == (int)0x80000000u && y == -1) ? x : x / y);
        break;
    case TOK_PERCENT:
        if (y == 0) {
            tbs_runtime_error(rt, n->line, "division by zero");
            return SIG_ERROR;
        }
        *out = tbs_val_int((x == (int)0x80000000u && y == -1) ? 0 : x % y);
        break;
    case TOK_LT: *out = tbs_val_bool(x < y); break;
    case TOK_LE: *out = tbs_val_bool(x <= y); break;
    case TOK_GT: *out = tbs_val_bool(x > y); break;
    case TOK_GE: *out = tbs_val_bool(x >= y); break;
    default:
        tbs_runtime_error(rt, n->line, "unsupported binary operator");
        return SIG_ERROR;
    }
    return SIG_OK;
}

static int call_user(struct tbs_runtime *rt, const struct tbs_node *call,
                     struct tbs_value *args, int argc, struct tbs_value *out)
{
    struct tbs_func *f = find_function(rt, call->name);
    struct tbs_scope local;
    struct tbs_scope *saved_scope = rt->local_scope;
    int saved_loop = rt->loop_depth;
    struct tbs_value saved_ret;
    int i, s = SIG_OK;

    if (!f) {
        tbs_runtime_error(rt, call->line, "unknown function");
        return SIG_ERROR;
    }
    if (argc != f->param_count) {
        tbs_runtime_error(rt, call->line, "wrong number of arguments");
        return SIG_ERROR;
    }
    if (rt->call_depth >= TBS_MAX_DEPTH) {
        tbs_runtime_error(rt, call->line, "call stack too deep");
        return SIG_ERROR;
    }
    local.items = 0;
    local.count = 0;
    local.cap = 0;
    rt->local_scope = &local;
    rt->loop_depth = 0;
    rt->call_depth++;
    for (i = 0; i < argc; i++) {
        if (scope_put_owned(rt, &local, f->params[i],
                            tbs_val_retain(args[i])) != 0) {
            s = SIG_ERROR;
            goto restore;
        }
    }
    saved_ret = rt->retval;
    rt->retval = tbs_val_none();
    s = eval_block(rt, f->body);
    if (s == SIG_RETURN) {
        *out = rt->retval;
        rt->retval = tbs_val_none();
        s = SIG_OK;
    } else if (s == SIG_OK) {
        *out = tbs_val_none();
    } else {
        if (s == SIG_BREAK || s == SIG_CONTINUE) {
            tbs_runtime_error(rt, call->line,
                              "break or continue outside a loop");
            s = SIG_ERROR;
        }
        tbs_val_release(rt->api, &rt->retval);
    }
    rt->retval = saved_ret;
restore:
    scope_clear(rt->api, &local);
    rt->local_scope = saved_scope;
    rt->loop_depth = saved_loop;
    rt->call_depth--;
    return s;
}

static int eval_call(struct tbs_runtime *rt, const struct tbs_node *n,
                     struct tbs_value *out)
{
    struct tbs_value *args = 0;
    int i, argc = n->count, rc, status = SIG_ERROR;

    if (argc > 0) {
        args = (struct tbs_value *)rt->api->alloc(
            (unsigned int)argc * (unsigned int)sizeof(*args));
        if (!args) {
            tbs_runtime_error(rt, n->line, "out of memory for call arguments");
            return SIG_ERROR;
        }
        for (i = 0; i < argc; i++)
            args[i] = tbs_val_none();
        for (i = 0; i < argc; i++) {
            if (eval_expr(rt, n->list[i], &args[i]) != 0)
                goto cleanup;
        }
    }
    rc = tbs_builtin_call(rt, n, args, argc, out);
    if (rc == 1) {
        status = SIG_OK;
    } else if (rc < 0) {
        status = SIG_ERROR;
    } else {
        status = call_user(rt, n, args, argc, out);
    }
cleanup:
    for (i = 0; i < argc; i++)
        tbs_val_release(rt->api, &args[i]);
    if (args)
        rt->api->free(args);
    if (status != SIG_OK)
        fill_line(rt, n->line);
    return status;
}

static int eval_expr(struct tbs_runtime *rt, const struct tbs_node *n,
                     struct tbs_value *out)
{
    int status = SIG_OK;
    *out = tbs_val_none();
    if (!n) {
        tbs_runtime_error(rt, 0, "missing expression");
        return SIG_ERROR;
    }
    switch (n->kind) {
    case N_INT:
        *out = tbs_val_int(n->op);
        break;
    case N_BOOL:
        *out = tbs_val_bool(n->op);
        break;
    case N_STR: {
        struct tbs_str *s = tbs_str_new(rt->api, n->name, cstr_len(n->name));
        if (!s) {
            tbs_runtime_error(rt, n->line, "out of memory for string");
            status = SIG_ERROR;
        } else {
            out->type = VT_STR;
            out->u.s = s;
        }
        break;
    }
    case N_VAR:
        if (var_get(rt, n->name, out) != 0)
            status = SIG_ERROR;
        break;
    case N_INDEX:
        status = eval_index_get(rt, n, out);
        break;
    case N_CALL:
        status = eval_call(rt, n, out);
        break;
    case N_UNARY: {
        struct tbs_value a;
        int x;
        if (eval_expr(rt, n->x, &a) != 0) {
            status = SIG_ERROR;
            break;
        }
        if (n->op == TOK_NOT) {
            *out = tbs_val_bool(!tbs_val_truthy(a));
        } else if (as_number(a, &x) == 0) {
            *out = tbs_val_int(n->op == TOK_MINUS ?
                               wrap_u32(0u - (unsigned int)x) : x);
        } else {
            tbs_runtime_error(rt, n->line, "unary operator requires integer");
            status = SIG_ERROR;
        }
        tbs_val_release(rt->api, &a);
        break;
    }
    case N_BINARY:
        status = eval_binary(rt, n, out);
        break;
    default:
        tbs_runtime_error(rt, n->line, "not an expression");
        status = SIG_ERROR;
        break;
    }
    if (status != SIG_OK)
        fill_line(rt, n->line);
    return status;
}

static int eval_if(struct tbs_runtime *rt, const struct tbs_node *n)
{
    struct tbs_value cond;
    if (eval_expr(rt, n->x, &cond) != 0)
        return SIG_ERROR;
    if (tbs_val_truthy(cond)) {
        tbs_val_release(rt->api, &cond);
        return eval_block(rt, n->y);
    }
    tbs_val_release(rt->api, &cond);
    if (!n->z)
        return SIG_OK;
    if (n->z->kind == N_IF)
        return eval_if(rt, n->z);
    return eval_block(rt, n->z);
}

static int eval_while(struct tbs_runtime *rt, const struct tbs_node *n)
{
    for (;;) {
        struct tbs_value cond;
        int s;
        if (eval_expr(rt, n->x, &cond) != 0)
            return SIG_ERROR;
        if (!tbs_val_truthy(cond)) {
            tbs_val_release(rt->api, &cond);
            return SIG_OK;
        }
        tbs_val_release(rt->api, &cond);
        rt->loop_depth++;
        s = eval_block(rt, n->y);
        rt->loop_depth--;
        if (s == SIG_ERROR || s == SIG_RETURN)
            return s;
        if (s == SIG_BREAK)
            return SIG_OK;
    }
}

static int eval_for(struct tbs_runtime *rt, const struct tbs_node *n)
{
    struct tbs_value start, end, step;
    int cur, limit, inc;
    int s = SIG_OK;

    if (eval_expr(rt, n->x, &start) != 0)
        return SIG_ERROR;
    if (eval_expr(rt, n->y, &end) != 0) {
        tbs_val_release(rt->api, &start);
        return SIG_ERROR;
    }
    if (n->z) {
        if (eval_expr(rt, n->z, &step) != 0) {
            tbs_val_release(rt->api, &start);
            tbs_val_release(rt->api, &end);
            return SIG_ERROR;
        }
    } else {
        step = tbs_val_int(1);
    }
    if (start.type != VT_INT || end.type != VT_INT || step.type != VT_INT) {
        tbs_runtime_error(rt, n->line, "for bounds and step must be integers");
        s = SIG_ERROR;
        goto done;
    }
    cur = start.u.i;
    limit = end.u.i;
    inc = step.u.i;
    if (inc == 0) {
        tbs_runtime_error(rt, n->line, "for step cannot be zero");
        s = SIG_ERROR;
        goto done;
    }
    for (;;) {
        struct tbs_value cv;
        if (inc > 0 ? (cur > limit) : (cur < limit))
            break;
        cv = tbs_val_int(cur);
        if (var_assign(rt, n->name, cv) != 0) {
            fill_line(rt, n->line);
            s = SIG_ERROR;
            break;
        }
        rt->loop_depth++;
        s = eval_block(rt, n->w);
        rt->loop_depth--;
        if (s == SIG_ERROR || s == SIG_RETURN)
            break;
        if (s == SIG_BREAK) {
            s = SIG_OK;
            break;
        }
        if (s == SIG_CONTINUE)
            s = SIG_OK;
        /* A stepped loop is bounded by its inclusive endpoint.  Stop before
         * the next increment would overflow the signed iteration variable. */
        if ((inc > 0 && cur > 0x7FFFFFFF - inc) ||
            (inc < 0 && cur < (int)0x80000000u - inc))
            break;
        cur = wrap_u32((unsigned int)cur + (unsigned int)inc);
    }
done:
    tbs_val_release(rt->api, &start);
    tbs_val_release(rt->api, &end);
    tbs_val_release(rt->api, &step);
    return s;
}

static int eval_stmt(struct tbs_runtime *rt, const struct tbs_node *n)
{
    if (!n)
        return SIG_OK;
    switch (n->kind) {
    case N_BLOCK:
        return eval_block(rt, n);
    case N_IF:
        return eval_if(rt, n);
    case N_WHILE:
        return eval_while(rt, n);
    case N_FOR:
        return eval_for(rt, n);
    case N_FN:
        return SIG_OK;
    case N_RETURN: {
        struct tbs_value val;
        if (n->x) {
            if (eval_expr(rt, n->x, &val) != 0)
                return SIG_ERROR;
        } else {
            val = tbs_val_none();
        }
        tbs_val_release(rt->api, &rt->retval);
        rt->retval = val;
        return SIG_RETURN;
    }
    case N_BREAK:
        if (rt->loop_depth <= 0) {
            tbs_runtime_error(rt, n->line, "break outside a loop");
            return SIG_ERROR;
        }
        return SIG_BREAK;
    case N_CONTINUE:
        if (rt->loop_depth <= 0) {
            tbs_runtime_error(rt, n->line, "continue outside a loop");
            return SIG_ERROR;
        }
        return SIG_CONTINUE;
    case N_ASSIGN: {
        struct tbs_value rhs;
        if (eval_expr(rt, n->y, &rhs) != 0)
            return SIG_ERROR;
        return assign_target(rt, n->x, rhs);
    }
    case N_EXPR: {
        struct tbs_value v;
        if (eval_expr(rt, n->x, &v) != 0)
            return SIG_ERROR;
        tbs_val_release(rt->api, &v);
        return SIG_OK;
    }
    default:
        tbs_runtime_error(rt, n->line, "not a statement");
        return SIG_ERROR;
    }
}

int tbs_run(struct tat_api *api, struct tbs_arena *arena,
            struct tbs_node *program, int script_argc, char **script_argv,
            struct tbs_error *err)
{
    struct tbs_runtime rt;
    int i, s, ok = -1;

    err->set = 0;
    err->line = 1;
    err->msg = "";
    rt.api = api;
    rt.arena = arena;
    rt.globals.items = 0;
    rt.globals.count = 0;
    rt.globals.cap = 0;
    rt.local_scope = 0;
    rt.funcs = 0;
    rt.func_count = 0;
    rt.func_cap = 0;
    rt.rng = api->ticks() * 2654435761u + 0x9E3779B9u;
    if (rt.rng == 0)
        rt.rng = 0x1234567u;
    rt.call_depth = 0;
    rt.loop_depth = 0;
    rt.retval = tbs_val_none();
    rt.err.set = 0;
    rt.err.line = 1;
    rt.err.msg = "";

    /* Register top-level functions before execution so order does not matter. */
    if (program && (program->kind == N_BLOCK || program->kind == N_PROGRAM)) {
        for (i = 0; i < program->count; i++) {
            if (program->list[i]->kind == N_FN &&
                register_function(&rt, program->list[i]) != 0) {
                fill_line(&rt, program->list[i]->line);
                goto finish;
            }
        }
    }
    /* Special globals: args (array of strings) and argc. */
    {
        struct tbs_array *arr = tbs_array_new(api, script_argc);
        struct tbs_value av;
        if (!arr) {
            tbs_runtime_error(&rt, 1, "out of memory for args");
            goto finish;
        }
        for (i = 0; i < script_argc; i++) {
            const char *txt = (script_argv && script_argv[i]) ? script_argv[i] : "";
            struct tbs_str *str = tbs_str_new(api, txt, cstr_len(txt));
            if (!str) {
                tbs_val_release(api, &(struct tbs_value){ VT_ARR, { .a = arr } });
                tbs_runtime_error(&rt, 1, "out of memory for args");
                goto finish;
            }
            tbs_val_release(api, &arr->items[i]);
            arr->items[i] = tbs_val_str(str);
        }
        av = tbs_val_arr(arr);
        if (scope_put_owned(&rt, &rt.globals, "args", av) != 0 ||
            scope_put_owned(&rt, &rt.globals, "argc",
                            tbs_val_int(script_argc)) != 0)
            goto finish;
    }
    s = eval_block(&rt, program);
    if (s == SIG_ERROR)
        goto finish;
    if (s == SIG_RETURN) {
        tbs_runtime_error(&rt, 0, "return outside a function");
        goto finish;
    }
    if (s == SIG_BREAK || s == SIG_CONTINUE) {
        tbs_runtime_error(&rt, 0, "break or continue outside a loop");
        goto finish;
    }
    ok = 0;
finish:
    if (rt.globals.items)
        scope_clear(api, &rt.globals);
    tbs_val_release(api, &rt.retval);
    for (i = 0; i < rt.func_count; i++) {
        if (rt.funcs[i].params)
            api->free((void *)rt.funcs[i].params);
    }
    if (rt.funcs)
        api->free(rt.funcs);
    if (ok != 0) {
        err->set = 1;
        err->line = rt.err.line ? rt.err.line : 1u;
        err->msg = rt.err.msg ? rt.err.msg : "script failed";
    }
    return ok;
}
