/*
 * lib/acpi/aml.c - A small AML interpreter. See aml.h.
 *
 * The bytecode is run where it lies: there is no parse tree. A method is a
 * pointer into its table; running it walks its bytes. Every allocation has
 * a header; temporary ones are chained and freed by aml_release(), and the
 * storage that a named object gives up is chained there too, so values
 * that still point at it stay good until then.
 *
 * A value's PERSIST flag marks storage that belongs to the namespace (a
 * named object's value, a stored package's items): storing into it copies
 * into lasting memory. Everything else is temporary and may point into
 * lasting storage without owning it.
 */
#include "lib/acpi/aml.h"

#include "lib/string.h"

#define PERSIST 0x01

#define MAX_SEGMENTS 16
#define MAX_DEPTH    16 /* methods calling methods: each takes some kernel stack */
/* While iterations and time slept, for each table load or outside call, all
 * loops and methods together: nested loops cannot multiply them. */
#define MAX_LOOPS    200000 /* against firmware that never ends */
#define MAX_SLEEP_MS 5000
/* Terms and statements inside one another, all methods together: each level
 * takes a few hundred bytes of stack, so this keeps a crafted table that
 * nests thousands deep from running off the kernel stack. */
#define MAX_NESTING    64
#define MAX_ARGS       7
#define MAX_LOCALS     8
#define PATH_SEPARATOR '.'

enum ref_kind {
    REF_NODE, /* a named object */
    REF_SLOT, /* a value: a local, an argument, a package's item */
    REF_BYTE, /* a byte of a buffer or string: slot, index */
};

enum node_kind {
    N_SCOPE,
    N_DEVICE,
    N_PROCESSOR,
    N_POWER,
    N_THERMAL,
    N_NAME,
    N_METHOD,
    N_REGION,
    N_FIELD,
    N_INDEX_FIELD,
    N_BANK_FIELD,
    N_BUFFER_FIELD,
    N_MUTEX,
    N_EVENT,
    N_ALIAS,
};

struct frame;
typedef bool (*native_method)(struct frame *frame, struct aml_value *result);

struct aml_node {
    uint32_t name;
    uint8_t kind;
    struct aml_node *parent, *child, *next;
    struct aml_value value; /* N_NAME */
    union {
        struct {
            const uint8_t *code;
            uint32_t length;
            uint8_t args;
            native_method native;
        } method;
        struct {
            uint8_t space;
            bool pci_known;
            uint32_t pci;
            uint64_t offset, length;
        } region;
        struct {
            struct aml_node *region; /* N_FIELD, N_BANK_FIELD; N_INDEX_FIELD: the index */
            struct aml_node *data;   /* N_INDEX_FIELD: the data; N_BANK_FIELD: the bank */
            uint64_t bank_value;
            uint32_t bit_offset, bit_length;
            uint8_t flags; /* access type, lock, update rule */
        } field;
        struct {
            struct aml_value *buffer; /* NULL once the buffer is gone */
            uint32_t bit_offset, bit_length;
        } buffer_field;
        struct aml_node *alias;
    };
    /* A buffer field over temporary storage: in the list that
     * aml_release() goes through, to forget the storage. */
    bool listed;
    struct aml_node *next_temporary;
};

struct frame {
    struct aml_value args[MAX_ARGS];
    struct aml_value locals[MAX_LOCALS];
    struct aml_value result;
    bool in_method;
};

struct ctx {
    const uint8_t *p, *end;
    struct aml_node *scope;
    struct frame *frame;
};

enum status { S_OK, S_RETURN, S_BREAK, S_CONTINUE, S_ERROR };

struct block {
    struct block *next;
    uint64_t pad; /* keeps what follows 16-byte aligned */
};

static const struct aml_host *host;
static struct aml_node *root;
static struct block *temporaries;
static struct aml_node *temporary_fields;
static size_t node_count;
static uint64_t ones = ~(uint64_t)0; /* 32 bits for DSDTs before revision 2 */
static unsigned int depth;
static unsigned int nesting;
static uint32_t loops_left;
static uint32_t sleep_left_ms;

/* A new budget, at a table load or a call from outside. */
static void new_budget(void)
{
    loops_left = MAX_LOOPS;
    sleep_left_ms = MAX_SLEEP_MS;
}

static bool to_integer(const struct aml_value *v, uint64_t *out);

/* ---- Memory ------------------------------------------------------------- */

static void *allocate(size_t size, bool lasting)
{
    struct block *b = host->alloc(sizeof *b + (size ? size : 1));
    if (b == NULL) {
        return NULL;
    }
    memset(b, 0, sizeof *b + (size ? size : 1));
    if (!lasting) {
        b->next = temporaries;
        temporaries = b;
    }
    return b + 1;
}

/* Lasting storage that is no longer wanted: freed at aml_release(). */
static void retire(void *pointer)
{
    if (pointer != NULL) {
        struct block *b = (struct block *)pointer - 1;
        b->next = temporaries;
        temporaries = b;
    }
}

static void retire_value(struct aml_value *v)
{
    if (!(v->flags & PERSIST)) {
        return;
    }
    if (v->type == AML_STRING || v->type == AML_BUFFER) {
        retire(v->bytes);
    } else if (v->type == AML_PACKAGE) {
        for (uint32_t i = 0; i < v->length; i++) {
            retire_value(&v->items[i]);
        }
        retire(v->items);
    }
}

static bool copy_value(struct aml_value *dst, const struct aml_value *src, bool lasting)
{
    struct aml_value v = *src;
    v.flags = lasting ? PERSIST : 0;
    if (src->type == AML_STRING || src->type == AML_BUFFER) {
        const size_t size = src->length + (src->type == AML_STRING ? 1 : 0);
        v.bytes = allocate(size, lasting);
        if (v.bytes == NULL) {
            return false;
        }
        if (src->length != 0) {
            memcpy(v.bytes, src->bytes, src->length);
        }
    } else if (src->type == AML_PACKAGE) {
        v.items = allocate(sizeof *v.items * src->length, lasting);
        if (v.items == NULL) {
            return false;
        }
        for (uint32_t i = 0; i < src->length; i++) {
            if (!copy_value(&v.items[i], &src->items[i], lasting)) {
                return false;
            }
        }
    }
    *dst = v;
    return true;
}

/* Put `v` in `slot`, as lasting storage if the slot is. */
static bool assign(struct aml_value *slot, const struct aml_value *v)
{
    const bool lasting = (slot->flags & PERSIST) != 0;
    struct aml_value old = *slot;
    if (!copy_value(slot, v, lasting)) {
        return false;
    }
    retire_value(&old);
    return true;
}

/* A temporary view of `src`, sharing its storage. */
static void alias(struct aml_value *dst, const struct aml_value *src)
{
    *dst = *src;
    dst->flags = 0;
}

static void make_integer(struct aml_value *v, uint64_t n)
{
    memset(v, 0, sizeof *v);
    v->type = AML_INTEGER;
    v->integer = n & ones;
}

static bool make_bytes(struct aml_value *v, uint8_t type, const void *bytes, size_t length)
{
    memset(v, 0, sizeof *v);
    v->type = type;
    v->length = (uint32_t)length;
    v->bytes = allocate(length + 1, false);
    if (v->bytes == NULL) {
        return false;
    }
    if (bytes != NULL && length != 0) {
        memcpy(v->bytes, bytes, length);
    }
    return true;
}

void aml_release(void)
{
    for (struct aml_node *n = temporary_fields; n != NULL; n = n->next_temporary) {
        if (n->kind == N_BUFFER_FIELD) {
            n->buffer_field.buffer = NULL;
        }
        n->listed = false;
    }
    temporary_fields = NULL;
    while (temporaries != NULL) {
        struct block *b = temporaries;
        temporaries = b->next;
        host->free(b);
    }
}

/* ---- The namespace ------------------------------------------------------ */

static uint32_t seg(const char name[4])
{
    return (uint32_t)(uint8_t)name[0] | (uint32_t)(uint8_t)name[1] << 8 |
           (uint32_t)(uint8_t)name[2] << 16 | (uint32_t)(uint8_t)name[3] << 24;
}

static struct aml_node *child_named(struct aml_node *scope, uint32_t name)
{
    for (struct aml_node *n = scope->child; n != NULL; n = n->next) {
        if (n->name == name) {
            return n;
        }
    }
    return NULL;
}

static struct aml_node *new_node(struct aml_node *scope, uint32_t name, uint8_t kind)
{
    struct aml_node *n = child_named(scope, name);
    if (n != NULL) {
        /* Defined again (a method's Name, run twice; an SSDT's Scope). */
        if (kind != N_SCOPE) {
            if (n->kind == N_NAME) {
                retire_value(&n->value);
                memset(&n->value, 0, sizeof n->value);
            }
            n->kind = kind;
        }
        return n;
    }
    n = allocate(sizeof *n, true);
    if (n == NULL) {
        return NULL;
    }
    n->name = name;
    n->kind = kind;
    n->parent = scope;
    n->value.flags = PERSIST;
    /* At the end, so that namespace order is definition order. */
    struct aml_node **link = &scope->child;
    while (*link != NULL) {
        link = &(*link)->next;
    }
    *link = n;
    node_count++;
    return n;
}

static struct aml_node *resolve_alias(struct aml_node *n)
{
    for (int i = 0; n != NULL && n->kind == N_ALIAS && i < 8; i++) {
        n = n->alias;
    }
    return n;
}

struct name {
    bool absolute;
    uint8_t up; /* ^ prefixes */
    uint8_t count;
    uint32_t segs[MAX_SEGMENTS];
};

static struct aml_node *lookup(struct aml_node *scope, const struct name *name)
{
    if (name->count == 0) {
        return name->absolute ? root : NULL;
    }
    struct aml_node *start = name->absolute ? root : scope;
    for (unsigned int i = 0; i < name->up && start != NULL; i++) {
        start = start->parent;
    }
    if (start == NULL) {
        return NULL;
    }
    if (!name->absolute && name->up == 0 && name->count == 1) {
        /* One segment: this scope, then each one above it. */
        for (struct aml_node *s = start; s != NULL; s = s->parent) {
            struct aml_node *n = child_named(s, name->segs[0]);
            if (n != NULL) {
                return resolve_alias(n);
            }
        }
        return NULL;
    }
    struct aml_node *n = start;
    for (unsigned int i = 0; i < name->count && n != NULL; i++) {
        n = resolve_alias(child_named(n, name->segs[i]));
    }
    return n;
}

/* The scope a definition of `name` goes in; its last segment in *last. */
static struct aml_node *definition_scope(struct aml_node *scope, const struct name *name,
                                         uint32_t *last)
{
    if (name->count == 0) {
        return NULL;
    }
    struct name parent = *name;
    parent.count--;
    *last = name->segs[name->count - 1];
    if (parent.count == 0) {
        struct aml_node *s = name->absolute ? root : scope;
        for (unsigned int i = 0; i < name->up && s != NULL; i++) {
            s = s->parent;
        }
        return s;
    }
    return lookup(scope, &parent);
}

size_t aml_node_count(void)
{
    return node_count;
}

static bool parse_text_path(const char *path, struct name *out)
{
    memset(out, 0, sizeof *out);
    if (*path == '\\') {
        out->absolute = true;
        path++;
    }
    while (*path == '^') {
        out->up++;
        path++;
    }
    while (*path != '\0') {
        if (out->count == MAX_SEGMENTS) {
            return false;
        }
        char s[4] = {'_', '_', '_', '_'};
        for (int i = 0; i < 4 && *path != '\0' && *path != PATH_SEPARATOR; i++) {
            s[i] = *path++;
        }
        out->segs[out->count++] = seg(s);
        if (*path == PATH_SEPARATOR) {
            path++;
        } else if (*path != '\0') {
            return false;
        }
    }
    return true;
}

/* Paths from AML (DerefOf of a string): searched as AML names are. */
static struct aml_node *find_searching(struct aml_node *scope, const char *path)
{
    struct name name;
    if (root == NULL || !parse_text_path(path, &name)) {
        return NULL;
    }
    return lookup(scope != NULL ? scope : root, &name);
}

/* Paths from outside: relative ones are not searched for above. */
struct aml_node *aml_find(struct aml_node *scope, const char *path)
{
    struct name name;
    if (root == NULL || !parse_text_path(path, &name)) {
        return NULL;
    }
    if (name.absolute || name.up != 0) {
        return lookup(root, &name);
    }
    struct aml_node *n = scope != NULL ? scope : root;
    for (unsigned int i = 0; i < name.count && n != NULL; i++) {
        n = resolve_alias(child_named(n, name.segs[i]));
    }
    return n;
}

bool aml_integer(const struct aml_value *v, uint64_t *out)
{
    return to_integer(v, out);
}

void aml_path(const struct aml_node *node, char *out, size_t size)
{
    const struct aml_node *chain[MAX_SEGMENTS];
    size_t count = 0;
    for (const struct aml_node *n = node; n != NULL && n != root && count < MAX_SEGMENTS;
         n = n->parent) {
        chain[count++] = n;
    }
    size_t at = 0;
    if (size == 0) {
        return;
    }
    if (at + 1 < size) {
        out[at++] = '\\';
    }
    while (count > 0) {
        const uint32_t name = chain[--count]->name;
        for (int i = 0; i < 4 && at + 1 < size; i++) {
            out[at++] = (char)(name >> (8 * i));
        }
        if (count > 0 && at + 1 < size) {
            out[at++] = PATH_SEPARATOR;
        }
    }
    out[at] = '\0';
}

/* ---- Reading the bytecode ----------------------------------------------- */

static bool more(const struct ctx *c, size_t n)
{
    return (size_t)(c->end - c->p) >= n;
}

static bool byte(struct ctx *c, uint8_t *out)
{
    if (!more(c, 1)) {
        return false;
    }
    *out = *c->p++;
    return true;
}

static bool little(struct ctx *c, unsigned int n, uint64_t *out)
{
    if (!more(c, n)) {
        return false;
    }
    uint64_t v = 0;
    for (unsigned int i = 0; i < n; i++) {
        v |= (uint64_t)c->p[i] << (8 * i);
    }
    c->p += n;
    *out = v;
    return true;
}

/* A PkgLength's value. */
static bool length_value(struct ctx *c, uint64_t *out)
{
    uint8_t lead;
    if (!byte(c, &lead)) {
        return false;
    }
    const unsigned int extra = lead >> 6;
    uint64_t length = extra == 0 ? (lead & 0x3f) : (lead & 0x0f);
    for (unsigned int i = 0; i < extra; i++) {
        uint8_t b;
        if (!byte(c, &b)) {
            return false;
        }
        length |= (uint64_t)b << (4 + 8 * i);
    }
    *out = length;
    return true;
}

/* A PkgLength: where the package that starts at it ends. */
static bool package_end(struct ctx *c, const uint8_t **end)
{
    const uint8_t *start = c->p;
    uint64_t length;
    if (!length_value(c, &length)) {
        return false;
    }
    if (length > (uint64_t)(c->end - start)) {
        return false;
    }
    *end = start + length;
    return true;
}

static bool lead_name_char(uint8_t b)
{
    return (b >= 'A' && b <= 'Z') || b == '_' || b == '\\' || b == '^' || b == 0x2e || b == 0x2f;
}

static bool parse_name(struct ctx *c, struct name *out)
{
    memset(out, 0, sizeof *out);
    if (more(c, 1) && *c->p == '\\') {
        out->absolute = true;
        c->p++;
    }
    while (more(c, 1) && *c->p == '^') {
        out->up++;
        c->p++;
    }
    uint8_t count = 1;
    uint8_t b;
    if (!more(c, 1)) {
        return false;
    }
    b = *c->p;
    if (b == 0x00) {
        c->p++;
        return true;
    }
    if (b == 0x2e) {
        c->p++;
        count = 2;
    } else if (b == 0x2f) {
        c->p++;
        if (!byte(c, &count)) {
            return false;
        }
    }
    if (count > MAX_SEGMENTS || !more(c, 4u * count)) {
        return false;
    }
    for (uint8_t i = 0; i < count; i++) {
        out->segs[i] = seg((const char *)c->p);
        c->p += 4;
    }
    out->count = count;
    return true;
}

/* ---- Conversions -------------------------------------------------------- */

static struct aml_node *find_searching(struct aml_node *scope, const char *path);
static bool to_integer(const struct aml_value *v, uint64_t *out);
static bool read_node(struct aml_node *n, struct aml_value *out);
static bool deref(const struct aml_value *ref, struct aml_value *out);

static bool to_integer(const struct aml_value *v, uint64_t *out)
{
    switch (v->type) {
    case AML_INTEGER:
        *out = v->integer;
        return true;
    case AML_BUFFER: {
        uint64_t n = 0;
        const uint32_t bytes = v->length < 8 ? v->length : 8;
        for (uint32_t i = 0; i < bytes; i++) {
            n |= (uint64_t)v->bytes[i] << (8 * i);
        }
        *out = n & ones;
        return true;
    }
    case AML_STRING: { /* implicitly: hexadecimal */
        uint64_t n = 0;
        const char *s = (const char *)v->bytes;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            s += 2;
        }
        for (; *s != '\0'; s++) {
            unsigned int d;
            if (*s >= '0' && *s <= '9') {
                d = (unsigned int)(*s - '0');
            } else if (*s >= 'a' && *s <= 'f') {
                d = (unsigned int)(*s - 'a' + 10);
            } else if (*s >= 'A' && *s <= 'F') {
                d = (unsigned int)(*s - 'A' + 10);
            } else {
                break;
            }
            n = n * 16 + d;
        }
        *out = n & ones;
        return true;
    }
    case AML_REFERENCE: {
        struct aml_value target;
        return deref(v, &target) && target.type != AML_REFERENCE && to_integer(&target, out);
    }
    default:
        return false;
    }
}

static unsigned int integer_bytes(void)
{
    return ones == 0xffffffffu ? 4 : 8;
}

static bool to_buffer(const struct aml_value *v, struct aml_value *out)
{
    switch (v->type) {
    case AML_BUFFER:
        alias(out, v);
        return true;
    case AML_STRING:
        return make_bytes(out, AML_BUFFER, v->bytes, v->length + 1u);
    case AML_INTEGER: {
        uint8_t b[8];
        for (int i = 0; i < 8; i++) {
            b[i] = (uint8_t)(v->integer >> (8 * i));
        }
        return make_bytes(out, AML_BUFFER, b, integer_bytes());
    }
    default:
        return false;
    }
}

static const char HEX[] = "0123456789ABCDEF";

static bool to_string(const struct aml_value *v, struct aml_value *out)
{
    switch (v->type) {
    case AML_STRING:
        alias(out, v);
        return true;
    case AML_INTEGER: {
        char s[16];
        const unsigned int digits = integer_bytes() * 2;
        for (unsigned int i = 0; i < digits; i++) {
            s[i] = HEX[(v->integer >> (4 * (digits - 1 - i))) & 0xf];
        }
        return make_bytes(out, AML_STRING, s, digits);
    }
    case AML_BUFFER: { /* "xx,xx,..." as ToHexString does */
        if (!make_bytes(out, AML_STRING, NULL, v->length ? v->length * 3u - 1 : 0)) {
            return false;
        }
        for (uint32_t i = 0; i < v->length; i++) {
            out->bytes[i * 3] = (uint8_t)HEX[v->bytes[i] >> 4];
            out->bytes[i * 3 + 1] = (uint8_t)HEX[v->bytes[i] & 0xf];
            if (i + 1 < v->length) {
                out->bytes[i * 3 + 2] = ',';
            }
        }
        return true;
    }
    default:
        return false;
    }
}

/* ---- Fields --------------------------------------------------------------- */

static bool write_node(struct aml_node *n, const struct aml_value *v);
static bool call_method(struct aml_node *method, const struct aml_value *args, size_t argc,
                        struct aml_value *result);

static bool eval_node_integer(struct aml_node *scope, const char *name, uint64_t *out)
{
    struct aml_node *n = child_named(scope, seg(name));
    struct aml_value v;
    if (n == NULL) {
        return false;
    }
    n = resolve_alias(n);
    if (n->kind == N_METHOD) {
        if (!call_method(n, NULL, 0, &v)) {
            return false;
        }
    } else if (!read_node(n, &v)) {
        return false;
    }
    return to_integer(&v, out);
}

static bool is_root_bridge(struct aml_node *device)
{
    return aml_device_is(device, "PNP0A03") || aml_device_is(device, "PNP0A08");
}

/* A PCI device's bus: the root bridge's _BBN, or the bridge above's
 * secondary bus. */
static uint32_t pci_address(struct aml_node *device);

static uint32_t pci_bus(struct aml_node *device)
{
    struct aml_node *parent = device->parent;
    while (parent != NULL && parent->kind != N_DEVICE) {
        parent = parent->parent;
    }
    if (parent == NULL || is_root_bridge(device)) {
        uint64_t bbn = 0;
        eval_node_integer(device, "_BBN", &bbn);
        return (uint32_t)bbn & 0xff;
    }
    if (is_root_bridge(parent)) {
        uint64_t bbn = 0;
        eval_node_integer(parent, "_BBN", &bbn);
        return (uint32_t)bbn & 0xff;
    }
    /* Behind a PCI-to-PCI bridge: its secondary bus number. */
    return (uint32_t)host->read(AML_SPACE_PCI, pci_address(parent), 0x19, 8) & 0xff;
}

static uint32_t pci_address(struct aml_node *device)
{
    uint64_t adr = 0;
    if (!is_root_bridge(device)) {
        eval_node_integer(device, "_ADR", &adr);
    }
    return pci_bus(device) << 16 | (uint32_t)((adr >> 16) & 0x1f) << 8 | (uint32_t)(adr & 0x7);
}

static void region_pci(struct aml_node *region)
{
    if (region->region.pci_known) {
        return;
    }
    region->region.pci_known = true;
    struct aml_node *device = region->parent;
    while (device != NULL && device->kind != N_DEVICE) {
        device = device->parent;
    }
    region->region.pci = device != NULL ? pci_address(device) : 0;
}

static unsigned int access_bytes(uint8_t flags)
{
    switch (flags & 0x0f) {
    case 2:
        return 2;
    case 3:
        return 4;
    case 4:
        return 8;
    default: /* AnyAcc, ByteAcc, BufferAcc */
        return 1;
    }
}

static bool integer_to_node(struct aml_node *n, uint64_t value)
{
    struct aml_value v;
    make_integer(&v, value);
    return write_node(n, &v);
}

/* Read or write one access unit of a field, at a byte offset in it. */
static bool unit_access(struct aml_node *f, uint64_t offset, unsigned int bytes, bool write,
                        uint64_t *value)
{
    if (f->kind == N_INDEX_FIELD) {
        if (!integer_to_node(f->field.region, offset)) {
            return false;
        }
        if (write) {
            return integer_to_node(f->field.data, *value);
        }
        struct aml_value v;
        return read_node(f->field.data, &v) && to_integer(&v, value);
    }
    if (f->kind == N_BANK_FIELD && !integer_to_node(f->field.data, f->field.bank_value)) {
        return false;
    }
    struct aml_node *r = f->field.region;
    if (r == NULL || r->kind != N_REGION) {
        return false;
    }
    uint8_t space = r->region.space;
    if (space == AML_SPACE_PCI) {
        region_pci(r);
    }
    if (space == AML_SPACE_EC) {
        bytes = 1;
    }
    const uint64_t address = r->region.offset + offset;
    if (write) {
        host->write(space, r->region.pci, address, bytes * 8, *value);
    } else {
        *value = host->read(space, r->region.pci, address, bytes * 8);
    }
    return true;
}

static bool get_bit(const uint8_t *b, uint64_t i)
{
    return (b[i / 8] >> (i % 8)) & 1;
}

static void set_bit(uint8_t *b, uint64_t i, bool on)
{
    if (on) {
        b[i / 8] = (uint8_t)(b[i / 8] | (1u << (i % 8)));
    } else {
        b[i / 8] = (uint8_t)(b[i / 8] & ~(1u << (i % 8)));
    }
}

/* Move `bits` bits between a field and `data` (bit 0 first). */
static bool field_bits(struct aml_node *f, uint8_t *data, bool write)
{
    unsigned int unit = access_bytes(f->field.flags);
    if (f->kind != N_INDEX_FIELD && f->field.region != NULL && f->field.region->kind == N_REGION &&
        f->field.region->region.space == AML_SPACE_EC) {
        unit = 1;
    }
    const uint64_t unit_bits = unit * 8u;
    const uint64_t first = f->field.bit_offset, bits = f->field.bit_length;
    const uint8_t update = (f->field.flags >> 5) & 3;
    for (uint64_t at = first / unit_bits * unit_bits; at < first + bits; at += unit_bits) {
        uint64_t raw = 0, mask = 0, value = 0;
        for (uint64_t b = 0; b < unit_bits; b++) {
            const uint64_t i = at + b;
            if (i >= first && i < first + bits) {
                mask |= (uint64_t)1 << b;
                if (write && get_bit(data, i - first)) {
                    value |= (uint64_t)1 << b;
                }
            }
        }
        const uint64_t full = unit_bits == 64 ? ~(uint64_t)0 : ((uint64_t)1 << unit_bits) - 1;
        if (write) {
            if (mask != full) {
                if (update == 1) {
                    raw = full;
                } else if (update == 0 && !unit_access(f, at / 8, unit, false, &raw)) {
                    return false;
                }
            }
            raw = (raw & ~mask) | value;
            if (!unit_access(f, at / 8, unit, true, &raw)) {
                return false;
            }
        } else {
            if (!unit_access(f, at / 8, unit, false, &raw)) {
                return false;
            }
            for (uint64_t b = 0; b < unit_bits; b++) {
                const uint64_t i = at + b;
                if (i >= first && i < first + bits) {
                    set_bit(data, i - first, (raw >> b) & 1);
                }
            }
        }
    }
    return true;
}

/* Bits as a value: an integer if they fit, else a buffer. */
static bool bits_value(const uint8_t *data, uint64_t bits, struct aml_value *out)
{
    if (bits <= integer_bytes() * 8u) {
        uint64_t n = 0;
        for (uint64_t i = 0; i < (bits + 7) / 8; i++) {
            n |= (uint64_t)data[i] << (8 * i);
        }
        make_integer(out, n);
        return true;
    }
    return make_bytes(out, AML_BUFFER, data, (size_t)((bits + 7) / 8));
}

static bool value_bits(const struct aml_value *v, uint8_t *data, uint64_t bits)
{
    const size_t size = (size_t)((bits + 7) / 8);
    memset(data, 0, size);
    if (v->type == AML_INTEGER) {
        for (size_t i = 0; i < size && i < 8; i++) {
            data[i] = (uint8_t)(v->integer >> (8 * i));
        }
        return true;
    }
    struct aml_value b;
    if (!to_buffer(v, &b)) {
        return false;
    }
    memcpy(data, b.bytes, b.length < size ? b.length : size);
    return true;
}

static uint8_t *scratch(uint64_t bits)
{
    return allocate((size_t)((bits + 7) / 8 + 8), false);
}

static bool read_field(struct aml_node *f, struct aml_value *out)
{
    uint8_t *data = scratch(f->field.bit_length);
    return data != NULL && field_bits(f, data, false) && bits_value(data, f->field.bit_length, out);
}

static bool write_field(struct aml_node *f, const struct aml_value *v)
{
    uint8_t *data = scratch(f->field.bit_length);
    return data != NULL && value_bits(v, data, f->field.bit_length) && field_bits(f, data, true);
}

static bool buffer_field_bits(struct aml_node *f, uint8_t *data, bool write)
{
    struct aml_value *b = f->buffer_field.buffer;
    if (b == NULL || (b->type != AML_BUFFER && b->type != AML_STRING)) {
        return false;
    }
    const uint64_t first = f->buffer_field.bit_offset, bits = f->buffer_field.bit_length;
    if (first + bits > (uint64_t)b->length * 8) {
        return false;
    }
    for (uint64_t i = 0; i < bits; i++) {
        if (write) {
            set_bit(b->bytes, first + i, get_bit(data, i));
        } else {
            set_bit(data, i, get_bit(b->bytes, first + i));
        }
    }
    return true;
}

/* ---- Reading and writing named objects ---------------------------------- */

static void node_reference(struct aml_value *out, struct aml_node *n)
{
    memset(out, 0, sizeof *out);
    out->type = AML_REFERENCE;
    out->ref = REF_NODE;
    out->node = n;
}

/* A named object's value (not running a method). */
static bool read_node(struct aml_node *n, struct aml_value *out)
{
    n = resolve_alias(n);
    if (n == NULL) {
        return false;
    }
    switch (n->kind) {
    case N_NAME:
        alias(out, &n->value);
        return true;
    case N_FIELD:
    case N_INDEX_FIELD:
    case N_BANK_FIELD:
        return read_field(n, out);
    case N_BUFFER_FIELD: {
        uint8_t *data = scratch(n->buffer_field.bit_length);
        return data != NULL && buffer_field_bits(n, data, false) &&
               bits_value(data, n->buffer_field.bit_length, out);
    }
    default:
        node_reference(out, n);
        return true;
    }
}

/* Store into a named object, converting to its type as Store does. */
static bool write_node(struct aml_node *n, const struct aml_value *v)
{
    n = resolve_alias(n);
    if (n == NULL) {
        return false;
    }
    struct aml_value converted;
    switch (n->kind) {
    case N_NAME:
        switch (n->value.type) {
        case AML_INTEGER: {
            uint64_t i;
            if (!to_integer(v, &i)) {
                return false;
            }
            make_integer(&converted, i);
            return assign(&n->value, &converted);
        }
        case AML_STRING:
            return to_string(v, &converted) && assign(&n->value, &converted);
        case AML_BUFFER: {
            /* The buffer keeps its length: copied in, cut or zero-filled. */
            if (!to_buffer(v, &converted)) {
                return false;
            }
            struct aml_value sized;
            if (!make_bytes(&sized, AML_BUFFER, NULL, n->value.length)) {
                return false;
            }
            memcpy(sized.bytes, converted.bytes,
                   converted.length < n->value.length ? converted.length : n->value.length);
            return assign(&n->value, &sized);
        }
        default:
            return assign(&n->value, v);
        }
    case N_FIELD:
    case N_INDEX_FIELD:
    case N_BANK_FIELD:
        return write_field(n, v);
    case N_BUFFER_FIELD: {
        uint8_t *data = scratch(n->buffer_field.bit_length);
        return data != NULL && value_bits(v, data, n->buffer_field.bit_length) &&
               buffer_field_bits(n, data, true);
    }
    default:
        return false;
    }
}

/* What a reference refers to. */
static bool deref(const struct aml_value *ref, struct aml_value *out)
{
    if (ref->type != AML_REFERENCE) {
        alias(out, ref);
        return true;
    }
    switch (ref->ref) {
    case REF_NODE:
        return read_node(ref->node, out);
    case REF_SLOT:
        alias(out, ref->slot);
        return true;
    case REF_BYTE:
        if (ref->index >= ref->slot->length) {
            return false;
        }
        make_integer(out, ref->slot->bytes[ref->index]);
        return true;
    default:
        return false;
    }
}

static bool store_through(const struct aml_value *ref, const struct aml_value *v)
{
    switch (ref->ref) {
    case REF_NODE:
        return write_node(ref->node, v);
    case REF_SLOT:
        return assign(ref->slot, v);
    case REF_BYTE: {
        uint64_t n;
        if (ref->index >= ref->slot->length || !to_integer(v, &n)) {
            return false;
        }
        ref->slot->bytes[ref->index] = (uint8_t)n;
        return true;
    }
    default:
        return false;
    }
}

/* ---- Targets ------------------------------------------------------------ */

enum target_kind { T_NONE, T_LOCAL, T_ARG, T_NODE, T_REF };

struct target {
    uint8_t kind;
    struct aml_value *slot; /* T_LOCAL, T_ARG */
    struct aml_node *node;  /* T_NODE */
    struct aml_value ref;   /* T_REF */
};

static bool eval(struct ctx *c, struct aml_value *out);

/* A Target or SuperName. `missing_ok`: a name that is not there is T_NONE
 * with *missing set, for CondRefOf. */
static bool parse_target(struct ctx *c, struct target *t, bool *missing)
{
    memset(t, 0, sizeof *t);
    if (!more(c, 1)) {
        return false;
    }
    const uint8_t op = *c->p;
    if (op == 0x00) {
        c->p++;
        return true;
    }
    if (op == 0x5b && more(c, 2) && c->p[1] == 0x31) { /* Debug */
        c->p += 2;
        return true;
    }
    if (op >= 0x60 && op <= 0x67) {
        c->p++;
        if (c->frame == NULL) {
            return false;
        }
        t->kind = T_LOCAL;
        t->slot = &c->frame->locals[op - 0x60];
        return true;
    }
    if (op >= 0x68 && op <= 0x6e) {
        c->p++;
        if (c->frame == NULL) {
            return false;
        }
        t->kind = T_ARG;
        t->slot = &c->frame->args[op - 0x68];
        return true;
    }
    if (lead_name_char(op)) {
        struct name name;
        if (!parse_name(c, &name)) {
            return false;
        }
        t->node = lookup(c->scope, &name);
        if (t->node == NULL) {
            if (missing != NULL) {
                *missing = true;
                return true;
            }
            return false;
        }
        t->kind = T_NODE;
        return true;
    }
    /* RefOf, DerefOf, Index, or a method that returns a reference. */
    if (!eval(c, &t->ref)) {
        return false;
    }
    if (t->ref.type == AML_STRING) { /* DerefOf("\\PATH") style */
        struct aml_node *n = find_searching(c->scope, (const char *)t->ref.bytes);
        if (n == NULL) {
            return false;
        }
        t->kind = T_NODE;
        t->node = n;
        return true;
    }
    if (t->ref.type != AML_REFERENCE) {
        return false;
    }
    t->kind = T_REF;
    return true;
}

static bool store(struct target *t, const struct aml_value *v)
{
    switch (t->kind) {
    case T_NONE:
        return true;
    case T_LOCAL:
        return assign(t->slot, v);
    case T_ARG:
        if (t->slot->type == AML_REFERENCE) {
            return store_through(t->slot, v);
        }
        return assign(t->slot, v);
    case T_NODE:
        return write_node(t->node, v);
    case T_REF:
        return store_through(&t->ref, v);
    default:
        return false;
    }
}

/* The value a SuperName names, for SizeOf, Increment and others. */
static bool target_value(struct target *t, struct aml_value *out)
{
    switch (t->kind) {
    case T_LOCAL:
        alias(out, t->slot);
        return true;
    case T_ARG:
        return deref(t->slot, out);
    case T_NODE:
        return read_node(t->node, out);
    case T_REF:
        return deref(&t->ref, out);
    default:
        return false;
    }
}

/* A reference to what the SuperName names, for RefOf and CondRefOf. */
static void target_reference(struct target *t, struct aml_value *out)
{
    if (t->kind == T_NODE) {
        node_reference(out, t->node);
    } else if (t->kind == T_REF) {
        *out = t->ref;
    } else if (t->kind == T_ARG && t->slot->type == AML_REFERENCE) {
        *out = *t->slot;
    } else {
        memset(out, 0, sizeof *out);
        out->type = AML_REFERENCE;
        out->ref = REF_SLOT;
        out->slot = t->slot;
    }
}

/* ---- Expressions -------------------------------------------------------- */

static bool eval_integer(struct ctx *c, uint64_t *out)
{
    struct aml_value v;
    return eval(c, &v) && to_integer(&v, out);
}

static bool store_integer(struct target *t, uint64_t n, struct aml_value *out)
{
    make_integer(out, n);
    return store(t, out);
}

/* The storage that an Index or CreateField operand names, so that the
 * result points into it rather than into a copy. */
static bool operand_slot(struct ctx *c, struct aml_value **slot)
{
    if (!more(c, 1)) {
        return false;
    }
    const uint8_t op = *c->p;
    if ((op >= 0x60 && op <= 0x6e) || lead_name_char(op)) {
        const uint8_t *save = c->p;
        struct target t;
        if (!parse_target(c, &t, NULL)) {
            return false;
        }
        if (t.kind == T_LOCAL) {
            *slot = t.slot;
            return true;
        }
        if (t.kind == T_ARG) {
            if (t.slot->type == AML_REFERENCE && t.slot->ref == REF_SLOT) {
                *slot = t.slot->slot;
            } else if (t.slot->type == AML_REFERENCE && t.slot->ref == REF_NODE &&
                       t.slot->node->kind == N_NAME) {
                *slot = &t.slot->node->value;
            } else {
                *slot = t.slot;
            }
            return true;
        }
        if (t.kind == T_NODE && t.node->kind == N_NAME) {
            *slot = &t.node->value;
            return true;
        }
        c->p = save; /* a method or a field: evaluate it */
    }
    struct aml_value *v = allocate(sizeof *v, false);
    if (v == NULL || !eval(c, v)) {
        return false;
    }
    if (v->type == AML_REFERENCE && v->ref == REF_SLOT) {
        *slot = v->slot;
    } else if (v->type == AML_REFERENCE && v->ref == REF_NODE && v->node->kind == N_NAME) {
        *slot = &v->node->value;
    } else if (v->type == AML_REFERENCE) {
        struct aml_value *d = allocate(sizeof *d, false);
        if (d == NULL || !deref(v, d)) {
            return false;
        }
        *slot = d;
    } else {
        *slot = v;
    }
    return true;
}

static bool compare(const struct aml_value *a, const struct aml_value *b, int *result)
{
    if (a->type == AML_STRING || a->type == AML_BUFFER) {
        struct aml_value other;
        if (a->type == AML_STRING ? !to_string(b, &other) : !to_buffer(b, &other)) {
            return false;
        }
        const uint32_t n = a->length < other.length ? a->length : other.length;
        int r = n ? memcmp(a->bytes, other.bytes, n) : 0;
        if (r == 0) {
            r = a->length < other.length ? -1 : a->length > other.length ? 1 : 0;
        }
        *result = r;
        return true;
    }
    uint64_t x, y;
    if (!to_integer(a, &x) || !to_integer(b, &y)) {
        return false;
    }
    *result = x < y ? -1 : x > y ? 1 : 0;
    return true;
}

static bool concatenate(const struct aml_value *a, const struct aml_value *b, struct aml_value *out)
{
    struct aml_value x, y;
    uint8_t type;
    if (a->type == AML_STRING) {
        type = AML_STRING;
        if (!to_string(a, &x) || !to_string(b, &y)) {
            return false;
        }
    } else {
        type = AML_BUFFER;
        if (!to_buffer(a, &x) || !to_buffer(b, &y)) {
            return false;
        }
    }
    if (!make_bytes(out, type, NULL, (size_t)x.length + y.length)) {
        return false;
    }
    if (x.length) {
        memcpy(out->bytes, x.bytes, x.length);
    }
    if (y.length) {
        memcpy(out->bytes + x.length, y.bytes, y.length);
    }
    return true;
}

static bool match_one(uint8_t op, const struct aml_value *item, const struct aml_value *with)
{
    if (op == 0) { /* MTR: always */
        return true;
    }
    int r;
    if (item->type != AML_INTEGER && item->type != AML_STRING && item->type != AML_BUFFER) {
        return false;
    }
    if (!compare(item, with, &r)) {
        return false;
    }
    switch (op) {
    case 1:
        return r == 0;
    case 2:
        return r <= 0;
    case 3:
        return r < 0;
    case 4:
        return r >= 0;
    case 5:
        return r > 0;
    default:
        return false;
    }
}

static uint64_t object_type(const struct target *t)
{
    if (t->kind == T_NODE) {
        switch (t->node->kind) {
        case N_NAME:
            break;
        case N_FIELD:
        case N_INDEX_FIELD:
        case N_BANK_FIELD:
            return 5;
        case N_DEVICE:
            return 6;
        case N_EVENT:
            return 7;
        case N_METHOD:
            return 8;
        case N_MUTEX:
            return 9;
        case N_REGION:
            return 10;
        case N_POWER:
            return 11;
        case N_PROCESSOR:
            return 12;
        case N_THERMAL:
            return 13;
        case N_BUFFER_FIELD:
            return 14;
        default:
            return 0;
        }
    }
    struct aml_value v;
    if (!target_value((struct target *)t, &v)) {
        return 0;
    }
    switch (v.type) {
    case AML_INTEGER:
        return 1;
    case AML_STRING:
        return 2;
    case AML_BUFFER:
        return 3;
    case AML_PACKAGE:
        return 4;
    default:
        return 0;
    }
}

static bool package(struct ctx *c, bool variable, struct aml_value *out)
{
    const uint8_t *end;
    if (!package_end(c, &end)) {
        return false;
    }
    uint64_t count;
    if (variable) {
        struct ctx inner = {c->p, end, c->scope, c->frame};
        if (!eval_integer(&inner, &count)) {
            return false;
        }
        c->p = inner.p;
    } else {
        uint8_t n;
        if (!byte(c, &n)) {
            return false;
        }
        count = n;
    }
    if (count > 4096) {
        return false;
    }
    memset(out, 0, sizeof *out);
    out->type = AML_PACKAGE;
    out->length = (uint32_t)count;
    out->items = allocate(sizeof *out->items * (count ? count : 1), false);
    if (out->items == NULL) {
        return false;
    }
    struct ctx inner = {c->p, end, c->scope, c->frame};
    for (uint32_t i = 0; inner.p < end; i++) {
        struct aml_value item;
        if (lead_name_char(*inner.p)) { /* a name: a reference, or its text */
            const uint8_t *start = inner.p;
            struct name name;
            if (!parse_name(&inner, &name)) {
                return false;
            }
            struct aml_node *n = lookup(c->scope, &name);
            if (n != NULL) {
                node_reference(&item, n);
            } else if (!make_bytes(&item, AML_STRING, start, (size_t)(inner.p - start))) {
                return false;
            }
        } else if (!eval(&inner, &item)) {
            return false;
        }
        if (i < count) {
            out->items[i] = item;
        }
    }
    c->p = end;
    return true;
}

static bool buffer(struct ctx *c, struct aml_value *out)
{
    const uint8_t *end;
    if (!package_end(c, &end)) {
        return false;
    }
    struct ctx inner = {c->p, end, c->scope, c->frame};
    uint64_t size;
    if (!eval_integer(&inner, &size)) {
        return false;
    }
    const size_t given = (size_t)(end - inner.p);
    if (size < given) {
        size = given;
    }
    if (size > 1u << 20 || !make_bytes(out, AML_BUFFER, NULL, (size_t)size)) {
        return false;
    }
    memcpy(out->bytes, inner.p, given);
    c->p = end;
    return true;
}

static bool string(struct ctx *c, struct aml_value *out)
{
    const uint8_t *start = c->p;
    while (c->p < c->end && *c->p != 0) {
        c->p++;
    }
    if (c->p == c->end) {
        return false;
    }
    const size_t length = (size_t)(c->p - start);
    c->p++;
    return make_bytes(out, AML_STRING, start, length);
}

/* A name in an expression: run the method, or read the object. */
static bool name_term(struct ctx *c, struct aml_value *out)
{
    struct name name;
    if (!parse_name(c, &name)) {
        return false;
    }
    struct aml_node *n = lookup(c->scope, &name);
    if (n == NULL) {
        return false;
    }
    if (n->kind != N_METHOD) {
        return read_node(n, out);
    }
    const unsigned int argc = n->method.args;
    struct aml_value *args = allocate(sizeof *args * MAX_ARGS, false);
    if (args == NULL) {
        return false;
    }
    for (unsigned int i = 0; i < argc; i++) {
        if (!eval(c, &args[i])) {
            return false;
        }
    }
    return call_method(n, args, argc, out);
}

static bool binary(struct ctx *c, uint8_t op, struct aml_value *out)
{
    uint64_t a, b;
    struct target t;
    if (!eval_integer(c, &a) || !eval_integer(c, &b) || !parse_target(c, &t, NULL)) {
        return false;
    }
    uint64_t r;
    switch (op) {
    case 0x72:
        r = a + b;
        break;
    case 0x74:
        r = a - b;
        break;
    case 0x77:
        r = a * b;
        break;
    case 0x79:
        r = b >= 64 ? 0 : a << b;
        break;
    case 0x7a:
        r = b >= 64 ? 0 : a >> b;
        break;
    case 0x7b:
        r = a & b;
        break;
    case 0x7c:
        r = ~(a & b);
        break;
    case 0x7d:
        r = a | b;
        break;
    case 0x7e:
        r = ~(a | b);
        break;
    case 0x7f:
        r = a ^ b;
        break;
    case 0x85:
        if (b == 0) {
            return false;
        }
        r = a % b;
        break;
    default:
        return false;
    }
    return store_integer(&t, r, out);
}

static bool ext_expression(struct ctx *c, struct aml_value *out)
{
    uint8_t op;
    if (!byte(c, &op)) {
        return false;
    }
    switch (op) {
    case 0x12: { /* CondRefOf */
        struct target t, dst;
        bool missing = false;
        if (!parse_target(c, &t, &missing) || !parse_target(c, &dst, NULL)) {
            return false;
        }
        if (missing || t.kind == T_NONE) {
            make_integer(out, 0);
            return true;
        }
        struct aml_value ref;
        target_reference(&t, &ref);
        if (!store(&dst, &ref)) {
            return false;
        }
        make_integer(out, ones);
        return true;
    }
    case 0x23: { /* Acquire: there is one thread, so it is always free */
        struct target t;
        uint64_t timeout;
        if (!parse_target(c, &t, NULL) || !little(c, 2, &timeout)) {
            return false;
        }
        make_integer(out, 0);
        return true;
    }
    case 0x25: { /* Wait */
        struct target t;
        uint64_t timeout;
        if (!parse_target(c, &t, NULL) || !eval_integer(c, &timeout)) {
            return false;
        }
        make_integer(out, 0);
        return true;
    }
    case 0x28:   /* FromBCD */
    case 0x29: { /* ToBCD */
        uint64_t a;
        struct target t;
        if (!eval_integer(c, &a) || !parse_target(c, &t, NULL)) {
            return false;
        }
        uint64_t r = 0, scale = 1;
        if (op == 0x28) {
            for (; a != 0; a >>= 4, scale *= 10) {
                r += (a & 0xf) * scale;
            }
        } else {
            for (unsigned int shift = 0; a != 0 && shift < 64; a /= 10, shift += 4) {
                r |= (a % 10) << shift;
            }
        }
        return store_integer(&t, r, out);
    }
    case 0x30: /* Revision */
        make_integer(out, 2);
        return true;
    case 0x31: /* Debug, read */
        make_integer(out, 0);
        return true;
    case 0x33: /* Timer */
        make_integer(out, host->timer_100ns != NULL ? host->timer_100ns() : 0);
        return true;
    default: /* LoadTable and the rest */
        return false;
    }
}

static bool eval_term(struct ctx *c, struct aml_value *out);

static bool eval(struct ctx *c, struct aml_value *out)
{
    if (nesting >= MAX_NESTING) {
        return false;
    }
    nesting++;
    const bool ok = eval_term(c, out);
    nesting--;
    return ok;
}

static bool eval_term(struct ctx *c, struct aml_value *out)
{
    uint8_t op;
    if (!byte(c, &op)) {
        return false;
    }
    uint64_t n;
    switch (op) {
    case 0x00:
        make_integer(out, 0);
        return true;
    case 0x01:
        make_integer(out, 1);
        return true;
    case 0xff:
        make_integer(out, ones);
        return true;
    case 0x0a:
    case 0x0b:
    case 0x0c:
    case 0x0e:
        if (!little(c, op == 0x0a ? 1 : op == 0x0b ? 2 : op == 0x0c ? 4 : 8, &n)) {
            return false;
        }
        make_integer(out, n);
        return true;
    case 0x0d:
        return string(c, out);
    case 0x11:
        return buffer(c, out);
    case 0x12:
    case 0x13:
        return package(c, op == 0x13, out);
    case 0x5b:
        return ext_expression(c, out);
    case 0x60:
    case 0x61:
    case 0x62:
    case 0x63:
    case 0x64:
    case 0x65:
    case 0x66:
    case 0x67:
        if (c->frame == NULL) {
            return false;
        }
        alias(out, &c->frame->locals[op - 0x60]);
        return true;
    case 0x68:
    case 0x69:
    case 0x6a:
    case 0x6b:
    case 0x6c:
    case 0x6d:
    case 0x6e:
        if (c->frame == NULL) {
            return false;
        }
        return deref(&c->frame->args[op - 0x68], out);
    case 0x70: { /* Store */
        struct target t;
        if (!eval(c, out) || !parse_target(c, &t, NULL)) {
            return false;
        }
        return store(&t, out);
    }
    case 0x71: { /* RefOf */
        struct target t;
        if (!parse_target(c, &t, NULL) || t.kind == T_NONE) {
            return false;
        }
        target_reference(&t, out);
        return true;
    }
    case 0x72:
    case 0x74:
    case 0x77:
    case 0x79:
    case 0x7a:
    case 0x7b:
    case 0x7c:
    case 0x7d:
    case 0x7e:
    case 0x7f:
    case 0x85:
        return binary(c, op, out);
    case 0x73: { /* Concatenate */
        struct aml_value a, b;
        struct target t;
        if (!eval(c, &a) || !eval(c, &b) || !parse_target(c, &t, NULL)) {
            return false;
        }
        return concatenate(&a, &b, out) && store(&t, out);
    }
    case 0x84: { /* ConcatenateResTemplate: drop the first's end tag */
        struct aml_value a, b, x, y;
        struct target t;
        if (!eval(c, &a) || !eval(c, &b) || !parse_target(c, &t, NULL) || !to_buffer(&a, &x) ||
            !to_buffer(&b, &y)) {
            return false;
        }
        if (x.length >= 2) {
            x.length -= 2;
        }
        return concatenate(&x, &y, out) && store(&t, out);
    }
    case 0x75:   /* Increment */
    case 0x76: { /* Decrement */
        struct target t;
        struct aml_value v;
        uint64_t i;
        if (!parse_target(c, &t, NULL) || !target_value(&t, &v) || !to_integer(&v, &i)) {
            return false;
        }
        return store_integer(&t, op == 0x75 ? i + 1 : i - 1, out);
    }
    case 0x78: { /* Divide */
        uint64_t a, b;
        struct target remainder, quotient;
        if (!eval_integer(c, &a) || !eval_integer(c, &b) || !parse_target(c, &remainder, NULL) ||
            !parse_target(c, &quotient, NULL) || b == 0) {
            return false;
        }
        struct aml_value r;
        return store_integer(&remainder, a % b, &r) && store_integer(&quotient, a / b, out);
    }
    case 0x80:   /* Not */
    case 0x81:   /* FindSetLeftBit */
    case 0x82: { /* FindSetRightBit */
        uint64_t a, r = 0;
        struct target t;
        if (!eval_integer(c, &a) || !parse_target(c, &t, NULL)) {
            return false;
        }
        if (op == 0x80) {
            r = ~a;
        } else if (a != 0) {
            if (op == 0x81) {
                for (r = 64; !((a >> (r - 1)) & 1); r--) {
                }
            } else {
                for (r = 1; !((a >> (r - 1)) & 1); r++) {
                }
            }
        }
        return store_integer(&t, r, out);
    }
    case 0x83: { /* DerefOf */
        struct aml_value v;
        if (!eval(c, &v)) {
            return false;
        }
        if (v.type == AML_STRING) {
            struct aml_node *node = find_searching(c->scope, (const char *)v.bytes);
            return node != NULL && read_node(node, out);
        }
        return deref(&v, out);
    }
    case 0x87: { /* SizeOf */
        struct target t;
        struct aml_value v;
        if (!parse_target(c, &t, NULL) || !target_value(&t, &v)) {
            return false;
        }
        if (v.type != AML_STRING && v.type != AML_BUFFER && v.type != AML_PACKAGE) {
            return false;
        }
        make_integer(out, v.length);
        return true;
    }
    case 0x88: { /* Index */
        struct aml_value *source;
        uint64_t i;
        struct target t;
        if (!operand_slot(c, &source) || !eval_integer(c, &i) || !parse_target(c, &t, NULL)) {
            return false;
        }
        if (source->type != AML_PACKAGE && source->type != AML_BUFFER &&
            source->type != AML_STRING) {
            return false;
        }
        if (i >= source->length) {
            return false;
        }
        memset(out, 0, sizeof *out);
        out->type = AML_REFERENCE;
        if (source->type == AML_PACKAGE) {
            out->ref = REF_SLOT;
            out->slot = &source->items[i];
        } else {
            out->ref = REF_BYTE;
            out->slot = source;
            out->index = (uint32_t)i;
        }
        return store(&t, out);
    }
    case 0x89: { /* Match */
        struct aml_value pkg, a, b;
        uint8_t op1, op2;
        uint64_t start;
        if (!eval(c, &pkg) || !byte(c, &op1) || !eval(c, &a) || !byte(c, &op2) || !eval(c, &b) ||
            !eval_integer(c, &start) || pkg.type != AML_PACKAGE) {
            return false;
        }
        for (uint64_t i = start; i < pkg.length; i++) {
            struct aml_value item;
            if (deref(&pkg.items[i], &item) && match_one(op1, &item, &a) &&
                match_one(op2, &item, &b)) {
                make_integer(out, i);
                return true;
            }
        }
        make_integer(out, ones);
        return true;
    }
    case 0x8e: { /* ObjectType */
        struct target t;
        if (!parse_target(c, &t, NULL)) {
            return false;
        }
        make_integer(out, object_type(&t));
        return true;
    }
    case 0x90:   /* LAnd */
    case 0x91: { /* LOr */
        uint64_t a, b;
        if (!eval_integer(c, &a) || !eval_integer(c, &b)) {
            return false;
        }
        make_integer(out, (op == 0x90 ? (a && b) : (a || b)) ? ones : 0);
        return true;
    }
    case 0x92: { /* LNot, and LNotEqual, LLessEqual, LGreaterEqual */
        if (more(c, 1) && *c->p >= 0x93 && *c->p <= 0x95) {
            struct aml_value inner;
            if (!eval(c, &inner)) {
                return false;
            }
            make_integer(out, inner.integer ? 0 : ones);
            return true;
        }
        uint64_t a;
        if (!eval_integer(c, &a)) {
            return false;
        }
        make_integer(out, a ? 0 : ones);
        return true;
    }
    case 0x93:   /* LEqual */
    case 0x94:   /* LGreater */
    case 0x95: { /* LLess */
        struct aml_value a, b;
        int r;
        if (!eval(c, &a) || !eval(c, &b) || !compare(&a, &b, &r)) {
            return false;
        }
        const bool yes = op == 0x93 ? r == 0 : op == 0x94 ? r > 0 : r < 0;
        make_integer(out, yes ? ones : 0);
        return true;
    }
    case 0x96: { /* ToBuffer */
        struct aml_value a;
        struct target t;
        if (!eval(c, &a) || !parse_target(c, &t, NULL) || !to_buffer(&a, out)) {
            return false;
        }
        return store(&t, out);
    }
    case 0x97:   /* ToDecimalString */
    case 0x98: { /* ToHexString */
        struct aml_value a;
        struct target t;
        if (!eval(c, &a) || !parse_target(c, &t, NULL)) {
            return false;
        }
        if (op == 0x97 && a.type == AML_INTEGER) {
            char s[24];
            size_t len = 0;
            uint64_t v = a.integer;
            do {
                s[len++] = (char)('0' + v % 10);
                v /= 10;
            } while (v != 0);
            for (size_t i = 0; i < len / 2; i++) {
                const char x = s[i];
                s[i] = s[len - 1 - i];
                s[len - 1 - i] = x;
            }
            if (!make_bytes(out, AML_STRING, s, len)) {
                return false;
            }
        } else if (!to_string(&a, out)) {
            return false;
        }
        return store(&t, out);
    }
    case 0x99: { /* ToInteger: decimal, or 0x then hexadecimal */
        struct aml_value a;
        struct target t;
        if (!eval(c, &a) || !parse_target(c, &t, NULL)) {
            return false;
        }
        uint64_t r = 0;
        if (a.type == AML_STRING && !(a.bytes[0] == '0' && (a.bytes[1] | 0x20) == 'x')) {
            for (const uint8_t *s = a.bytes; *s >= '0' && *s <= '9'; s++) {
                r = r * 10 + (uint64_t)(*s - '0');
            }
        } else if (!to_integer(&a, &r)) {
            return false;
        }
        return store_integer(&t, r, out);
    }
    case 0x9c: { /* ToString */
        struct aml_value a, b;
        uint64_t limit;
        struct target t;
        if (!eval(c, &a) || !eval_integer(c, &limit) || !parse_target(c, &t, NULL) ||
            !to_buffer(&a, &b)) {
            return false;
        }
        uint32_t len = 0;
        while (len < b.length && b.bytes[len] != 0 && len < limit) {
            len++;
        }
        return make_bytes(out, AML_STRING, b.bytes, len) && store(&t, out);
    }
    case 0x9d: { /* CopyObject: no conversion */
        struct target t;
        if (!eval(c, out) || !parse_target(c, &t, NULL)) {
            return false;
        }
        if (t.kind == T_NODE && t.node->kind == N_NAME) {
            return assign(&t.node->value, out);
        }
        return store(&t, out);
    }
    case 0x9e: { /* Mid */
        struct aml_value a;
        uint64_t at, len;
        struct target t;
        if (!eval(c, &a) || !eval_integer(c, &at) || !eval_integer(c, &len) ||
            !parse_target(c, &t, NULL)) {
            return false;
        }
        struct aml_value s;
        if (a.type == AML_STRING) {
            s = a;
        } else if (!to_buffer(&a, &s)) {
            return false;
        }
        if (at > s.length) {
            at = s.length;
        }
        if (len > s.length - at) {
            len = s.length - at;
        }
        return make_bytes(out, s.type, s.bytes + at, (size_t)len) && store(&t, out);
    }
    default:
        if (lead_name_char(op)) {
            c->p--;
            return name_term(c, out);
        }
        return false;
    }
}

/* ---- Statements --------------------------------------------------------- */

static enum status run_block(struct ctx *c);

static struct aml_node *define(struct ctx *c, uint8_t kind)
{
    struct name name;
    uint32_t last;
    if (!parse_name(c, &name)) {
        return NULL;
    }
    struct aml_node *scope = definition_scope(c->scope, &name, &last);
    return scope != NULL ? new_node(scope, last, kind) : NULL;
}

/* A Scope, Device or such: its body, run in it. While loading, a body
 * that fails is skipped, and the rest of the table still loads. */
static enum status scoped_block(struct ctx *c, const uint8_t *end, struct aml_node *scope)
{
    if (scope == NULL) { /* in a scope that does not exist: skip it */
        c->p = end;
        return S_OK;
    }
    struct ctx inner = {c->p, end, scope, c->frame};
    enum status s = run_block(&inner);
    c->p = end;
    if (s == S_ERROR && !(c->frame != NULL && c->frame->in_method)) {
        return S_OK;
    }
    return s;
}

static bool field_list(struct ctx *c, const uint8_t *end, uint8_t kind, struct aml_node *region,
                       struct aml_node *data, uint64_t bank_value, uint8_t flags)
{
    uint64_t bit = 0;
    while (c->p < end) {
        const uint8_t b = *c->p;
        if (b == 0x00) { /* reserved: skip bits */
            c->p++;
            uint64_t bits;
            if (!length_value(c, &bits)) {
                return false;
            }
            bit += bits;
        } else if (b == 0x01) { /* AccessAs */
            uint64_t v;
            c->p++;
            if (!little(c, 2, &v)) {
                return false;
            }
            flags = (uint8_t)((flags & 0xf0) | (v & 0x0f));
        } else if (b == 0x03) { /* extended AccessAs */
            uint64_t v;
            c->p++;
            if (!little(c, 3, &v)) {
                return false;
            }
            flags = (uint8_t)((flags & 0xf0) | (v & 0x0f));
        } else if (b == 0x02) { /* Connection: a buffer or a name */
            c->p++;
            struct aml_value v;
            if (more(c, 1) && *c->p == 0x11) {
                if (!eval(c, &v)) {
                    return false;
                }
            } else {
                struct name name;
                if (!parse_name(c, &name)) {
                    return false;
                }
            }
        } else {
            if (!more(c, 5)) {
                return false;
            }
            const uint32_t name = seg((const char *)c->p);
            c->p += 4;
            uint64_t bits;
            if (!length_value(c, &bits)) {
                return false;
            }
            struct aml_node *f = new_node(c->scope, name, kind);
            if (f == NULL) {
                return false;
            }
            f->field.region = region;
            f->field.data = data;
            f->field.bank_value = bank_value;
            f->field.bit_offset = (uint32_t)bit;
            f->field.bit_length = (uint32_t)bits;
            f->field.flags = flags;
            bit += bits;
        }
    }
    return true;
}

static bool create_field(struct ctx *c, uint8_t op)
{
    struct aml_value *source;
    uint64_t index, bits = 0;
    if (!operand_slot(c, &source) || !eval_integer(c, &index)) {
        return false;
    }
    if (op == 0x13 && !eval_integer(c, &bits)) {
        return false;
    }
    uint64_t offset;
    switch (op) {
    case 0x8a:
        offset = index * 8, bits = 32;
        break;
    case 0x8b:
        offset = index * 8, bits = 16;
        break;
    case 0x8c:
        offset = index * 8, bits = 8;
        break;
    case 0x8d:
        offset = index, bits = 1;
        break;
    case 0x8f:
        offset = index * 8, bits = 64;
        break;
    default:
        offset = index;
        break;
    }
    struct aml_node *f = define(c, N_BUFFER_FIELD);
    if (f == NULL || (source->type != AML_BUFFER && source->type != AML_STRING)) {
        return false;
    }
    f->buffer_field.buffer = source;
    f->buffer_field.bit_offset = (uint32_t)offset;
    f->buffer_field.bit_length = (uint32_t)bits;
    if (!(source->flags & PERSIST) && !f->listed) {
        f->listed = true;
        f->next_temporary = temporary_fields;
        temporary_fields = f;
    }
    return true;
}

static enum status ext_statement(struct ctx *c)
{
    const uint8_t op = c->p[1];
    const uint8_t *end;
    struct aml_node *n;
    switch (op) {
    case 0x01: /* Mutex */
        c->p += 2;
        n = define(c, N_MUTEX);
        return n != NULL && more(c, 1) && (c->p++, true) ? S_OK : S_ERROR;
    case 0x02: /* Event */
        c->p += 2;
        return define(c, N_EVENT) != NULL ? S_OK : S_ERROR;
    case 0x13: /* CreateField */
        c->p += 2;
        return create_field(c, 0x13) ? S_OK : S_ERROR;
    case 0x21:   /* Stall */
    case 0x22: { /* Sleep */
        uint64_t t;
        c->p += 2;
        if (!eval_integer(c, &t)) {
            return S_ERROR;
        }
        if (op == 0x21 && host->stall_us != NULL) {
            host->stall_us(t > 100 ? 100 : t);
        } else if (op == 0x22 && host->sleep_ms != NULL) {
            const uint64_t ms = t > sleep_left_ms ? sleep_left_ms : t;
            sleep_left_ms -= (uint32_t)ms;
            host->sleep_ms(ms);
        }
        return S_OK;
    }
    case 0x24:   /* Signal */
    case 0x26:   /* Reset */
    case 0x27: { /* Release */
        struct target t;
        c->p += 2;
        return parse_target(c, &t, NULL) ? S_OK : S_ERROR;
    }
    case 0x32: /* Fatal */
        return S_ERROR;
    case 0x80: { /* OperationRegion */
        c->p += 2;
        n = define(c, N_REGION);
        uint8_t space;
        uint64_t offset, length;
        if (n == NULL || !byte(c, &space) || !eval_integer(c, &offset) ||
            !eval_integer(c, &length)) {
            return S_ERROR;
        }
        n->region.space = space;
        n->region.offset = offset;
        n->region.length = length;
        n->region.pci_known = false;
        return S_OK;
    }
    case 0x88: { /* DataRegion: tables in memory, not supported: reads 0 */
        c->p += 2;
        n = define(c, N_REGION);
        struct aml_value a, b, d;
        if (n == NULL || !eval(c, &a) || !eval(c, &b) || !eval(c, &d)) {
            return S_ERROR;
        }
        n->region.space = 0xff;
        return S_OK;
    }
    case 0x81:   /* Field */
    case 0x86:   /* IndexField */
    case 0x87: { /* BankField */
        c->p += 2;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        struct ctx inner = {c->p, end, c->scope, c->frame};
        struct name a, b;
        struct aml_node *region, *data = NULL;
        uint64_t bank_value = 0;
        uint8_t flags;
        if (!parse_name(&inner, &a)) {
            return S_ERROR;
        }
        region = lookup(c->scope, &a);
        if (op != 0x81) {
            if (!parse_name(&inner, &b)) {
                return S_ERROR;
            }
            data = lookup(c->scope, &b);
        }
        if (op == 0x87 && !eval_integer(&inner, &bank_value)) {
            return S_ERROR;
        }
        if (!byte(&inner, &flags)) {
            return S_ERROR;
        }
        const uint8_t kind = op == 0x81 ? N_FIELD : op == 0x86 ? N_INDEX_FIELD : N_BANK_FIELD;
        bool ok = field_list(&inner, end, kind, region, data, bank_value, flags);
        c->p = end;
        return ok ? S_OK : S_ERROR;
    }
    case 0x82:   /* Device */
    case 0x83:   /* Processor */
    case 0x84:   /* PowerResource */
    case 0x85: { /* ThermalZone */
        c->p += 2;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        struct ctx inner = {c->p, end, c->scope, c->frame};
        const uint8_t kind = op == 0x82   ? N_DEVICE
                             : op == 0x83 ? N_PROCESSOR
                             : op == 0x84 ? N_POWER
                                          : N_THERMAL;
        n = define(&inner, kind);
        const unsigned int skip = op == 0x83 ? 6 : op == 0x84 ? 3 : 0;
        if (!more(&inner, skip)) {
            return S_ERROR;
        }
        inner.p += skip;
        c->p = inner.p;
        return scoped_block(c, end, n);
    }
    default: { /* an expression, its value unused */
        struct aml_value v;
        return eval(c, &v) ? S_OK : S_ERROR;
    }
    }
}

static enum status statement(struct ctx *c)
{
    const uint8_t op = *c->p;
    const uint8_t *end;
    struct aml_node *n;
    struct aml_value v;
    switch (op) {
    case 0x08: /* Name */
        c->p++;
        n = define(c, N_NAME);
        if (n == NULL || !eval(c, &v) || !assign(&n->value, &v)) {
            return S_ERROR;
        }
        return S_OK;
    case 0x06: { /* Alias */
        struct name target;
        c->p++;
        if (!parse_name(c, &target)) {
            return S_ERROR;
        }
        n = define(c, N_ALIAS);
        if (n == NULL) {
            return S_ERROR;
        }
        n->alias = lookup(c->scope, &target);
        return S_OK;
    }
    case 0x10: { /* Scope */
        struct name name;
        c->p++;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        struct ctx inner = {c->p, end, c->scope, c->frame};
        if (!parse_name(&inner, &name)) {
            return S_ERROR;
        }
        c->p = inner.p;
        return scoped_block(c, end, lookup(c->scope, &name));
    }
    case 0x14: { /* Method */
        c->p++;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        struct ctx inner = {c->p, end, c->scope, c->frame};
        n = define(&inner, N_METHOD);
        uint8_t flags;
        if (n == NULL || !byte(&inner, &flags)) {
            return S_ERROR;
        }
        n->method.code = inner.p;
        n->method.length = (uint32_t)(end - inner.p);
        n->method.args = flags & 7;
        n->method.native = NULL;
        c->p = end;
        return S_OK;
    }
    case 0x15: { /* External */
        struct name name;
        c->p++;
        return parse_name(c, &name) && more(c, 2) && (c->p += 2, true) ? S_OK : S_ERROR;
    }
    case 0x5b:
        if (!more(c, 2)) {
            return S_ERROR;
        }
        return ext_statement(c);
    case 0x86: { /* Notify */
        struct target t;
        c->p++;
        return parse_target(c, &t, NULL) && eval(c, &v) ? S_OK : S_ERROR;
    }
    case 0x8a:
    case 0x8b:
    case 0x8c:
    case 0x8d:
    case 0x8f:
        c->p++;
        return create_field(c, op) ? S_OK : S_ERROR;
    case 0xa0: { /* If, and Else */
        c->p++;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        struct ctx inner = {c->p, end, c->scope, c->frame};
        uint64_t predicate;
        if (!eval_integer(&inner, &predicate)) {
            return S_ERROR;
        }
        enum status s = S_OK;
        if (predicate) {
            s = run_block(&inner);
        }
        c->p = end;
        if (more(c, 1) && *c->p == 0xa1) {
            c->p++;
            const uint8_t *else_end;
            if (!package_end(c, &else_end)) {
                return S_ERROR;
            }
            if (!predicate) {
                struct ctx other = {c->p, else_end, c->scope, c->frame};
                s = run_block(&other);
            }
            c->p = else_end;
        }
        return s;
    }
    case 0xa1: /* Else, alone */
        c->p++;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        c->p = end;
        return S_OK;
    case 0xa2: { /* While */
        c->p++;
        if (!package_end(c, &end)) {
            return S_ERROR;
        }
        const uint8_t *top = c->p;
        for (;;) {
            struct ctx inner = {top, end, c->scope, c->frame};
            uint64_t predicate;
            if (loops_left == 0 || !eval_integer(&inner, &predicate)) {
                return S_ERROR;
            }
            loops_left--;
            if (!predicate) {
                break;
            }
            const enum status s = run_block(&inner);
            if (s == S_BREAK) {
                break;
            }
            if (s == S_RETURN || s == S_ERROR) {
                return s;
            }
        }
        c->p = end;
        return S_OK;
    }
    case 0xa3: /* Noop */
    case 0xcc: /* BreakPoint */
        c->p++;
        return S_OK;
    case 0xa4: /* Return */
        c->p++;
        if (c->frame == NULL || !c->frame->in_method || !eval(c, &v)) {
            return S_ERROR;
        }
        return copy_value(&c->frame->result, &v, false) ? S_RETURN : S_ERROR;
    case 0xa5:
        c->p++;
        return S_BREAK;
    case 0x9f:
        c->p++;
        return S_CONTINUE;
    default:
        return eval(c, &v) ? S_OK : S_ERROR;
    }
}

static enum status run_block(struct ctx *c)
{
    if (nesting >= MAX_NESTING) {
        return S_ERROR;
    }
    nesting++;
    enum status s = S_OK;
    while (s == S_OK && c->p < c->end) {
        s = statement(c);
    }
    nesting--;
    return s;
}

static bool call_method(struct aml_node *method, const struct aml_value *args, size_t argc,
                        struct aml_value *result)
{
    if (depth >= MAX_DEPTH) {
        return false;
    }
    if (depth == 0 && nesting == 0) {
        new_budget(); /* called from outside, not from a table being loaded */
    }
    struct frame *f = allocate(sizeof *f, false);
    if (f == NULL) {
        return false;
    }
    f->in_method = true;
    for (size_t i = 0; i < argc && i < MAX_ARGS; i++) {
        if (args[i].type == AML_REFERENCE) {
            f->args[i] = args[i];
        } else if (!copy_value(&f->args[i], &args[i], false)) {
            return false;
        }
    }
    make_integer(&f->result, 0);
    depth++;
    bool ok;
    if (method->method.native != NULL) {
        ok = method->method.native(f, &f->result);
    } else {
        struct ctx c = {method->method.code, method->method.code + method->method.length, method,
                        f};
        ok = run_block(&c) != S_ERROR;
    }
    depth--;
    *result = f->result;
    return ok;
}

/* ---- The predefined names ----------------------------------------------- */

static bool osi(struct frame *f, struct aml_value *result)
{
    static const char *const known[] = {
        "Windows 2000",      "Windows 2001",
        "Windows 2001 SP1",  "Windows 2001 SP2",
        "Windows 2001.1",    "Windows 2001.1 SP1",
        "Windows 2006",      "Windows 2006 SP1",
        "Windows 2006.1",    "Windows 2009",
        "Windows 2012",      "Windows 2013",
        "Windows 2015",      "Windows 2016",
        "Windows 2017",      "Windows 2017.2",
        "Windows 2018",      "Windows 2018.2",
        "Windows 2019",      "Windows 2020",
        "Windows 2021",      "Windows 2022",
        "Module Device",     "Processor Device",
        "3.0 Thermal Model", "Extended Address Space Descriptor",
    };
    make_integer(result, 0);
    if (f->args[0].type != AML_STRING) {
        return true;
    }
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (strcmp((const char *)f->args[0].bytes, known[i]) == 0) {
            make_integer(result, ones);
        }
    }
    return true;
}

void aml_init(const struct aml_host *h)
{
    host = h;
    node_count = 0;
    depth = 0;
    nesting = 0;
    temporaries = NULL;
    temporary_fields = NULL;
    ones = ~(uint64_t)0;
    root = allocate(sizeof *root, true);
    if (root == NULL) {
        return;
    }
    root->name = seg("\\___");
    root->kind = N_SCOPE;
    static const char *const scopes[] = {"_GPE", "_PR_", "_SB_", "_SI_", "_TZ_"};
    for (size_t i = 0; i < sizeof scopes / sizeof scopes[0]; i++) {
        new_node(root, seg(scopes[i]), N_SCOPE);
    }
    struct aml_node *n = new_node(root, seg("_OSI"), N_METHOD);
    if (n != NULL) {
        n->method.args = 1;
        n->method.native = osi;
    }
    n = new_node(root, seg("_OS_"), N_NAME);
    struct aml_value v;
    if (n != NULL && make_bytes(&v, AML_STRING, "Microsoft Windows NT", 20)) {
        assign(&n->value, &v);
    }
    n = new_node(root, seg("_REV"), N_NAME);
    if (n != NULL) {
        make_integer(&v, 2);
        assign(&n->value, &v);
    }
    new_node(root, seg("_GL_"), N_MUTEX);
    aml_release();
}

bool aml_load_table(const uint8_t *table, size_t length)
{
    if (root == NULL || length < 36) {
        return false;
    }
    if (memcmp(table, "DSDT", 4) == 0 && table[8] < 2) {
        ones = 0xffffffffu;
    }
    struct frame *f = allocate(sizeof *f, false);
    if (f == NULL) {
        return false;
    }
    new_budget();
    struct ctx c = {table + 36, table + length, root, f};
    const bool ok = run_block(&c) == S_OK;
    aml_release();
    return ok;
}

/* ---- Evaluating, from outside ------------------------------------------- */

bool aml_eval(struct aml_node *scope, const char *path, const struct aml_value *args, size_t argc,
              struct aml_value *result)
{
    struct aml_node *n = aml_find(scope, path);
    if (n == NULL) {
        return false;
    }
    if (n->kind == N_METHOD) {
        return call_method(n, args, argc, result);
    }
    return read_node(n, result);
}

bool aml_eval_integer(struct aml_node *scope, const char *path, uint64_t *out)
{
    struct aml_value v;
    return aml_eval(scope, path, NULL, 0, &v) && to_integer(&v, out);
}

/* An EISA ID, compressed in an integer, as text: "PNP0C0A". */
static void eisa_text(uint32_t v, char out[8])
{
    const uint32_t id = (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
    out[0] = (char)('@' + ((id >> 26) & 0x1f));
    out[1] = (char)('@' + ((id >> 21) & 0x1f));
    out[2] = (char)('@' + ((id >> 16) & 0x1f));
    for (int i = 0; i < 4; i++) {
        out[3 + i] = HEX[(id >> (12 - 4 * i)) & 0xf];
    }
    out[7] = '\0';
}

static bool id_matches(const struct aml_value *v, const char *id)
{
    if (v->type == AML_INTEGER) {
        char text[8];
        eisa_text((uint32_t)v->integer, text);
        return strcmp(text, id) == 0;
    }
    return v->type == AML_STRING && strcmp((const char *)v->bytes, id) == 0;
}

bool aml_device_is(struct aml_node *device, const char *id)
{
    struct aml_value v;
    if (child_named(device, seg("_HID")) != NULL && aml_eval(device, "_HID", NULL, 0, &v) &&
        id_matches(&v, id)) {
        return true;
    }
    if (child_named(device, seg("_CID")) == NULL || !aml_eval(device, "_CID", NULL, 0, &v)) {
        return false;
    }
    if (v.type != AML_PACKAGE) {
        return id_matches(&v, id);
    }
    for (uint32_t i = 0; i < v.length; i++) {
        if (id_matches(&v.items[i], id)) {
            return true;
        }
    }
    return false;
}

static bool is_device(const struct aml_node *n)
{
    return n->kind == N_DEVICE || n->kind == N_PROCESSOR || n->kind == N_THERMAL ||
           n->kind == N_POWER;
}

static bool walk(struct aml_node *scope, bool (*visit)(struct aml_node *, void *), void *context)
{
    for (struct aml_node *n = scope->child; n != NULL; n = n->next) {
        if (is_device(n) && !visit(n, context)) {
            return false;
        }
        if (n->kind != N_METHOD && !walk(n, visit, context)) {
            return false;
        }
    }
    return true;
}

void aml_for_each_device(bool (*visit)(struct aml_node *device, void *context), void *context)
{
    if (root != NULL) {
        walk(root, visit, context);
    }
}

static void initialize(struct aml_node *scope)
{
    for (struct aml_node *n = scope->child; n != NULL; n = n->next) {
        if (n->kind == N_METHOD || n->kind == N_NAME) {
            continue;
        }
        if (is_device(n)) {
            uint64_t sta = 0x0f;
            if (child_named(n, seg("_STA")) != NULL && !aml_eval_integer(n, "_STA", &sta)) {
                sta = 0;
            }
            if (sta & 1) {
                struct aml_value v;
                if (child_named(n, seg("_INI")) != NULL) {
                    aml_eval(n, "_INI", NULL, 0, &v);
                }
            } else if (!(sta & 8)) {
                continue; /* not there, and neither is anything under it */
            }
        }
        initialize(n);
        aml_release();
    }
}

void aml_initialize_devices(void)
{
    if (root == NULL) {
        return;
    }
    struct aml_value v;
    if (aml_find(NULL, "\\_SB_._INI") != NULL) {
        aml_eval(NULL, "\\_SB_._INI", NULL, 0, &v);
    }
    aml_release();
    initialize(root);
}
