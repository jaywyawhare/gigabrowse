#ifndef WEB_IDB_H
#define WEB_IDB_H
#include "fetch.h"
#include <stdatomic.h>

typedef struct Ent {
    u32 kn, vn, split;
    char b[];
} Ent;

typedef struct Chunk {
    u32 n;
    Ent* e[256];
} Chunk;

typedef struct Tree {
    VEC(Chunk*) c;
    u64 count, bytes;
    u32 id;
} Tree;

typedef struct Pos {
    size_t c;
    u32 i;
} Pos;

typedef struct Range {
    Buf lo, hi;
    bool has_lo, has_hi;
} Range;

/**
 * Return the key of an entry, borrowed from it.
 * @param e (const Ent*)
 * @return (Str)
 */
static inline Str ent_key(const Ent* e) { return str_n(e->b, e->kn); }

/**
 * Return the value of an entry, borrowed from it.
 * @param e (const Ent*)
 * @return (Str)
 */
static inline Str ent_val(const Ent* e) { return str_n(e->b + e->kn, e->vn); }

Pos tree_seek(const Tree* t, Str key);
Ent* tree_at(const Tree* t, Pos p);
Pos tree_next(const Tree* t, Pos p);
bool tree_prev(const Tree* t, Pos* p);
Ent* tree_get(const Tree* t, Str key);

typedef struct KeyPath {
    bool set, array;
    VEC(Str) p;
} KeyPath;

typedef struct Index {
    Tree t, rev;
    Str name;
    KeyPath kp;
    bool unique, multi, dead, ready;
    atomic_int refs;
} Index;

typedef struct Store {
    Tree t;
    Str name;
    KeyPath kp;
    bool autoinc, dead;
    f64 gen;
    VEC(Index*) ix;
    atomic_int refs;
} Store;
typedef struct Db Db;

typedef struct Conn {
    u64 id;
    Db* db;
    Web* w;
    WebInbox* in;
    bool closing, gone, owes, resting;
    int ntx;
    void* js;
} Conn;

typedef struct Undo {
    u8 kind;
    Tree* t;
    Ent* e;
    Buf key;
    Store* s;
    Index* ix;
    Str name;
    f64 gen;
    u32 split;
} Undo;

typedef struct Tx {
    u64 id;
    Db* db;
    Conn* conn;
    int mode;
    VEC(Store*) scope;
    bool started;
    u64 from;
    VEC(Undo) undo;
    u64 old_version;
    bool was_there;
} Tx;

typedef struct OpenReq {
    u64 id;
    Db* db;
    Web* w;
    WebInbox* in;
    bool del, has_version;
    u64 version, old_version;
    int stage, acks;
    Conn* conn;
    Tx* tx;
    void* js;
} OpenReq;

enum { TX_RO, TX_RW, TX_CHANGE };

struct Db {
    Str dir, origin, name, path;
    bool loaded, exists;
    bool held;
    u64 version;
    VEC(Store*) stores;
    VEC(Conn*) conns;
    VEC(OpenReq*) queue;
    VEC(Tx*) txs;
    u32 next_tree;
    u64 file_size, bytes;
    u64 sure;
};

typedef enum {
    MSG_TX_START,
    MSG_OPENED,
    MSG_VERSION_ERROR,
    MSG_UPGRADE,
    MSG_BLOCKED,
    MSG_DELETED,
    MSG_VERSIONCHANGE
} IdbMsg;

void idb_told(Web* w, IdbMsg m, u64 id, u64 old_version, u64 new_version, bool has_new);

void idb_lock(void);
void idb_unlock(void);
Db* idb_db(Str dir, Str origin, Str name);
u64 idb_others(const Db* db);
u64 idb_id(void);
void idb_advance(Db* db);
void idb_conn_close(Conn* c);
void idb_conn_ack(Conn* c);
void idb_conn_free(Conn* c);
void idb_open(Db* db, OpenReq* r);
void idb_open_over(OpenReq* r);
Conn* idb_conn_new(Db* db, OpenReq* r);
Tx* idb_tx_new(Conn* c, int mode);
void idb_tx_queue(Tx* t);
bool idb_tx_commit(Tx* t);
void idb_tx_abort(Tx* t);
void idb_undo_to(Tx* t, size_t mark);
void idb_put(Tx* t, Tree* tree, Str key, u32 split, Str val);
bool idb_del(Tx* t, Tree* tree, Str key);
void idb_set_gen(Tx* t, Store* s, f64 gen);
Store* idb_store_find(Db* db, Str name);
Index* idb_index_find(Store* s, Str name);
Store* idb_store_new(Tx* t, Str name);
void idb_store_drop(Tx* t, Store* s);
void idb_store_rename(Tx* t, Store* s, Str name);
Index* idb_index_new(Tx* t, Store* s, Str name);
void idb_index_drop(Tx* t, Store* s, Index* ix);
void idb_index_rename(Tx* t, Store* s, Index* ix, Str name);
u64 idb_usage(Str dir, Str origin);
void idb_count_bytes(Db* db);

typedef struct DbInfo {
    Str name;
    u64 version;
} DbInfo;

typedef VEC(DbInfo) DbInfos;
void idb_list(Str dir, Str origin, DbInfos* out);
bool idb_origin(Web* w, Buf* o);
void idb_drop_record(Tx* t, Store* s, Str pk, Buf* tmp);
void idb_store_unref(Store* s);
void idb_index_unref(Index* ix);

bool idb_key(JSContext* cx, JSValue v, Buf* out, int depth);
JSValue idb_key_js(Web* w, Str key);
size_t idb_key_len(Str s);
bool idb_keypath_ok(Str p);
JSValue idb_keypath_js(Web* w, const KeyPath* kp);
int idb_eval(Web* w, JSValue v, const KeyPath* kp, JSValue* out);
bool idb_can_inject(Web* w, JSValue v, Str path);
bool idb_inject(Web* w, JSValue v, Str path, JSValue key);
#endif
