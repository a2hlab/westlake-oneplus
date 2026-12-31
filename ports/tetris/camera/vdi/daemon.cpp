// See daemon.h.
#include "daemon.h"

#include <cerrno>
#include <ctime>
#include <unistd.h>

#include "log.h"

namespace Tetris {

Daemon &Daemon::Get()
{
    static Daemon *daemon = new Daemon;     // never destroyed: the host process ends with it
    return *daemon;
}

static int64_t NowMs()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

int Daemon::ConnectLocked(int connectMs)
{
    if (client_ != nullptr) {
        camd_disconnect(client_);       // joins its thread: no callback of the old connection after this
        client_ = nullptr;
    }
    if (connectMs <= 0) {
        return -ENOTCONN;               // the caller's business was with the connection that is gone
    }
    static const camd_events events = {
        .buffer = BufferEvent,
        .frame = FrameEvent,
        .result = ResultEvent,
        .shutter = ShutterEvent,
        .error = ErrorEvent,
        .gone = GoneEvent,
    };
    const int64_t until = NowMs() + connectMs;
    for (;;) {
        camd_client *c = camd_connect(nullptr, &events, this);
        if (c != nullptr) {
            camd_hello hello = {.version = CAMD_VERSION};
            camd_hello_reply reply = {};
            // A daemon that has just started listens before its camera library is ready, and
            // answers the greeting when it is: four or five seconds.  connectMs is all the
            // time the caller has.
            const int64_t left = until - NowMs();
            int rc = camd_call(c, CAMD_HELLO, &hello, sizeof(hello), &reply, sizeof(reply),
                               static_cast<int>(left > 500 ? left : 500));
            if (rc == 0 && reply.version == CAMD_VERSION) {
                client_ = c;
                cameras_ = static_cast<int>(reply.cameras);
                epoch_++;
                TETRIS_LOGI("connected to the camera daemon: %{public}d camera(s)", cameras_);
                return 0;
            }
            TETRIS_LOGE("the camera daemon answers the greeting with %{public}d, version %{public}u", rc, reply.version);
            camd_disconnect(c);
            if (rc == 0) {
                return -EPROTO;         // another version: waiting does not help
            }
        }
        if (NowMs() >= until) {
            TETRIS_LOGE("no camera daemon within %{public}d ms", connectMs);
            return -ECONNREFUSED;
        }
        usleep(100 * 1000);
    }
}

int Daemon::Call(uint32_t type, const void *request, size_t requestSize, void *answer, size_t answerSize, int timeoutMs,
                 int connectMs)
{
    for (int attempt = 0;; attempt++) {
        {
            std::shared_lock<std::shared_mutex> shared(clientLock_);
            if (client_ != nullptr && camd_alive(client_)) {
                int rc = camd_call(client_, type, request, requestSize, answer, answerSize, timeoutMs);
                if (rc != -EPIPE || attempt > 0) {
                    return rc;
                }
            }
        }
        // No connection, or it broke.  A request repeated on a new connection is safe: the
        // daemon refuses what needs a camera that is no longer open.
        std::unique_lock<std::shared_mutex> exclusive(clientLock_);
        if (client_ == nullptr || !camd_alive(client_)) {
            int rc = ConnectLocked(connectMs);
            if (rc != 0) {
                return rc;
            }
        }
    }
}

void Daemon::Post(uint32_t type, const void *message, size_t size)
{
    std::shared_lock<std::shared_mutex> shared(clientLock_, std::try_to_lock);
    if (shared.owns_lock() && client_ != nullptr) {
        camd_post(client_, type, message, size);
    }
}

int Daemon::Cameras(int connectMs)
{
    {
        std::shared_lock<std::shared_mutex> shared(clientLock_);
        if (client_ != nullptr && camd_alive(client_)) {
            return cameras_;
        }
    }
    std::unique_lock<std::shared_mutex> exclusive(clientLock_);
    if (client_ == nullptr || !camd_alive(client_)) {
        int rc = ConnectLocked(connectMs);
        if (rc != 0) {
            return rc;
        }
    }
    return cameras_;
}

uint32_t Daemon::Epoch()
{
    std::shared_lock<std::shared_mutex> shared(clientLock_);
    return epoch_;
}

void Daemon::SetListener(Listener *listener)
{
    std::lock_guard<std::mutex> guard(listenerLock_);
    listener_ = listener;
}

void Daemon::BufferEvent(void *ctx, const camd_buffer *b, int fd)
{
    Daemon *self = static_cast<Daemon *>(ctx);
    std::lock_guard<std::mutex> guard(self->listenerLock_);
    if (self->listener_ != nullptr) {
        self->listener_->OnBuffer(*b, fd);
    } else {
        close(fd);
    }
}

void Daemon::FrameEvent(void *ctx, const camd_frame *f)
{
    Daemon *self = static_cast<Daemon *>(ctx);
    std::lock_guard<std::mutex> guard(self->listenerLock_);
    if (self->listener_ != nullptr) {
        self->listener_->OnFrame(*f);
    } else {
        // nobody wants it: give the buffer back at once.  This runs on the connection's own
        // thread, which the connection outlives.
        camd_release release = {.generation = f->generation, .stream = f->stream, .slot = f->slot};
        self->Post(CAMD_RELEASE, &release, sizeof(release));
    }
}

void Daemon::ResultEvent(void *ctx, const camd_result *r)
{
    Daemon *self = static_cast<Daemon *>(ctx);
    std::lock_guard<std::mutex> guard(self->listenerLock_);
    if (self->listener_ != nullptr) {
        self->listener_->OnResult(*r);
    }
}

void Daemon::ShutterEvent(void *ctx, const camd_shutter *s)
{
    Daemon *self = static_cast<Daemon *>(ctx);
    std::lock_guard<std::mutex> guard(self->listenerLock_);
    if (self->listener_ != nullptr) {
        self->listener_->OnShutter(*s);
    }
}

void Daemon::ErrorEvent(void *ctx, const camd_error *e)
{
    Daemon *self = static_cast<Daemon *>(ctx);
    std::lock_guard<std::mutex> guard(self->listenerLock_);
    if (self->listener_ != nullptr) {
        self->listener_->OnError(*e);
    }
}

void Daemon::GoneEvent(void *ctx)
{
    Daemon *self = static_cast<Daemon *>(ctx);
    TETRIS_LOGE("the connection to the camera daemon is gone");
    std::lock_guard<std::mutex> guard(self->listenerLock_);
    if (self->listener_ != nullptr) {
        self->listener_->OnGone();
    }
}

}  // namespace Tetris
