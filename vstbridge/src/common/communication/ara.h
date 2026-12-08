// vstbridge: a Wine VST/CLAP plugin bridge
// Copyright (C) 2026 rations
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <functional>
#include <optional>
#include <vector>

#include <function2/function2.hpp>
#include <ghc/filesystem.hpp>

#include "../logging/ara.h"
#include "../serialization/ara.h"
#include "common.h"

// The ARA channel. A plugin bridge sets one up the first time the DAW uses
// ARA, next to the VST3 sockets, so plugins that don't support ARA never open
// it.
//
// ARA's rules say which thread may make which call, and the bridge keeps to
// them exactly with nested calls. Many callbacks may only be made from inside
// a call from the DAW: reading and writing archives, the DAW's content readers,
// creating and destroying audio readers, and model update notifications. The
// DAW runs those on the thread that made the outer call, and it's blocked in
// that call. So while one side waits for the reply to a request, any request
// the other side sends back over that same connection is handled right there
// on the waiting thread, and a request that thread then sends goes back over
// the same connection too. On Windows these would be plain nested function
// calls on one thread, and they behave the same here.
//
// Calls made outside of a nested call go over the side's own request socket:
// host -> plugin over `ara_host_plugin.sock`, and plugin -> host over
// `ara_plugin_host.sock`. Both use ad hoc connections when the main connection
// is busy, so the plugin's worker threads can read audio while the DAW's model
// thread is in a call.

/**
 * One message on an ARA connection: a request, or the reply to the request
 * this side is waiting for. `Request` is the sender's request type.
 */
template <typename Request, typename Response>
struct AraFrame {
    std::variant<Request, Response> payload;

    template <typename S>
    void serialize(S& s) {
        s.ext(payload, bitsery::ext::InPlaceVariant{});
    }
};

/**
 * A connection the current thread is serving a request from. Requests this
 * thread sends for `endpoint` go over `socket` while it's on the stack.
 */
struct AraNest {
    const void* endpoint;
    ipc::socket* socket;
};

/**
 * The connections the current thread is serving, innermost last.
 */
inline thread_local std::vector<AraNest> ara_nest_stack;

/**
 * Keeps a connection on `ara_nest_stack` for as long as it exists.
 */
class AraNestScope {
   public:
    AraNestScope(const void* endpoint, ipc::socket& socket) {
        ara_nest_stack.push_back({endpoint, &socket});
    }
    ~AraNestScope() noexcept { ara_nest_stack.pop_back(); }

    AraNestScope(const AraNestScope&) = delete;
    AraNestScope& operator=(const AraNestScope&) = delete;
};

/**
 * An `AdHocSocketHandler` that gives the ARA endpoint access to its
 * connections.
 */
template <typename Thread>
class AraSocket : public AdHocSocketHandler<Thread> {
   public:
    AraSocket(asio::io_context& io_context,
              ipc::endpoint endpoint,
              bool listen)
        : AdHocSocketHandler<Thread>(io_context, endpoint, listen) {}

    using AdHocSocketHandler<Thread>::receive_multi;
    using AdHocSocketHandler<Thread>::send;
};

/**
 * One side of the ARA channel. The native side sends `AraControlRequest`s and
 * receives `AraCallbackRequest`s, and the Wine side the other way around.
 *
 * The sockets live in the plugin bridge's socket directory. They're removed
 * with it, so this doesn't remove anything itself.
 *
 * @tparam Thread `std::jthread` on the native side and `Win32Thread` on the
 *   Wine side.
 * @tparam Outgoing The request variant this side sends.
 * @tparam Incoming The request variant this side receives.
 */
template <typename Thread, typename Outgoing, typename Incoming>
class AraEndpoint {
   public:
    /**
     * Set up the sockets. They're not connected until `connect()` is called.
     *
     * @param listen `true` on the native side, which creates the sockets
     *   before asking the Wine side to connect to them.
     * @param logger The logger for the messages. Only the native side logs
     *   them.
     */
    AraEndpoint(asio::io_context& io_context,
                const ghc::filesystem::path& base_dir,
                bool listen,
                std::optional<std::reference_wrapper<AraLogger>> logger)
        : host_plugin_(io_context,
                       (base_dir / "ara_host_plugin.sock").string(),
                       listen),
          plugin_host_(io_context,
                       (base_dir / "ara_plugin_host.sock").string(),
                       listen),
          logger_(logger) {}

    ~AraEndpoint() noexcept { close(); }

    AraEndpoint(const AraEndpoint&) = delete;
    AraEndpoint& operator=(const AraEndpoint&) = delete;

    /**
     * Set the function that answers the other side's requests, and the
     * function that decides which thread answers a request that isn't nested
     * in a call from this side. Has to be called before `connect()`.
     *
     * @param handler Called as `handler(T&)` for every `T` in `Incoming`,
     *   returning a `T::Response`. It's called from several threads at once.
     * @param executor Called as `executor(const T&, fn)` for a request that
     *   isn't nested. It has to call `fn()` on the thread that should answer
     *   the request and return its result. Nested requests are always answered
     *   on the thread that's waiting for the reply.
     */
    template <typename Handler, typename Executor>
    void set_handler(Handler handler, Executor executor) {
        serve_ = [this, handler = std::move(handler),
                  executor = std::move(executor)](
                     ipc::socket& socket, Incoming& request, bool nested) {
            std::visit(
                [&]<typename T>(T& object) {
                    using Response = typename T::Response;

                    const bool log_response =
                        logger_ && logger_->get().log_request(
                                       !is_host_plugin, object, nested);

                    auto answer = [&]() -> Response {
                        AraNestScope scope(this, socket);
                        return handler(object);
                    };
                    Response response =
                        nested ? answer() : executor(std::as_const(object),
                                                     answer);

                    if (log_response) {
                        logger_->get().log_response(is_host_plugin, response);
                    }

                    write_object(
                        socket,
                        AraFrame<Outgoing, Response>{
                            std::variant<Outgoing, Response>(
                                std::in_place_index<1>, std::move(response))});
                },
                request);
        };
    }

    /**
     * Connect the sockets. On the native side this accepts the Wine side's
     * connections, so the Wine side has to have called this first.
     */
    void connect() {
        host_plugin_.connect();
        plugin_host_.connect();
    }

    /**
     * Close the sockets. `receive()` returns after this.
     */
    void close() {
        host_plugin_.close();
        plugin_host_.close();
    }

    /**
     * Answer the other side's requests until the sockets are closed. This
     * blocks, so it should run on its own thread.
     */
    void receive() {
        auto& socket = is_host_plugin ? plugin_host_ : host_plugin_;
        socket.receive_multi(
            logger_ ? std::optional(std::ref(logger_->get().logger_))
                    : std::nullopt,
            [&](ipc::socket& connection) {
                AraFrame<Incoming, Ack> frame;
                read_object(connection, frame);
                if (Incoming* request = std::get_if<0>(&frame.payload)) {
                    serve_(connection, *request, false);
                } else if (logger_) {
                    logger_->get().log(
                        "ARA: ignoring a reply that nothing waits for");
                }
            });
    }

    /**
     * Send a request and wait for the reply. If the current thread is
     * answering a request from the other side, this goes back over that
     * request's connection. Requests the other side sends back while this
     * waits are answered on this thread.
     */
    template <typename T>
    typename T::Response send(const T& request) {
        for (auto it = ara_nest_stack.rbegin(); it != ara_nest_stack.rend();
             it++) {
            if (it->endpoint == this) {
                return exchange(*it->socket, request, true);
            }
        }

        auto& socket = is_host_plugin ? host_plugin_ : plugin_host_;
        return socket.send([&](ipc::socket& connection) {
            return exchange(connection, request, false);
        });
    }

   private:
    /**
     * Whether this is the native side, which sends host -> plugin requests.
     */
    static constexpr bool is_host_plugin =
        std::is_same_v<Outgoing, AraControlRequest>;

    template <typename T>
    typename T::Response exchange(ipc::socket& connection,
                                  const T& request,
                                  bool nested) {
        using Response = typename T::Response;

        const bool log_response =
            logger_ &&
            logger_->get().log_request(is_host_plugin, request, nested);

        write_object(connection, AraFrame<Outgoing, Ack>{
                                     std::variant<Outgoing, Ack>(
                                         std::in_place_index<0>, request)});

        AraFrame<Incoming, Response> frame;
        while (true) {
            read_object(connection, frame);
            if (Incoming* nested_request = std::get_if<0>(&frame.payload)) {
                serve_(connection, *nested_request, true);
            } else {
                break;
            }
        }

        Response& response = std::get<1>(frame.payload);
        if (log_response) {
            logger_->get().log_response(!is_host_plugin, response);
        }

        return std::move(response);
    }

    AraSocket<Thread> host_plugin_;
    AraSocket<Thread> plugin_host_;

    std::optional<std::reference_wrapper<AraLogger>> logger_;

    /**
     * Answers a request from the other side and writes the reply to the
     * connection. The last argument says whether the request is nested in a
     * request from this side.
     */
    fu2::unique_function<void(ipc::socket&, Incoming&, bool) const> serve_;
};
