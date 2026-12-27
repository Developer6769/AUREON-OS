/*
 * lib/acpi/aml.h - A small interpreter for ACPI Machine Language (AML), the
 * bytecode in the DSDT and SSDTs that describes a machine's devices and how
 * to work them: here, mostly enough to run a laptop battery's _STA, _BIF,
 * _BIX and _BST and an AC adapter's _PSR.
 *
 * Tables are run once to build the namespace; methods run on demand. Field
 * reads and writes go to the host (I/O ports, memory, PCI configuration
 * space, the embedded controller). Missing: Load and LoadTable, real
 * mutexes and events, the global lock, SMBus and other address spaces,
 * notifications.
 *
 * Values that methods return, and everything else made while running, are
 * kept until aml_release(); values stored in named objects are kept.
 */
#ifndef AUREON_LIB_AML_H
#define AUREON_LIB_AML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Address spaces of operation regions. */
#define AML_SPACE_MEMORY 0
#define AML_SPACE_IO     1
#define AML_SPACE_PCI    2
#define AML_SPACE_EC     3

struct aml_host {
    /* Zeroed memory, or NULL; and freeing it. */
    void *(*alloc)(size_t size);
    void (*free)(void *pointer);
    /* Read or write `bits` (8, 16, 32 or 64) at `address` in `space`. For
     * PCI, `pci` is bus << 16 | device << 8 | function and `address` the
     * register's offset. Unknown spaces read as 0. */
    uint64_t (*read)(uint8_t space, uint32_t pci, uint64_t address, unsigned int bits);
    void (*write)(uint8_t space, uint32_t pci, uint64_t address, unsigned int bits, uint64_t value);
    void (*sleep_ms)(uint64_t ms);
    void (*stall_us)(uint64_t us);
    uint64_t (*timer_100ns)(void); /* for Timer */
};

enum aml_type {
    AML_NONE,
    AML_INTEGER,
    AML_STRING,
    AML_BUFFER,
    AML_PACKAGE,
    AML_REFERENCE,
};

struct aml_node;

struct aml_value {
    uint8_t type;    /* enum aml_type */
    uint8_t flags;   /* internal */
    uint8_t ref;     /* internal: the kind of reference */
    uint32_t index;  /* internal: a byte's index, for a reference into a buffer */
    uint32_t length; /* string (without the NUL) or buffer bytes, package items */
    union {
        uint64_t integer;
        uint8_t *bytes; /* a string's are NUL-terminated */
        struct aml_value *items;
        struct aml_node *node;
        struct aml_value *slot;
    };
};

/* Start over with an empty namespace (the predefined scopes, _OSI, _OS,
 * _REV, _GL). */
void aml_init(const struct aml_host *host);

/* Run a DSDT or SSDT, header included, into the namespace. The table must
 * stay in memory: methods run from it. False if anything failed (what could
 * be loaded is kept). */
bool aml_load_table(const uint8_t *table, size_t length);

/* Named objects in the namespace. */
size_t aml_node_count(void);

/* The node at `path` from `scope` (NULL: the root), such as "\\_SB.BAT0" or
 * "_BST" (only under `scope`: not searched for above it). NULL if there
 * is none. */
struct aml_node *aml_find(struct aml_node *scope, const char *path);

/* The node's path, such as "\\_SB_.BAT0". */
void aml_path(const struct aml_node *node, char *out, size_t size);

/* Evaluate `path` from `scope`: run a method (with `args`), or read a named
 * object. False if there is no such object or it failed. */
bool aml_eval(struct aml_node *scope, const char *path, const struct aml_value *args, size_t argc,
              struct aml_value *result);

/* A value as an integer (through a reference, from a buffer or a
 * hexadecimal string). */
bool aml_integer(const struct aml_value *v, uint64_t *out);

/* Same as aml_eval, as an integer. */
bool aml_eval_integer(struct aml_node *scope, const char *path, uint64_t *out);

/* Whether a device's _HID or _CID is `id`, such as "PNP0C0A". */
bool aml_device_is(struct aml_node *device, const char *id);

/* Call `visit` for each device (and processor, thermal zone, power
 * resource) in namespace order; stops when it returns false. */
void aml_for_each_device(bool (*visit)(struct aml_node *device, void *context), void *context);

/* Run \_SB._INI, then _INI of each device present by its _STA, as the
 * ACPI specification orders it. */
void aml_initialize_devices(void);

/* Free what running made: values evaluated since the last call. */
void aml_release(void);

#endif /* AUREON_LIB_AML_H */
