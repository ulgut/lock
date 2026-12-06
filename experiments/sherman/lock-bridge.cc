#include "lock-bridge.h"
#include "lock/bench/client.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>

struct chimera_lock {
    enum State { Idle, Acquiring, Owned, Releasing, Stopping, Stopped, Failed };
    lock::rdma::Transport transport;
    lock::ClientEngine client;
    std::vector<lock::LockEvent> events;
    const std::thread::id thread = std::this_thread::get_id();
    State state = Idle;
    lock::RequestId request = 0;
    lock::LockId lock_id = 0;

    // Construct ClientEngine only after the transport has connected its peers.
    chimera_lock(const lock::rdma::Config &transport_config,
                 const lock::ClientConfig &client_config)
        : transport(transport_config), client(connect(), client_config) {
        events.reserve(2);
        client.start_external();
    }

  private:
    lock::rdma::Transport &connect() {
        transport.connect();
        return transport;
    }
};

namespace {
thread_local char error[512] = {};

void record_error(const char *message) noexcept {
    std::snprintf(error, sizeof(error), "%s", message);
}

template <typename Action> int on_thread(chimera_lock *handle, Action action) noexcept {
    if (!handle || handle->thread != std::this_thread::get_id()) {
        record_error("invalid lock handle or protocol thread");
        return CHIMERA_LOCK_ERROR;
    }
    if (handle->state == chimera_lock::Failed) {
        return CHIMERA_LOCK_ERROR;
    }
    try {
        return action(*handle);
    } catch (const std::exception &e) {
        record_error(e.what());
    } catch (...) {
        record_error("unexpected lock protocol failure");
    }
    handle->state = chimera_lock::Failed;
    return CHIMERA_LOCK_ERROR;
}
} // namespace

extern "C" chimera_lock *chimera_lock_open_many(const char *backend, unsigned self,
                                                const char *peers, unsigned tcp_port,
                                                const char *device, unsigned ib_port,
                                                const unsigned *replicas, unsigned replica_count,
                                                unsigned lock_count) {
    try {
        if (!backend || !peers || !device || !self || !tcp_port || tcp_port > 65535 || !ib_port ||
            ib_port > 255 || !replicas || !replica_count || replica_count > 3 || !lock_count ||
            lock_count > 1000)
            throw std::invalid_argument("invalid external lock configuration");
        lock::ClientConfig cfg;
        cfg.backend = lock::parse_backend(backend);
        if (cfg.backend != lock::Backend::Cas && replica_count != 3)
            throw std::invalid_argument("Mu and Handoff require three replicas");
        cfg.self = self;
        cfg.external_work = true;
        cfg.lock_count = lock_count;
        for (unsigned i = 0; i < replica_count; ++i) {
            if (!replicas[i] || replicas[i] == self ||
                std::find(cfg.replicas.begin(), cfg.replicas.end(), replicas[i]) !=
                    cfg.replicas.end())
                throw std::invalid_argument("invalid or duplicate replica ID");
            cfg.replicas.push_back(replicas[i]);
        }
        lock::rdma::Config transport;
        transport.self = self;
        transport.peers = lock::rdma::parse_peers(peers);
        transport.tcp_port = tcp_port;
        transport.device = device;
        transport.ib_port = ib_port;
        if (cfg.backend != lock::Backend::Cas)
            transport.client_lane_peers = {cfg.replicas.front()};
        return std::make_unique<chimera_lock>(transport, cfg).release();
    } catch (const std::exception &e) {
        record_error(e.what());
    } catch (...) {
        record_error("unexpected lock connection failure");
    }
    return nullptr;
}

extern "C" int chimera_lock_acquire_id(chimera_lock *handle, unsigned lock_id) {
    return on_thread(handle, [lock_id](chimera_lock &h) {
        if (h.state != chimera_lock::Idle) {
            throw std::logic_error("acquire outside Idle");
        }
        if (lock_id >= 1000) {
            throw std::out_of_range("invalid lock ID");
        }
        auto request = h.client.acquire_external(static_cast<lock::LockId>(lock_id));
        if (!request) {
            return CHIMERA_LOCK_PENDING;
        }
        h.request = *request;
        h.lock_id = static_cast<lock::LockId>(lock_id);
        h.state = chimera_lock::Acquiring;
        return CHIMERA_LOCK_OK;
    });
}

extern "C" int chimera_lock_release(chimera_lock *handle) {
    return on_thread(handle, [](chimera_lock &h) {
        if (h.state != chimera_lock::Owned)
            throw std::logic_error("release without ownership");
        h.client.release_external(h.request);
        h.state = chimera_lock::Releasing;
        return CHIMERA_LOCK_OK;
    });
}

extern "C" int chimera_lock_poll(chimera_lock *handle) {
    return on_thread(handle, [](chimera_lock &h) {
        if (h.state == chimera_lock::Stopped)
            return CHIMERA_LOCK_STOPPED;
        h.client.poll_external(h.events);
        if (!h.events.empty()) {
            // This bridge allows only one outstanding request per writer.
            // A mismatched event cannot authorize access to the leaf.
            const auto &event = h.events.front();
            if (h.events.size() != 1 || event.request != h.request || event.lock != h.lock_id)
                throw std::runtime_error("unexpected lock event");
            if (event.kind == lock::LockEvent::Kind::Acquired &&
                h.state == chimera_lock::Acquiring) {
                h.state = chimera_lock::Owned;
                return CHIMERA_LOCK_ACQUIRED;
            }
            if (event.kind == lock::LockEvent::Kind::Released &&
                h.state == chimera_lock::Releasing) {
                h.state = chimera_lock::Idle;
                return CHIMERA_LOCK_RELEASED;
            }
            throw std::runtime_error("lock event out of order");
        }
        if (h.state == chimera_lock::Stopping && h.client.external_stopped()) {
            h.state = chimera_lock::Stopped;
            return CHIMERA_LOCK_STOPPED;
        }
        return CHIMERA_LOCK_NO_EVENT;
    });
}

extern "C" int chimera_lock_stop(chimera_lock *handle) {
    return on_thread(handle, [](chimera_lock &h) {
        if (h.state != chimera_lock::Idle)
            throw std::logic_error("stop with outstanding ownership");
        h.client.stop_external();
        h.state = chimera_lock::Stopping;
        return CHIMERA_LOCK_OK;
    });
}

extern "C" void chimera_lock_close(chimera_lock *handle) {
    if (!handle)
        return;
    if (handle->thread != std::this_thread::get_id()) {
        record_error("close outside protocol thread");
        return;
    }
    delete handle;
}

extern "C" const char *chimera_lock_error() { return error; }
