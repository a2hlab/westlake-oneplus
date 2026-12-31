/*
 * The driver library's connection to the camera daemon (tetris-camd, ../proto/camd_proto.h).
 *
 * There is one connection for the whole camera host process.  It is made when it is first
 * needed and made again after the daemon went away.  What the daemon sends on its own
 * (buffers, frames, results) goes to the one listener -- the open camera.
 */
#ifndef TETRIS_CAMERA_DAEMON_H
#define TETRIS_CAMERA_DAEMON_H

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include "camd_client.h"

namespace Tetris {

class Daemon {
public:
    // Called on the connection's thread, one at a time.  They must return quickly and must
    // not call Call() or SetListener(); Post() is allowed.
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void OnBuffer(const camd_buffer &buffer, int fd) = 0;      // fd is now the listener's
        virtual void OnFrame(const camd_frame &frame) = 0;
        virtual void OnResult(const camd_result &result) = 0;
        virtual void OnShutter(const camd_shutter &shutter) = 0;
        virtual void OnError(const camd_error &error) = 0;
        virtual void OnGone() = 0;         // the connection is lost; whatever was open is closed
    };

    static Daemon &Get();

    // Sends a request and waits for the reply.  Returns the daemon's status (0 or a negative
    // errno value), or -EPIPE / -ETIMEDOUT / -ECONNREFUSED / -ENOTCONN when there is no
    // answer.  Connects first when there is no connection, and has up to connectMs for that,
    // the daemon's greeting included; with connectMs 0 it does not connect -- for requests
    // about a camera that was opened on the connection, and is gone with it.
    int Call(uint32_t type, const void *request, size_t requestSize, void *answer = nullptr, size_t answerSize = 0,
             int timeoutMs = 5000, int connectMs = 3000);

    // Sends a message that has no reply.  Never connects, never waits: while the connection
    // is being replaced the message is dropped, as its subject is gone with the old one.
    void Post(uint32_t type, const void *message, size_t size);

    // The number of cameras, or a negative errno value.
    int Cameras(int connectMs = 3000);

    // After this returns no callback of the previous listener is running or will be made.
    void SetListener(Listener *listener);

    // A number that changes with every new connection: what was open or configured on an
    // older one is gone.
    uint32_t Epoch();

private:
    Daemon() = default;
    int ConnectLocked(int connectMs);      // clientLock_ held exclusively

    static void BufferEvent(void *ctx, const camd_buffer *b, int fd);
    static void FrameEvent(void *ctx, const camd_frame *f);
    static void ResultEvent(void *ctx, const camd_result *r);
    static void ShutterEvent(void *ctx, const camd_shutter *s);
    static void ErrorEvent(void *ctx, const camd_error *e);
    static void GoneEvent(void *ctx);

    // Shared by everybody who uses client_, exclusive for replacing it.
    std::shared_mutex clientLock_;
    camd_client *client_ = nullptr;
    int cameras_ = 0;
    uint32_t epoch_ = 0;

    std::mutex listenerLock_;       // held while a callback runs
    Listener *listener_ = nullptr;
};

}  // namespace Tetris

#endif
