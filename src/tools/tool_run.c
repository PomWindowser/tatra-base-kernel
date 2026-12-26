/*
 * tool_run.c - `run <script.tbs> [args...]` interpreter entry for Ring 3.
 *
 * Reads the script from the VFS, lexes and parses it into an arena-backed AST,
 * runs it, and reports any lexer/parser/runtime error with line number before
 * returning cleanly to the shell. The shell only loads run.tat when a real
 * compiled image is present; .tbs files are never compiled beforehand.
 *
 * Author: PomWindowser, 2026
 */
#include "tools_common.h"
#include "tbs.h"

static void print_u32(struct tat_api *api, unsigned int value)
{
    char buf[12];
    int n = 0;
    if (value == 0) {
        api->putchar('0');
        return;
    }
    while (value && n < 12) {
        buf[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (n--)
        api->putchar(buf[n]);
}

static void report_error(struct tat_api *api, const char *path,
                         const struct tbs_error *err)
{
    api->print("run: ");
    api->print(path);
    if (err->line) {
        api->putchar(':');
        print_u32(api, err->line);
    }
    api->print(": ");
    api->print(err->msg ? err->msg : "script error");
    api->putchar('\n');
}

static void arena_destroy(struct tat_api *api, struct tbs_arena *arena)
{
    struct tbs_arena_chunk *c = arena->head;
    while (c) {
        struct tbs_arena_chunk *next = c->next;
        api->free(c);
        c = next;
    }
    arena->head = 0;
}

int tool_main(struct tat_api *api, int argc, char **argv)
{
    const char *path;
    char *source = 0;
    unsigned int size;
    struct tbs_token *tokens = 0;
    int token_count = 0;
    struct tbs_arena arena;
    struct tbs_node *program;
    struct tbs_error err;
    int rc = 1;

    if (argc < 2 || !argv[1] || !argv[1][0]) {
        api->print("usage: run <script.tbs> [args...]\n");
        return 1;
    }
    path = argv[1];
    if (api->is_dir && api->is_dir(path)) {
        err.set = 1; err.line = 1; err.msg = "is a directory";
        report_error(api, path, &err);
        return 1;
    }
    if (api->exists && !api->exists(path)) {
        err.set = 1; err.line = 1; err.msg = "file not found";
        report_error(api, path, &err);
        return 1;
    }
    size = api->file_size(path);
    if (size >= TBS_SOURCE_MAX) {
        err.set = 1; err.line = 1; err.msg = "script is too large";
        report_error(api, path, &err);
        return 1;
    }
    source = (char *)api->alloc(size + 1u);
    if (!source) {
        err.set = 1; err.line = 1; err.msg = "out of memory reading script";
        report_error(api, path, &err);
        return 1;
    }
    if (size > 0 && api->read_file(path, source, size) != (int)size) {
        err.set = 1; err.line = 1; err.msg = "cannot read script";
        report_error(api, path, &err);
        goto done;
    }
    source[size] = '\0';

    if (tbs_lex(api, source, size, &tokens, &token_count, &err) != 0) {
        report_error(api, path, &err);
        goto done;
    }
    tbs_arena_init(&arena, api);
    program = tbs_parse(&arena, api, source, tokens, token_count, &err);
    if (tokens) {
        api->free(tokens);
        tokens = 0;
    }
    if (!program) {
        report_error(api, path, &err);
        arena_destroy(api, &arena);
        goto done;
    }
    if (tbs_run(api, &arena, program, argc - 2,
                argc > 2 ? argv + 2 : (char **)0, &err) != 0) {
        report_error(api, path, &err);
        arena_destroy(api, &arena);
        goto done;
    }
    arena_destroy(api, &arena);
    rc = 0;
done:
    if (tokens)
        api->free(tokens);
    if (source)
        api->free(source);
    return rc;
}
