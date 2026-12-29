#pragma once
#include "lab/desktop/application.hpp"
#include <ixwebsocket/IXWebSocket.h>
#include <mutex>

namespace sim::lab {
// A local renderer of a remote world's display stream. At most one request
// is in flight. The network callback hands a single reply to the SDL loop.
class RemoteView {
public:
    explicit RemoteView(int port);
    ~RemoteView();
    void poll(Application& app);
private:
    ix::WebSocket socket_;
    std::mutex mutex_;
    bool opened_ = false, failed_ = false;
    std::string reply_;
    uint64_t received_ = 0;
    bool registered_ = false, waiting_ = false;
    uint64_t sent_ = 0, next_ = 0, sequence_ = 0;
};
}
