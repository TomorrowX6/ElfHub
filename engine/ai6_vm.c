#include "ai6_vm.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static int fold_ascii(int c) { return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c; }
static int eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (fold_ascii((unsigned char)*a++) != fold_ascii((unsigned char)*b++)) return 0;
    }
    return *a == *b;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

void ai6_val_free(Ai6Value *val) {
    if (!val) return;
    free(val->str);
    val->str = NULL;
    val->number = 0;
}

Ai6Value ai6_val_int(int32_t n) {
    Ai6Value v = { n, NULL };
    return v;
}

Ai6Value ai6_val_str(const char *s) {
    Ai6Value v = { 0, xstrdup(s ? s : "") };
    return v;
}

Ai6Value ai6_val_dup(const Ai6Value *src) {
    if (!src) return ai6_val_int(0);
    if (src->str) return ai6_val_str(src->str);
    return ai6_val_int(src->number);
}

static int vm_set_error(Ai6Vm *v, const char *msg) {
    if (v) {
        snprintf(v->error, sizeof(v->error), "%.64s @0x%zx op=0x%02x: %.150s",
                 v->module >= 0 ? v->modules[v->module].name : "<none>",
                 v->instruction_ip, v->opcode, msg);
    }
    return -1;
}

static int vm_fail(Ai6Vm *v, const char *msg) {
    vm_set_error(v, msg);
    v->status = AI6_VM_ERROR;
    return -1;
}

Ai6Vm *ai6_vm_create(void) {
    Ai6Vm *v = (Ai6Vm *)calloc(1, sizeof(Ai6Vm));
    if (!v) return NULL;
    v->rng_state = (uint32_t)time(NULL) ^ (uint32_t)clock() ^ 0xA1600001u;
    v->module = -1;
    v->current_list = -1;
    v->byte_count = 4096;
    v->word_count = 300;
    v->gbyte_count = 6000;
    v->global_count[0] = 100;
    v->global_count[1] = 100;
    return v;
}

void ai6_vm_destroy(Ai6Vm *v) {
    if (!v) return;
    for (unsigned i = 0; i < v->module_count; i++) {
        free(v->modules[i].owned_buf);
        free(v->modules[i].boundaries);
    }
    for (unsigned i = 0; i < v->sp; i++) ai6_val_free(&v->stack[i]);
    for (unsigned i = 0; i < v->depth; i++) {
        for (unsigned j = 0; j < v->frames[i].argc; j++) ai6_val_free(&v->frames[i].args[j]);
    }
    for (int g = 0; g < 2; g++) {
        for (unsigned i = 0; i < AI6_VM_GLOBALS_CAP; i++) ai6_val_free(&v->globals[g][i]);
    }
    free(v);
}

int ai6_vm_push(Ai6Vm *v, Ai6Value val) {
    if (v->sp >= AI6_VM_STACK_CAP) { ai6_val_free(&val); return vm_fail(v, "stack overflow"); }
    v->stack[v->sp++] = val;
    return 0;
}

int ai6_vm_push_int(Ai6Vm *v, int32_t n) { return ai6_vm_push(v, ai6_val_int(n)); }
int ai6_vm_push_str(Ai6Vm *v, const char *s) { return ai6_vm_push(v, ai6_val_str(s)); }

int ai6_vm_pop(Ai6Vm *v, Ai6Value *out) {
    if (v->sp == 0) {
        /* Match AI6WIN.exe (0x472f60): empty-stack pop returns default 0 instead of crashing
         * (e.g., original Biniku area4.mes @0x5897 has a missing RHS constant before EQ/AND). */
        *out = ai6_val_int(0);
        return 0;
    }
    *out = v->stack[--v->sp];
    v->stack[v->sp].str = NULL;
    v->stack[v->sp].number = 0;
    return 0;
}

int ai6_vm_pop_int(Ai6Vm *v, int32_t *out) {
    Ai6Value val;
    if (ai6_vm_pop(v, &val) != 0) return -1;
    if (val.str) {
        /* Be tolerant if a script pops an empty/numeric string, otherwise use 0 */
        int32_t n = (int32_t)atoi(val.str);
        ai6_val_free(&val);
        *out = n;
        return 0;
    }
    *out = val.number;
    return 0;
}

static int valid_op(unsigned op) {
    return op <= 0x1d || (op >= 0x32 && op <= 0x43) || op >= 0xfa;
}

int ai6_vm_find_module(const Ai6Vm *v, const char *name) {
    if (!v || !name) return -1;
    for (unsigned i = 0; i < v->module_count; i++) {
        if (eq_ci(v->modules[i].name, name)) return (int)i;
    }
    return -1;
}

int ai6_vm_add_module(Ai6Vm *v, const char *name, const uint8_t *buf, size_t size) {
    if (!v) return -1;
    int existing = ai6_vm_find_module(v, name);
    if (existing >= 0) return existing;
    if (!name || !buf || size < 4 || v->module_count >= AI6_VM_MAX_MODULES) {
        return vm_set_error(v, "invalid module");
    }
    uint32_t ckpt_cnt = le32(buf);
    uint64_t base = 4ULL + (uint64_t)ckpt_cnt * 4ULL;
    if (base > size) return vm_set_error(v, "invalid checkpoint table");

    uint8_t *owned = (uint8_t *)malloc(size + 1);
    if (!owned) return vm_set_error(v, "oom");
    memcpy(owned, buf, size);
    owned[size] = 0;

    const uint8_t *code = owned + base;
    size_t code_sz = size - (size_t)base;
    uint8_t *marks = (uint8_t *)calloc(code_sz + 1, 1);
    if (!marks) { free(owned); return vm_set_error(v, "oom"); }

    size_t p = 0;
    while (p < code_sz) {
        marks[p] = 1;
        unsigned op = code[p++];
        if (!valid_op(op)) goto bad;
        if (op == 0x0a || op == 0x0b || op == 0x33) {
            const uint8_t *end = (const uint8_t *)memchr(code + p, 0, code_sz - p);
            if (!end) goto bad;
            p = (size_t)(end - code) + 1;
        } else if (op == 0x14 || op == 0x15 || op == 0x16 || op == 0x19 || op == 0x1a || op == 0x32) {
            p += 4;
        } else if (op == 0x1b) {
            p += 1;
        }
        if (p > code_sz) goto bad;
    }
    marks[code_sz] = 1;

    unsigned id = v->module_count++;
    Ai6Module *m = &v->modules[id];
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->owned_buf = owned;
    m->owned_size = size;
    m->checkpoints = owned + 4;
    m->checkpoint_count = ckpt_cnt;
    m->code = code;
    m->code_size = code_sz;
    m->boundaries = marks;
    v->error[0] = 0;
    return (int)id;

bad:
    free(owned);
    free(marks);
    return vm_set_error(v, "malformed bytecode");
}

int ai6_vm_checkpoint_offset(const Ai6Vm *v, int module_id, uint32_t ckpt, size_t *out_ip) {
    if (!v || module_id < 0 || (unsigned)module_id >= v->module_count || !out_ip) return -1;
    const Ai6Module *m = &v->modules[module_id];
    if (ckpt >= m->checkpoint_count) return -1;
    uint32_t ip = le32(m->checkpoints + (size_t)ckpt * 4u);
    if (ip >= m->code_size || !m->boundaries[ip]) return -1;
    *out_ip = ip;
    return 0;
}

static void clear_stack(Ai6Vm *v) {
    while (v->sp > 0) ai6_val_free(&v->stack[--v->sp]);
}

static void pop_frames_to(Ai6Vm *v, unsigned target_depth) {
    while (v->depth > target_depth) {
        Ai6CallFrame *f = &v->frames[--v->depth];
        for (unsigned j = 0; j < f->argc; j++) ai6_val_free(&f->args[j]);
        f->argc = 0;
    }
}

int ai6_vm_switch(Ai6Vm *v, int module_id) {
    if (module_id < 0 || (unsigned)module_id >= v->module_count) return vm_fail(v, "module out of range");
    unsigned base_depth = v->script_depth ? v->scripts[v->script_depth - 1].depth : 0;
    pop_frames_to(v, base_depth);
    clear_stack(v);
    v->module = module_id;
    v->ip = 0;
    v->status = AI6_VM_READY;
    v->error[0] = 0;
    return 0;
}

int ai6_vm_start(Ai6Vm *v, int module_id) {
    v->script_depth = 0;
    v->list_count = 0;
    v->current_list = -1;
    return ai6_vm_switch(v, module_id);
}

int ai6_vm_call_module(Ai6Vm *v, int module_id) {
    if (module_id < 0 || (unsigned)module_id >= v->module_count || v->script_depth >= AI6_VM_MAX_SCRIPTS) {
        return vm_fail(v, "script call depth/range");
    }
    unsigned slot = v->script_depth++;
    v->scripts[slot].module = v->module;
    v->scripts[slot].ip = v->ip;
    v->scripts[slot].depth = v->depth;
    return ai6_vm_switch(v, module_id);
}

static void return_script(Ai6Vm *v) {
    unsigned slot = --v->script_depth;
    pop_frames_to(v, v->scripts[slot].depth);
    clear_stack(v);
    v->module = v->scripts[slot].module;
    v->ip = v->scripts[slot].ip;
    v->status = AI6_VM_READY;
}

int ai6_vm_resume(Ai6Vm *v) {
    if (v->status != AI6_VM_SYSCALL && v->status != AI6_VM_TEXT &&
        v->status != AI6_VM_YIELD && v->status != AI6_VM_BUDGET) {
        return -1;
    }
    v->status = AI6_VM_READY;
    return 0;
}

int ai6_vm_jump(Ai6Vm *v, uint32_t target) {
    if (v->module < 0) return vm_fail(v, "no module");
    const Ai6Module *m = &v->modules[v->module];
    if (target > m->code_size || !m->boundaries[target]) return vm_fail(v, "bad jump target");
    v->ip = target;
    return 0;
}

static void return_frame(Ai6Vm *v) {
    unsigned base_depth = v->script_depth ? v->scripts[v->script_depth - 1].depth : 0;
    if (v->depth == base_depth) {
        if (v->script_depth) return_script(v);
        else v->status = AI6_VM_DONE;
        return;
    }
    Ai6CallFrame *f = &v->frames[--v->depth];
    for (unsigned j = 0; j < f->argc; j++) ai6_val_free(&f->args[j]);
    f->argc = 0;
    v->module = f->module;
    v->ip = f->ip;
}

int ai6_vm_list_clear(Ai6Vm *v, int32_t group_id) {
    unsigned i = 0;
    while (i < v->list_count && v->lists[i].id != group_id) i++;
    if (i == AI6_VM_MAX_LISTS) {
        /* Evict oldest list group instead of failing long sessions with >64 distinct choice IDs */
        memmove(&v->lists[0], &v->lists[1], (AI6_VM_MAX_LISTS - 1u) * sizeof(Ai6ListGroup));
        i = AI6_VM_MAX_LISTS - 1u;
    } else if (i == v->list_count) {
        v->list_count++;
    }
    v->lists[i].id = group_id;
    v->lists[i].count = 0;
    v->current_list = (int)i;
    return 0;
}

Ai6ListGroup *ai6_vm_list_find(Ai6Vm *v, int32_t group_id) {
    for (unsigned i = 0; i < v->list_count; i++) {
        if (v->lists[i].id == group_id) return &v->lists[i];
    }
    return NULL;
}

static int exec_binary(Ai6Vm *v, unsigned op) {
    Ai6Value b, a;
    if (ai6_vm_pop(v, &b) != 0) return -1;
    if (ai6_vm_pop(v, &a) != 0) { ai6_val_free(&b); return -1; }

    if (op == 0x42 || op == 0x43) {
        int eq;
        if (a.str && b.str) eq = (strcmp(a.str, b.str) == 0);
        else if (!a.str && !b.str) eq = (a.number == b.number);
        else eq = 0;
        ai6_val_free(&a);
        ai6_val_free(&b);
        return ai6_vm_push_int(v, op == 0x42 ? eq : !eq);
    }
    if (op == 0x34 && (a.str || b.str)) {
        /* String concatenation (format integer operands cleanly) */
        char num_a[32], num_b[32];
        const char *sa = a.str;
        const char *sb = b.str;
        if (!sa) { snprintf(num_a, sizeof(num_a), "%d", a.number); sa = num_a; }
        if (!sb) { snprintf(num_b, sizeof(num_b), "%d", b.number); sb = num_b; }
        size_t la = strlen(sa), lb = strlen(sb);
        char *cat = (char *)malloc(la + lb + 1);
        if (!cat) { ai6_val_free(&a); ai6_val_free(&b); return vm_fail(v, "oom"); }
        memcpy(cat, sa, la);
        memcpy(cat + la, sb, lb + 1);
        ai6_val_free(&a);
        ai6_val_free(&b);
        Ai6Value res = { 0, cat };
        return ai6_vm_push(v, res);
    }

    int32_t x = a.number, y = b.number, r = 0;
    ai6_val_free(&a);
    ai6_val_free(&b);

    switch (op) {
    case 0x34: r = (int32_t)((uint32_t)x + (uint32_t)y); break;
    case 0x35: r = (int32_t)((uint32_t)x - (uint32_t)y); break;
    case 0x36: r = (int32_t)((uint32_t)x * (uint32_t)y); break;
    case 0x37: case 0x38:
        if (y == 0) r = 0;
        else if (x == INT32_MIN && y == -1) r = (op == 0x37) ? INT32_MIN : 0;
        else r = (op == 0x37) ? (x / y) : (x % y);
        break;
    case 0x3a: r = (x && y) ? 1 : 0; break;
    case 0x3b: r = (x || y) ? 1 : 0; break;
    case 0x3c: r = x & y; break;
    case 0x3d: r = x | y; break;
    case 0x3e: r = (x < y) ? 1 : 0; break;
    case 0x3f: r = (x > y) ? 1 : 0; break;
    case 0x40: r = (x <= y) ? 1 : 0; break;
    case 0x41: r = (x >= y) ? 1 : 0; break;
    default: return vm_fail(v, "unsupported binary op");
    }
    return ai6_vm_push_int(v, r);
}

Ai6VmStatus ai6_vm_run(Ai6Vm *v, unsigned budget) {
    if (v->status != AI6_VM_READY) return v->status;
    if (v->module < 0) { vm_fail(v, "no active module"); return v->status; }

    for (unsigned tick = 0; tick < budget && v->status == AI6_VM_READY; tick++) {
        const Ai6Module *m = &v->modules[v->module];
        if (v->ip == m->code_size) { return_frame(v); continue; }
        if (v->ip > m->code_size || !m->boundaries[v->ip]) { vm_fail(v, "invalid ip"); break; }

        v->instruction_ip = v->ip;
        unsigned op = v->opcode = m->code[v->ip++];
        v->instructions++;

        uint32_t target = 0;
        if (op == 0x14 || op == 0x15 || op == 0x16 || op == 0x19 || op == 0x1a || op == 0x32) {
            target = be32(m->code + v->ip);
            v->ip += 4;
        }

        int32_t idx = 0;
        Ai6Value val;

        switch (op) {
        case 0x00: {
            /* Match AI6WIN.exe: if inside a DEFLIB frame (e.g., bangai*.mes CALLLIB 23 ->
             * liblary.lib @0x1d1d END), unwind the library call frame preserving the return
             * value on the stack; otherwise end the current script cleanly. */
            unsigned base_depth = v->script_depth ? v->scripts[v->script_depth - 1].depth : 0;
            if (v->depth > base_depth) {
                return_frame(v);
            } else if (v->script_depth) {
                return_script(v);
            } else {
                clear_stack(v);
                v->status = AI6_VM_DONE;
            }
            break;
        }
        case 0x01:
            return_frame(v);
            break;
        case 0x32:
            ai6_vm_push_int(v, (int32_t)target);
            break;
        case 0x33: {
            const char *s = (const char *)(m->code + v->ip);
            v->ip += strlen(s) + 1;
            ai6_vm_push_str(v, s);
            break;
        }
        case 0x0a: case 0x0b:
            v->text_ptr = (const char *)(m->code + v->ip);
            v->text_len = strlen(v->text_ptr);
            v->ip += v->text_len + 1;
            v->status = AI6_VM_TEXT;
            break;
        case 0x1b: {
            uint8_t sub = m->code[v->ip++];
            if (sub == 0) {
                /* Newline: reset cursor X = box X (g0[42]), advance Y (g0[47]) by line height (g0[31]) */
                int32_t box_x = v->globals[0][42].str ? 0 : v->globals[0][42].number;
                int32_t cur_y = v->globals[0][47].str ? 0 : v->globals[0][47].number;
                int32_t lh    = v->globals[0][31].str ? 0 : v->globals[0][31].number;
                ai6_val_free(&v->globals[0][46]);
                v->globals[0][46].number = box_x;
                ai6_val_free(&v->globals[0][47]);
                v->globals[0][47].number = (int32_t)((uint32_t)cur_y + (uint32_t)lh);
            } else if (sub == 1) {
                /* Reset text cursor to top-left of message box (g0[42], g0[43]) */
                int32_t box_x = v->globals[0][42].str ? 0 : v->globals[0][42].number;
                int32_t box_y = v->globals[0][43].str ? 0 : v->globals[0][43].number;
                ai6_val_free(&v->globals[0][46]);
                v->globals[0][46].number = box_x;
                ai6_val_free(&v->globals[0][47]);
                v->globals[0][47].number = box_y;
            }
            break;
        }
        case 0x02: /* LOAD_BYTE */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || (unsigned)idx >= AI6_VM_BYTES_CAP) {
                ai6_vm_push_int(v, 0);
            } else {
                ai6_vm_push_int(v, v->bytes[idx]);
            }
            break;
        case 0x03: /* LOAD_WORD */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || (unsigned)idx >= AI6_VM_WORDS_CAP) {
                ai6_vm_push_int(v, 0);
            } else {
                ai6_vm_push_int(v, v->words[idx]);
            }
            break;
        case 0x04: case 0x05: { /* LOAD_G0 / LOAD_G1 */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || (unsigned)idx >= AI6_VM_GLOBALS_CAP) {
                ai6_vm_push_int(v, 0);
            } else {
                ai6_vm_push(v, ai6_val_dup(&v->globals[op - 4][idx]));
            }
            break;
        }
        case 0x06: { /* LOAD_ARG */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            unsigned base_depth = v->script_depth ? v->scripts[v->script_depth - 1].depth : 0;
            if (v->depth == base_depth || idx < 0 || (unsigned)idx >= v->frames[v->depth - 1].argc) {
                ai6_vm_push_int(v, 0);
                break;
            }
            ai6_vm_push(v, ai6_val_dup(&v->frames[v->depth - 1].args[idx]));
            break;
        }
        case 0x07: /* LOAD_GBYTE */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || (unsigned)idx >= AI6_VM_GBYTES_CAP) {
                ai6_vm_push_int(v, 0);
            } else {
                ai6_vm_push_int(v, v->gbytes[idx]);
            }
            break;
        case 0x08: /* LOAD_GWORD */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || (unsigned)idx >= AI6_VM_WORDS_CAP) {
                ai6_vm_push_int(v, 0);
            } else {
                ai6_vm_push_int(v, v->gwords[idx]);
            }
            break;
        case 0x09: /* LOAD_GDWORD */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || (unsigned)idx >= AI6_VM_WORDS_CAP) {
                ai6_vm_push_int(v, 0);
            } else {
                ai6_vm_push_int(v, (int32_t)v->gdwords[idx]);
            }
            break;
        case 0x0c: /* STORE_BYTE */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            if (idx >= 0 && (unsigned)idx < AI6_VM_BYTES_CAP) {
                v->bytes[idx] = (uint8_t)val.number;
                if ((unsigned)idx + 1u > v->byte_count) v->byte_count = (unsigned)idx + 1u;
            }
            ai6_val_free(&val);
            break;
        case 0x0d: /* STORE_WORD */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            if (idx >= 0 && (unsigned)idx < AI6_VM_WORDS_CAP) {
                v->words[idx] = (uint16_t)val.number;
                if ((unsigned)idx + 1u > v->word_count) v->word_count = (unsigned)idx + 1u;
            }
            ai6_val_free(&val);
            break;
        case 0x0e: case 0x0f: { /* STORE_G0 / STORE_G1 */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            if (idx >= 0 && (unsigned)idx < AI6_VM_GLOBALS_CAP) {
                unsigned gi = op - 0x0e;
                ai6_val_free(&v->globals[gi][idx]);
                v->globals[gi][idx] = val;
                if ((unsigned)idx + 1u > v->global_count[gi]) v->global_count[gi] = (unsigned)idx + 1u;
            } else {
                ai6_val_free(&val);
            }
            break;
        }
        case 0x10: { /* STORE_ARG */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            unsigned base_depth = v->script_depth ? v->scripts[v->script_depth - 1].depth : 0;
            if (v->depth > base_depth && idx >= 0 && (unsigned)idx < v->frames[v->depth - 1].argc) {
                ai6_val_free(&v->frames[v->depth - 1].args[idx]);
                v->frames[v->depth - 1].args[idx] = val;
            } else {
                ai6_val_free(&val);
            }
            break;
        }
        case 0x11: /* STORE_GBYTE */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            if (idx >= 0 && (unsigned)idx < AI6_VM_GBYTES_CAP) {
                v->gbytes[idx] = (uint8_t)val.number;
                if ((unsigned)idx + 1u > v->gbyte_count) v->gbyte_count = (unsigned)idx + 1u;
            }
            ai6_val_free(&val);
            break;
        case 0x12: /* STORE_GWORD */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            if (idx >= 0 && (unsigned)idx < AI6_VM_WORDS_CAP) {
                v->gwords[idx] = (uint16_t)val.number;
                if ((unsigned)idx + 1u > v->gword_count) v->gword_count = (unsigned)idx + 1u;
            }
            ai6_val_free(&val);
            break;
        case 0x13: /* STORE_GDWORD */
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop(v, &val) != 0) break;
            if (idx >= 0 && (unsigned)idx < AI6_VM_WORDS_CAP) {
                v->gdwords[idx] = (uint32_t)val.number;
                if ((unsigned)idx + 1u > v->gdword_count) v->gdword_count = (unsigned)idx + 1u;
            }
            ai6_val_free(&val);
            break;
        case 0x14: /* JZ */
            if (ai6_vm_pop_int(v, &idx) == 0 && idx == 0) ai6_vm_jump(v, target);
            break;
        case 0x15: /* JMP */
            ai6_vm_jump(v, target);
            break;
        case 0x16: { /* DEFLIB */
            int32_t argc = 0;
            if (ai6_vm_pop_int(v, &idx) != 0 || ai6_vm_pop_int(v, &argc) != 0) break;
            if (idx < 0 || idx >= AI6_VM_MAX_FUNCS || argc < 0 || argc > 64) { vm_fail(v, "bad deflib"); break; }
            size_t body = v->ip;
            if (ai6_vm_jump(v, target) != 0) break;
            v->functions[idx].module = v->module;
            v->functions[idx].ip = body;
            v->functions[idx].argc = (unsigned)argc;
            v->functions[idx].valid = 1;
            break;
        }
        case 0x17: { /* CALLLIB */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (idx < 0 || idx >= AI6_VM_MAX_FUNCS || !v->functions[idx].valid) { vm_fail(v, "unknown lib func"); break; }
            Ai6LibFunc *fn = &v->functions[idx];
            if (v->depth >= AI6_VM_MAX_FRAMES) { vm_fail(v, "call frame overflow"); break; }
            Ai6CallFrame *f = &v->frames[v->depth++];
            f->module = v->module;
            f->ip = v->ip;
            f->argc = fn->argc;
            for (unsigned i = 0; i < fn->argc; i++) ai6_vm_pop(v, &f->args[i]);
            v->module = fn->module;
            v->ip = fn->ip;
            break;
        }
        case 0x1a: { /* ADDLIST */
            if (ai6_vm_pop_int(v, &idx) != 0) break;
            if (v->current_list < 0 || (unsigned)v->current_list >= v->list_count) { vm_fail(v, "no active list"); break; }
            Ai6ListGroup *lg = &v->lists[v->current_list];
            if (lg->count >= AI6_VM_MAX_LIST_ITEMS) { vm_fail(v, "list overflow"); break; }
            size_t body = v->ip;
            if (ai6_vm_jump(v, target) != 0) break;
            lg->items[lg->count].module = v->module;
            lg->items[lg->count].ip = body;
            lg->items[lg->count].value = idx;
            lg->count++;
            break;
        }
        case 0x19: /* CKPT: set g0[48] = checkpoint_id and notify save checkpoint */
            ai6_val_free(&v->globals[0][48]);
            v->globals[0][48] = ai6_val_int((int32_t)target);
            if (ai6_vm_push_int(v, 11) == 0) {
                v->syscall_id = 28;
                v->status = AI6_VM_SYSCALL;
            }
            break;
        case 0x18: /* SYSCALL */
            if (ai6_vm_pop_int(v, &v->syscall_id) == 0) v->status = AI6_VM_SYSCALL;
            break;
        case 0x39: { /* RAND */
            int32_t bound = 0;
            if (ai6_vm_pop_int(v, &bound) != 0) break;
            if (bound <= 0) { ai6_vm_push_int(v, 0); break; }
            v->rng_state = v->rng_state * 214013u + 2531011u;
            int32_t r = (int32_t)((v->rng_state >> 16) & 32767u) % bound;
            ai6_vm_push_int(v, r);
            break;
        }
        case 0x34: case 0x35: case 0x36: case 0x37: case 0x38:
        case 0x3a: case 0x3b: case 0x3c: case 0x3d:
        case 0x3e: case 0x3f: case 0x40: case 0x41: case 0x42: case 0x43:
            exec_binary(v, op);
            break;
        case 0xfe: /* AI6WIN.exe 0x473550: pops 3 arguments */
            for (int k = 0; k < 3 && v->sp > 0; k++) {
                Ai6Value tmp;
                if (ai6_vm_pop(v, &tmp) == 0) ai6_val_free(&tmp);
            }
            break;
        case 0xff: /* AI6WIN.exe 0x473710: pops 1 argument */
            if (v->sp > 0) {
                Ai6Value tmp;
                if (ai6_vm_pop(v, &tmp) == 0) ai6_val_free(&tmp);
            }
            break;
        case 0x1c:
        case 0x1d:
        case 0xfa: case 0xfb: case 0xfc: case 0xfd:
            /* Marker / NOP opcodes */
            break;
        default:
            /* Ignore rare unhandled opcodes gracefully instead of crashing scripts */
            break;
        }
    }

    if (v->status == AI6_VM_READY) v->status = AI6_VM_BUDGET;
    return v->status;
}
