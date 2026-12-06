#ifndef CHIMERA_LOCK_BRIDGE_H
#define CHIMERA_LOCK_BRIDGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One outstanding ownership request per compute node.
 * All calls (including open/close) belong to a single protocol thread.
 * No page, transaction, or native lock state is touched by this bridge. */
typedef struct chimera_lock chimera_lock;

enum chimera_lock_result {
    CHIMERA_LOCK_ERROR = -1,
    CHIMERA_LOCK_PENDING = 0,
    CHIMERA_LOCK_OK = 1,
};

enum chimera_lock_event {
    CHIMERA_LOCK_NO_EVENT = 0,
    CHIMERA_LOCK_ACQUIRED = 1,
    CHIMERA_LOCK_RELEASED = 2, /* local completion, not retirement ACK */
    CHIMERA_LOCK_STOPPED = 3,
};

/* Blocking connection bootstrap / READY barrier. Replica IDs are ordered,
 * with the leader first. The ID of a compute node must not be a replica ID. */
chimera_lock *chimera_lock_open_many(const char *backend, unsigned self, const char *peers,
                                     unsigned tcp_port, const char *device, unsigned ib_port,
                                     const unsigned *replicas, unsigned replica_count,
                                     unsigned lock_count);
int chimera_lock_acquire_id(chimera_lock *lock, unsigned lock_id);
/* Release only after the protected write is visible. */
int chimera_lock_release(chimera_lock *lock);
int chimera_lock_poll(chimera_lock *lock);
/* Stop only after the final Released. Poll through Stopped before close. */
int chimera_lock_stop(chimera_lock *lock);
void chimera_lock_close(chimera_lock *lock);
/* Protocol failures are terminal for the experiment, not retryable. The error
 * remains available until the next failure on this thread. */
const char *chimera_lock_error(void);

#ifdef __cplusplus
}
#endif
#endif
