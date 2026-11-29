#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "quickjs.h"
#include "kobako_class_registry.h"

// globalThis.kobako — the common JS API surface described in docs/api/common-api.md.
//
// This is stage A of that document and covers only the shared foundation:
// apiVersion, device.info, capabilities and cancel, plus the KobakoError shape
// every later API is expected to reject and throw with. The legacy
// ui.createNode globals this once sat beside have been removed from the
// firmware; drawing is kobako.kasane's.
//
// Everything in this header runs on the JS owner task. The registry itself is
// plain data and may be filled in from any task before a session starts, but
// kobako_api_capability_changed() calls into JS and must not be reached from an
// ISR, a driver task or a worker.

#define KOBAKO_API_VERSION "0.2.0"

// The common error codes of docs/api/common-api.md section 4. The JS side sees the
// same strings through kobako.errorCodes.
#define KOBAKO_ERR_INVALID_ARGUMENT  "INVALID_ARGUMENT"
#define KOBAKO_ERR_UNSUPPORTED       "UNSUPPORTED"
#define KOBAKO_ERR_NOT_AVAILABLE     "NOT_AVAILABLE"
#define KOBAKO_ERR_PERMISSION_DENIED "PERMISSION_DENIED"
#define KOBAKO_ERR_BUSY              "BUSY"
#define KOBAKO_ERR_LIMIT_EXCEEDED    "LIMIT_EXCEEDED"
#define KOBAKO_ERR_OUT_OF_MEMORY     "OUT_OF_MEMORY"
#define KOBAKO_ERR_TIMEOUT           "TIMEOUT"
#define KOBAKO_ERR_CANCELLED         "CANCELLED"
#define KOBAKO_ERR_CLOSED            "CLOSED"
#define KOBAKO_ERR_DISCONNECTED      "DISCONNECTED"
#define KOBAKO_ERR_NOT_FOUND         "NOT_FOUND"
#define KOBAKO_ERR_CORRUPT_DATA      "CORRUPT_DATA"
#define KOBAKO_ERR_IO_ERROR          "IO_ERROR"
#define KOBAKO_ERR_AUTH_FAILED       "AUTH_FAILED"
#define KOBAKO_ERR_TLS_ERROR         "TLS_ERROR"
#define KOBAKO_ERR_CONFLICT          "CONFLICT"

// outcome values. Omit for operations that changed nothing observable.
#define KOBAKO_OUTCOME_NOT_APPLIED "not-applied"
#define KOBAKO_OUTCOME_APPLIED     "applied"
#define KOBAKO_OUTCOME_UNKNOWN     "unknown"

// Reason strings for capability.reason. Any short upper-case token works; these
// are the ones the document names.
#define KOBAKO_REASON_NO_DEVICE       "NO_DEVICE"
#define KOBAKO_REASON_DISABLED        "DISABLED"
#define KOBAKO_REASON_BUSY            "BUSY"
#define KOBAKO_REASON_NOT_IMPLEMENTED "NOT_IMPLEMENTED"

typedef enum {
    KOBAKO_LIMIT_END = 0,   // terminates a limits array
    KOBAKO_LIMIT_INT,
    KOBAKO_LIMIT_TEXT,
    KOBAKO_LIMIT_FLAG,
} kobako_limit_kind_t;

// One entry of Capability.limits. Arrays are static const and end with a zeroed
// element, so a limits table costs flash only.
typedef struct {
    const char         *name;
    kobako_limit_kind_t kind;
    int32_t             number;     // INT value, or FLAG as 0/1
    const char         *text;       // TEXT value
} kobako_limit_t;

typedef struct kobako_capability kobako_capability_t;

// Optional live check. Called on the JS task for every capabilities.get().
// `available` starts at the static value and `reason` at the static reason;
// write either to report the current state. Keep it cheap and side-effect free:
// the document treats available as an observation, not a reservation.
//
// That distinction has teeth now that namespaces are built on first read. A
// probe answering available=true says the device, the setting and the room were
// there when it was asked; the namespace is allocated at a later instant, and
// on this board the free heap moves between the two. So an app can be told a
// capability is available and still get OUT_OF_MEMORY from the read that would
// use it. Both answers are honest -- they are answers to different questions at
// different moments -- and section 4 has the code for the second. Do not make a
// probe reserve anything to close the gap: it is called on every get(), by apps
// that are only asking.
typedef void (*kobako_capability_probe_fn)(const kobako_capability_t *cap,
                                           bool *available,
                                           const char **reason);

struct kobako_capability {
    const char                *name;        // "sensors.imu" etc. Not copied.
    bool                       supported;   // implemented in this firmware
    bool                       available;   // static fallback when probe is NULL
    const char                *reason;      // static fallback, NULL for none
    const kobako_limit_t      *limits;      // optional, NULL for {}
    kobako_capability_probe_fn probe;       // optional
    void                      *user_data;
};

// Publishes a capability, replacing any entry with the same name. The struct
// must outlive the registration; point it at a static const. Safe to call
// before a session starts. Returns ESP_ERR_NO_MEM when the table is full.
//
// This is C data -- a pointer into a table -- and costs the guest nothing, so
// it stays eager while the namespaces below do not. That is deliberate: an app
// feature-tests before it instantiates, and a capabilities.get() that had to
// build kobako.net in order to say whether net.http exists would defeat the
// whole point of asking.
//
// The consequence, which is not a contradiction but is worth knowing: get()
// can answer supported=true, available=true and the read of the namespace a
// moment later can still fail with OUT_OF_MEMORY. `available` is an
// observation at the instant it is taken, and the allocation happens at a
// different instant on a device whose free heap moves during a run. Section 4
// has the code for the second answer; an app that treats the first as a
// reservation has misread it.
esp_err_t kobako_api_register(const kobako_capability_t *capability);

// Section 2's supported flag for one name, without building a JS value for it.
// app_registry.c's admission check is the caller: an app that needs a
// capability this firmware does not implement is refused before it starts, and
// that decision is made in C before there is a realm to ask through.
bool kobako_api_supported(const char *name);

// ------------------------------------------------------------ lazy namespaces
//
// Every kobako.* namespace used to be built at session start, so an app paid
// for all of them and touched two. Measured: apps/hello/main.js sat at 102,272
// bytes of guest heap against a 147,456 cap, where the same source measured
// 85,602 before any of these surfaces existed -- and the pet app stopped
// parsing at all.
//
// A namespace is now built the first time the app reads it. The root carries an
// accessor per name; the first read runs the contributors below, replaces the
// accessor with the plain enumerable value it produced, and every read after
// that is an ordinary property lookup that never reaches C. An app that reads
// two namespaces pays for two.

// Adds to a namespace that is being built. `ns` is the object the property will
// become; fill it in and return ESP_OK. It is NOT owned by the contributor and
// must not be freed. More than one contributor may register the same name --
// kobako_input.c makes kobako.input and kobako_text.c adds to it -- and they run in the
// order they registered.
//
// Return anything but ESP_OK when the namespace cannot be built: the partial
// object is thrown away and the app receives a KobakoError with
// OUT_OF_MEMORY and this namespace as its operation. The accessor survives, so
// a later read tries again -- which is the honest thing when what failed was an
// allocation and not the request.
typedef esp_err_t (*kobako_namespace_fn)(JSContext *ctx, JSValueConst ns,
                                         void *user);

// Registers a contributor to kobako.<name>, defining the accessor if this is
// the first for that name. Call from a surface's _install(); the table is
// cleared by kobako_api_install(), so every session registers afresh.
esp_err_t kobako_api_lazy(JSContext *ctx, const char *name,
                          kobako_namespace_fn contribute, void *user);

// Tells subscribers that a capability's observable state moved. No-op when no
// realm is live. JS owner task only.
void kobako_api_capability_changed(const char *name);

// Registers globalThis.kobako. Pass to kobako_guest_quickjs_install_once().
esp_err_t kobako_api_install(JSContext *ctx, void *user_data);

// The kobako root. Returns JS_UNDEFINED when the API is not installed; the
// caller frees the value.
//
// No longer the way to add a namespace -- kobako_api_lazy() is -- and reading a
// namespace off this is now a way to build one by accident: the property is an
// accessor until its first read. Nothing in main/ calls this outside
// kobako_api.c any more, and a new call site should be a contributor instead.
JSValue kobako_api_root(JSContext *ctx);

// Builds a KobakoError. `message` may be NULL, in which case the code is used.
// `outcome` may be NULL to leave the property off. kobako_api_throw() is the
// same thing already thrown, for synchronous functions; the plain form is what
// a Promise rejection wants.
JSValue kobako_api_error(JSContext *ctx, const char *code, const char *operation,
                         const char *message, bool retryable, const char *outcome);
JSValue kobako_api_throw(JSContext *ctx, const char *code, const char *operation,
                         const char *message, bool retryable, const char *outcome);

// Cancel tokens are host-made opaque objects; JS cannot forge one. Use these to
// validate an Options.cancel and to poll it.
bool kobako_api_is_cancel_token(JSValueConst value);
bool kobako_api_cancel_requested(JSValueConst token);

#define KOBAKO_ASYNC_MAX_TIMEOUT_MS 30000
typedef struct {
    int32_t timeout_ms;    // 0 when omitted
    JSValue cancel;        // the caller owns the token on success
    bool cancelled;
} kobako_async_options_t;

// Returns JS_UNDEFINED on success, or the rejection/exception to return to JS.
// null_timeout_is_absent preserves the Bridge's treatment of a null timeout.
JSValue kobako_api_take_async_options(JSContext *ctx, JSValueConst value,
                                     const char *operation, bool null_timeout_is_absent,
                                     kobako_async_options_t *out);

// Strict validation for text crossing the JS API boundary.
bool kobako_api_valid_text(const char *text, size_t length);

// Section 4 puts argument errors from a Promise-returning method into the
// rejection rather than a throw, so a surface whose work is synchronous still
// has to hand back a Promise. kobako_api_settled() builds one that is already
// settled with `value` (which it takes over), and kobako_api_reject() is the
// same thing carrying a KobakoError. At the guest's limit it returns
// JS_EXCEPTION with `value` already freed; a caller whose value stands for
// something native (a File's slot) must release that itself.
JSValue kobako_api_settled(JSContext *ctx, JSValue value, bool rejected);
JSValue kobako_api_reject(JSContext *ctx, const char *code, const char *operation,
                          const char *message, bool retryable, const char *outcome);

// ------------------------------------------------------------- subscriptions
//
// capabilities.onChange, sensors.imu.watch and power.onChange were the same
// bookkeeping three times over: a fixed table of slots, a handle that makes
// close() idempotent, and a delivery loop that survives a listener closing
// subscriptions from inside its own call. That bookkeeping lives here now, and
// a surface is left with its payload and its own pacing.
//
// The slot array belongs to the surface, so per-subscription state the surface
// needs -- a watch's period, a poll's freshness -- stays in a parallel array of
// its own indexed by the same slot number.
//
// Everything here runs on the JS owner task.

typedef struct {
    JSValue  callback;   // JS_UNDEFINED when the slot is free
    uint32_t handle;     // 0 marks a free slot
} kobako_sub_slot_t;

typedef struct kobako_sub_table kobako_sub_table_t;

// Called after a slot opened or closed, so a surface can follow demand for the
// hardware its subscriptions drive. Optional.
typedef void (*kobako_sub_changed_fn)(kobako_sub_table_t *table);

struct kobako_sub_table {
    kobako_sub_slot_t    *slots;    // the surface's array; not owned
    int                   count;
    JSContext            *ctx;      // the realm the callbacks belong to
    const char           *tag;      // ESP log tag for a listener that throws
    const char           *what;     // "watch", "onChange", ... for that same line
    // Whether a listener that throws loses its subscription. The two polled
    // surfaces say yes: a listener throwing every frame would otherwise fill
    // the log and keep costing a call for as long as the program runs.
    // capabilities.onChange says no -- it fires only when a capability moves,
    // so there is no runaway to stop -- and that difference is deliberate.
    bool                  close_on_throw;
    kobako_sub_changed_fn changed;
    void                 *user;     // for `changed`
    unsigned              open;     // slots in use
    uint32_t              next_handle;
};

// Opens a slot and builds the Subscription of section 4, whose close() is bound
// to both the slot and the handle that slot held. Throws rather than rejects:
// every onChange and watch on this host is a synchronous function. `operation`
// and `full` name the LIMIT_EXCEEDED refusal when the table has no free slot.
// `slot_out` may be NULL; when it is not, it receives the slot the surface
// should fill its own parallel entry for.
JSValue kobako_api_sub_open(JSContext *ctx, kobako_sub_table_t *table,
                            JSValueConst listener, const char *operation,
                            const char *full, int *slot_out);

// Closes one slot, or every slot. Both are idempotent and both run `changed`.
void kobako_api_sub_close(kobako_sub_table_t *table, int slot);
void kobako_api_sub_close_all(kobako_sub_table_t *table);

// Subscriptions open across every surface's table. A session without frame()
// stays alive while any is open (docs/vm/event-loop-design.md sec.4.2), the way
// Node keeps a process alive for a listening handle. kobako_api_reset() zeroes
// it, since the surfaces' own resets may close their tables before or after it.
unsigned kobako_api_sub_live(void);

// Builds the payload one listener is about to receive. Return false to skip
// this slot for this round -- that is where a surface's pacing lives.
typedef bool (*kobako_sub_payload_fn)(JSContext *ctx, int slot, void *user,
                                      JSValue *payload);

// Delivers to every open listener. A listener may close subscriptions, this one
// included, during its own call, so each slot is re-read and its callback held
// across the call.
void kobako_api_sub_deliver(kobako_sub_table_t *table,
                            kobako_sub_payload_fn build, void *user);

// For a surface whose table hangs off a GC-marked hub object: a listener that
// closes over its own namespace makes a cycle back to it, and marking lets the
// collector break that.
void kobako_api_sub_mark(kobako_sub_table_t *table, JSRuntime *rt,
                         JS_MarkFunc *mark);


// --------------------------------------------------------------- class ids
//
// A CLASS ID BELONGS TO ONE RUNTIME, and every surface here got that wrong the
// same way. kobako_net.c said it out loud -- "JS_NewClassID assigns once for
// the process" -- and quickjs-ng does not work that way:
//
//     JSClassID JS_NewClassID(JSRuntime *rt, JSClassID *pclass_id) {
//         if (*pclass_id == 0) *pclass_id = rt->js_class_id_alloc++;
//         return *pclass_id;
//     }
//
// The counter is PER RUNTIME and restarts with each session, while the static
// keeps whatever a previous session gave it. So a class that is built for the
// first time in a later session is handed a low, fresh number -- and that
// number may already belong to a class whose static was filled in earlier and
// which has already registered in this runtime. JS_NewClass1 then refuses:
//
//     if (class_id < rt->class_count && rt->class_array[class_id].class_id)
//         return -1;
//
// It stayed hidden because it needs two sessions with DIFFERENT surface sets to
// collide, which is exactly what an overlay session is: eight surfaces where a
// foreground app installs sixteen. On the board it appeared as
// "kobako.fs could not be built: ESP_FAIL" with file_class=65, on a guest using
// 97,952 bytes of a 163,840-byte ceiling -- so the message the guest saw, "no
// memory to build this namespace", was about the wrong thing entirely.
//
// The fix is to ask THIS runtime for the id. Call this before JS_NewClassID and
// the static is cleared whenever the runtime changed, so the id always comes
// from the counter that is going to validate it.
//
// It also makes the registration idempotent within a session, which matters
// because kobako_api_lazy() deliberately retries a failed build: without the
// owner check the second attempt would find the class already registered and
// fail for a reason that had nothing to do with the first failure.
//
// Comparing runtime POINTERS is not enough on its own: the next session's
// runtime is allocated right after the last one was freed, and can land at the
// same address. The owner check then says "registered" for a runtime whose
// class table has never seen the id, and the first JS_SetClassProto asserts
// (class_id < class_count) and reboots the board -- seen as the boot overlay
// followed by a USB diagnostic. So every owner handed in here is remembered,
// and kobako_api_reset(), which app_stop() calls before the guest is
// destroyed, forgets them all. Within one session the pointer is sound.
// The zero-initialized owner descriptor must stay alive until reset/forget;
// surface statics supply their own links, so there is no fixed owner capacity
// or registration allocation. Only the owner task may touch this registry.
// The process has one active guest; simultaneous runtimes cannot share these
// static class IDs. Reset preserves IDs until old-runtime finalizers retire.
bool kobako_api_class_ready(JSRuntime *rt, kobako_class_owner_t *owner, JSClassID *id);
// Forget one surface at its teardown boundary; the descriptor may be reused.
// This does not destroy a JS class, change its ID, or free a runtime.
void kobako_api_class_forget(kobako_class_owner_t *owner);

// --------------------------------------------------------- async completions
//
// A driver task -- or an ISR -- finishes work and posts a status; the JS task
// turns that into a Promise resolution in kobako_api_pump(), because section 5
// forbids anything but the JS owner task from touching QuickJS.
//
// The request number is the appSessionId, generation and requestId of section 5
// rolled into one number, and this is the place that says so. Its low bits are
// the index of the slot it owns, so posting a completion is a lookup and two
// atomic stores with no queue to overflow and nothing to drop -- section 5 asks
// the completion path not to lose a settlement quietly. The high bits come from
// a counter that is NEVER reset: not by kobako_api_reset(), not by a new
// session. A request number is therefore unique for the life of the firmware
// run, so a driver still working for a session that has ended posts a number
// that matches no slot and its completion is simply never read. That is how an
// ended session's results are discarded, and it is why nothing has to chase a
// worker down. Do not "tidy" the counter into being reset per session.

typedef uint32_t kobako_request_t;   // 0 is never a valid request

// The status a driver posts. 0 means the work ran to completion; every other
// value is the driver's own, and only the surface that started it knows what it
// means.
#define KOBAKO_STATUS_OK 0

typedef struct {
    // Builds what the Promise settles with, and takes over the value's life.
    // `status` is what the driver posted. `stop_code` is NULL unless the host
    // asked the work to stop early, in which case it is the KobakoError code
    // that stop was made for -- and the status still says whether the work had
    // already finished by then, which is what an honest outcome needs.
    JSValue (*settle)(JSContext *ctx, void *user, int32_t status,
                      const char *stop_code, bool *rejected);
    // Asks the driver to stop, for a cancelled token, an expired deadline or a
    // session that is ending. The Promise is not settled here: section 4 gives
    // the host the wait for the native stop, and the driver still owns the
    // request until its completion lands. Optional.
    void (*stop)(void *user, const char *code);
    // Runs after the slot is free, settled or not. Optional.
    void (*release)(void *user);
} kobako_promise_ops_t;

// Claims a slot and its request number without touching JS, so a driver can be
// started -- and can finish -- before the Promise exists. Returns 0 when every
// slot is in flight. Follow it with exactly one of _arm or _abandon.
kobako_request_t kobako_api_promise_open(void);

// Gives a claimed slot back without settling anything. For a call that failed
// between _open and _arm; the driver's completion then matches no request.
void kobako_api_promise_abandon(kobako_request_t request);

// Builds the Promise the app receives and arms the slot. Takes over `cancel`
// (JS_UNDEFINED when the call passed no token) either way. On failure the slot
// is given back and the exception is returned; stopping the driver is the
// caller's to do, because only it holds the handle the driver was started with.
JSValue kobako_api_promise_arm(JSContext *ctx, kobako_request_t request,
                               const kobako_promise_ops_t *ops, void *user,
                               JSValue cancel, int64_t deadline_us);

// Posts a driver's outcome. Safe from any task and from an ISR: it takes no
// lock, allocates nothing, never blocks and touches no JS value -- one load and
// two atomic stores into a slot this request already owns. An ISR must still do
// nothing else with the API.
//
// The one cost worth knowing: this lives in flash, not IRAM, so an interrupt
// that can fire while the cache is off -- an ESP_INTR_FLAG_IRAM handler during
// a flash write -- must not call it. Such a handler should hand the request to
// a task that does. Nothing needs this today; the day something does, the fix
// is an IRAM_ATTR on this function alone, not a queue.
void kobako_api_complete(kobako_request_t request, int32_t status);

// Settles what the drivers finished, and enforces cancel and timeoutMs for what
// they have not. Call once per frame from the JS task. Costs one load and one
// branch when nothing is in flight.
void kobako_api_pump(void);
// Resident suspension: stop every armed operation with `code`; each settles on a
// later kobako_api_pump() once its driver posts. kobako_api_open_count() is the
// number of slots still claimed.
void kobako_api_cancel_all(const char *code);
unsigned kobako_api_open_count(void);

// Ends the session's promises: each is asked to stop and its resolvers are
// released without settling, there being nobody left to settle to. Call from
// the JS task while the guest is still alive -- app_stop() before it destroys
// the guest -- next to the surfaces' own resets.
void kobako_api_reset(void);

// Native functions created between these two do not join the display task
// before they run (docs/perf/two-core-pipeline.md sec.7.2). Everything a
// surface creates joins unless it is inside such a span, so a span is a
// claim: the functions in it never read or write what a present in flight
// reads (sec.1.2). Function lists keep the mark they were registered under
// however late they are first read.
static inline JSCFunctionMark kobako_nojoin_begin(JSContext *ctx) {
    return JS_SetCFunctionMark(JS_GetRuntime(ctx),false);
}
static inline void kobako_nojoin_end(JSContext *ctx, JSCFunctionMark saved) {
    JS_RestoreCFunctionMark(JS_GetRuntime(ctx),saved);
}
