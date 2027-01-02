#include "lab/desktop/remote.hpp"
#include "server/observer.hpp"
#include <stdexcept>
#include <utility>

namespace sim::lab {
RemoteView::RemoteView(int port) {
    socket_.setUrl("ws://127.0.0.1:"+std::to_string(port)+"/ws/control");
    socket_.disableAutomaticReconnection();
    socket_.disablePerMessageDeflate();
    socket_.setHandshakeTimeout(5);
    socket_.setOnMessageCallback([this](const ix::WebSocketMessagePtr& event) {
        std::lock_guard<std::mutex> lock(mutex_);
        switch (event->type) {
        case ix::WebSocketMessageType::Open: opened_ = true; break;
        case ix::WebSocketMessageType::Close:
        case ix::WebSocketMessageType::Error: failed_ = true; break;
        case ix::WebSocketMessageType::Message:
            if (!reply_.empty() || event->binary || event->str.empty() || event->str.size() > 1024*1024) {
                failed_ = true;
            } else {
                received_ = monotonic_us();
                reply_ = event->str;
            }
            break;
        default: break;
        }
    });
    sent_ = monotonic_us();
    socket_.start();
}

RemoteView::~RemoteView() {
    socket_.stop();
}

void RemoteView::poll(Application& app) {
    std::string text;
    uint64_t received;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (failed_) throw std::runtime_error("Observer disconnected. Check the native host and local port.");
        // The feedback layer can hold presentation before registration.
        // Once connected, only an outstanding request can time out.
        if ((!opened_ || waiting_) && reply_.empty() && monotonic_us()-sent_ > 6000000)
            throw std::runtime_error("Observer response timeout");
        if (!opened_) return;
        text.swap(reply_);
        received = received_;
    }
    if (!text.empty()) {
        auto reply = Json::parse(text,[](int depth, Json::parse_event_t, Json&) {
            if (depth > 64) throw std::invalid_argument("Observer message too deep");
            return true;
        });
        if (!waiting_ || reply.at("request_id") != sequence_) throw std::runtime_error("Unexpected observer response");
        waiting_ = false;
        if (!registered_) {
            if (reply.at("type") != "ack" || reply.at("payload") != "registered as observer")
                throw std::runtime_error("Host does not support a read-only lab view");
            registered_ = true;
        } else {
            if (reply.at("type") != "lab_view_result") throw std::runtime_error("Expected a display update");
            auto view = observer_world(reply.at("payload"),app.drive() ? &app.world() : nullptr,app.assets());
            app.watch(std::move(view));
            app.set_remote_rtt(received-sent_);
        }
    }
    auto now = monotonic_us();
    if (waiting_ || now < next_) return;
    Json request = {{"request_id",++sequence_}};
    if (registered_) {
        request["type"] = "lab_view";
        if (app.drive()) {
            request["epoch"] = app.world().epoch;
            request["revision"] = app.world().revision;
        }
        next_ = now+33333;
    } else {
        request.update({{"type","register"},{"role","observer"}});
    }
    waiting_ = true;
    sent_ = now;
    if (!socket_.sendText(request.dump()).success) throw std::runtime_error("Observer request failed");
}
}
