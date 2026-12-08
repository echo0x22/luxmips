/* Client library for vf-companiond's control socket: one request per connection, a strict
 * parser for the JSON reply, and a delivery verdict that says whether the request may have
 * run. Used by vf-companionctl and its tests. */
#ifndef VF_COMPANION_CLIENT_H
#define VF_COMPANION_CLIENT_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define VFCC_REPLY_MAX 1023u
#define VFCC_TIMEOUT_MAX_MS 3000u
#define VFCC_DEFAULT_SOCKET "/run/vf320-companion/control.sock"

enum vfcc_operation {
    VFCC_STATUS, VFCC_LOCAL_MUTE, VFCC_MUTE, VFCC_UNMUTE,
    VFCC_SELECT_AUX, VFCC_SELECT_FIBER
};
enum vfcc_delivery { VFCC_NOT_SENT, VFCC_MAY_HAVE_EXECUTED, VFCC_TERMINAL_REPLY };
enum vfcc_epoch { VFCC_EPOCH_UNRESOLVED, VFCC_EPOCH_VERIFIED, VFCC_EPOCH_POISONED };
enum vfcc_proof { VFCC_PROOF_MISSING, VFCC_PROOF_PLATFORM_RESET };
enum vfcc_source { VFCC_SOURCE_UNKNOWN, VFCC_SOURCE_AUX, VFCC_SOURCE_FIBER };
enum vfcc_error {
    VFCC_ERROR_OK, VFCC_ERROR_EPOCH_UNVERIFIED, VFCC_ERROR_EPOCH_POISONED,
    VFCC_ERROR_DEADLINE, VFCC_ERROR_SEQUENCE_REQUIRED, VFCC_ERROR_INVALID_REQUEST,
    VFCC_ERROR_REQUEST_TOO_LARGE, VFCC_ERROR_NEGATIVE_ACK,
    VFCC_ERROR_INCOMPLETE_INPUT, VFCC_ERROR_IO_OR_BACKEND
};
struct vfcc_instance { uint32_t pid; uint64_t started_ms; };
struct vfcc_reply {
    int32_t target_result; /* Diagnostic target errno; never interpret as host errno. */
    enum vfcc_error error;
    struct vfcc_instance owner;
    enum vfcc_epoch epoch;
    enum vfcc_proof proof;
    enum vfcc_source source;
    uint64_t transaction_id; /* Local owner attempt counter, not a wire sequence. */
    int companion_muted; /* -1 unknown,0 unmuted,1 muted; protocol knowledge only. */
    int32_t local_mute_result;
    uint64_t received_bytes, events;
    uint32_t last_event_command, last_event_length, malformed, unsolicited_acks;
    int wire_result_present;
    int32_t wire_result;
};
struct vfcc_endpoint {
    const char *socket_path;
    uid_t owner_uid; /* Production uses 0. Explicit test endpoints may use the test uid. */
};
struct vfcc_outcome {
    enum vfcc_operation operation;
    enum vfcc_delivery delivery;
    uint64_t started_ms, finished_ms, deadline_ms;
    int terminal_late; /* Valid terminal parsed, but scheduler/parse crossed deadline. */
    struct vfcc_reply reply;
    size_t raw_length;
    char raw[VFCC_REPLY_MAX+1];
};

const char *vfcc_operation_name(enum vfcc_operation);
int vfcc_operation_parse(const char *, enum vfcc_operation *);
const char *vfcc_error_name(enum vfcc_error);
int vfcc_error_errno(enum vfcc_error); /* Stable error -> caller's local errno. */
int vfcc_monotonic_ms(uint64_t *);
/* Strict schema 1 flat JSON, at most 1023 bytes, every known field once, no extras.
 * ASCII wire strings have no escapes. Reordered fields/JSON whitespace allowed.
 * Rejects unknown enums, overflow, mismatched instance PID and acoustic=true.
 * Clears *reply on failure. No I/O and no heap allocation. */
int vfcc_parse_reply(const char *, size_t, struct vfcc_reply *);
/* One synchronous exchange; run on a worker, never the HDMI main event loop.
 * Absolute CLOCK_MONOTONIC deadline must be <= now + 3000 ms. No retries, UART,
 * shell, stateful connection, or ownership assertion. SO_PEERCRED uid checked.
 * Return 0 ONLY for a valid terminal owner reply (including a negative owner
 * result). A negative return is local transport/parse failure; after any send
 * attempt delivery is conservatively MAY_HAVE_EXECUTED, never terminal failure.
 * Do not call vf_hdmi_complete for that state: an unmute may still execute.
 * Scheduler/kernel latency cannot be preempted. A received valid reply remains
 * terminal even if parsing/rescheduling finishes late; terminal_late reports it.
 * Generation/sequence/deadline ownership and late-completion cleanup stay with
 * the caller. Never retry unknown completion automatically. */
int vfcc_exchange(const struct vfcc_endpoint *, enum vfcc_operation,
                  uint64_t deadline_ms, struct vfcc_outcome *);
/* Conservative confirmation for this exact completed C7/C8 operation only.
 * STATUS/LOCAL_MUTE, quarantine, transport failure, and local ALSA success are
 * never companion confirmation. Even true does not establish acoustic output. */
int vfcc_companion_confirmed(const struct vfcc_outcome *);
#endif
