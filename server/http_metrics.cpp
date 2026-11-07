#include "http_metrics.h"

#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <mutex>
#include <poll.h>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace axiom::server {
namespace {
using Clock = std::chrono::steady_clock;
Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
template<class Function> Status Guard(Function&& function) noexcept {
    try { return function(); }
    catch (const std::system_error& error) {
        try { return Status::FromError(error.code()); } catch (...) { return {Status::Code::kIOError}; }
    } catch (...) { return {Status::Code::kIncomplete}; }
}
struct Socket {
    int fd = -1;
    ~Socket() { if (fd >= 0) ::close(fd); }
};
bool Address(const std::string& listen, sockaddr_storage* output, socklen_t* length) {
    const auto colon = listen.rfind(':');
    if (colon == std::string::npos || !colon || colon + 1 == listen.size()) return false;
    auto host = listen.substr(0, colon);
    unsigned port = 0;
    for (size_t i = colon + 1; i < listen.size(); ++i) {
        if (listen[i] < '0' || listen[i] > '9') return false;
        port = port * 10 + unsigned(listen[i] - '0'); if (port > 65535) return false;
    }
    if (!port) return false;
    if (host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
        auto* address = reinterpret_cast<sockaddr_in6*>(output);
        address->sin6_family = AF_INET6; address->sin6_port = htons(static_cast<uint16_t>(port));
        *length = sizeof(*address); return inet_pton(AF_INET6, host.c_str(), &address->sin6_addr) == 1;
    }
    auto* address = reinterpret_cast<sockaddr_in*>(output);
    address->sin_family = AF_INET; address->sin_port = htons(static_cast<uint16_t>(port));
    *length = sizeof(*address); return inet_pton(AF_INET, host.c_str(), &address->sin_addr) == 1;
}
bool Admin(SSL* connection, const std::vector<std::string>& allowed) {
    std::unique_ptr<X509, decltype(&X509_free)> certificate(SSL_get1_peer_certificate(connection), X509_free);
    if (!certificate || SSL_get_verify_result(connection) != X509_V_OK) return false;
    std::unique_ptr<GENERAL_NAMES, decltype(&GENERAL_NAMES_free)> names(
        static_cast<GENERAL_NAMES*>(X509_get_ext_d2i(certificate.get(), NID_subject_alt_name, nullptr, nullptr)), GENERAL_NAMES_free);
    if (!names || sk_GENERAL_NAME_num(names.get()) != 1) return false;
    const auto* name = sk_GENERAL_NAME_value(names.get(), 0);
    std::string identity;
    if (name->type == GEN_DNS || name->type == GEN_URI) {
        const auto* text = name->type == GEN_DNS ? name->d.dNSName : name->d.uniformResourceIdentifier;
        const int length = ASN1_STRING_length(text);
        if (length <= 0) return false;
        identity.assign(reinterpret_cast<const char*>(ASN1_STRING_get0_data(text)), static_cast<size_t>(length));
        if (identity.find('\0') != std::string::npos) return false;
    } else if (name->type == GEN_IPADD) {
        const auto* bytes = ASN1_STRING_get0_data(name->d.iPAddress);
        const auto length = ASN1_STRING_length(name->d.iPAddress);
        char text[INET6_ADDRSTRLEN];
        if ((length != 4 && length != 16) || !inet_ntop(length == 4 ? AF_INET : AF_INET6, bytes, text, sizeof(text))) return false;
        identity = text;
    } else return false;
    return std::find(allowed.begin(), allowed.end(), identity) != allowed.end();
}
int Request(const std::string& text) {
    // One bodyless request per connection. Reject framing ambiguity, duplicate
    // Host and unexpected bodies; this endpoint is never an HTTP proxy.
    const auto line = text.find("\r\n");
    if (line == std::string::npos) return 400;
    const auto first = text.substr(0, line);
    if (first != "GET /metrics HTTP/1.1" && first != "GET /metrics HTTP/1.0") return 404;
    bool host = false, length = false;
    for (size_t at = line + 2; at < text.size();) {
        const auto end = text.find("\r\n", at);
        if (end == std::string::npos) return 400;
        if (end == at) return end + 2 == text.size() && (host || first.back() == '0') ? 200 : 400;
        const auto colon = text.find(':', at);
        if (colon == std::string::npos || colon >= end || colon == at) return 400;
        std::string name = text.substr(at, colon - at);
        for (char& c : name) {
            const auto byte = static_cast<unsigned char>(c);
            if (!((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') || c == '-')) return 400;
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        }
        auto value = text.substr(colon + 1, end - colon - 1);
        for (const unsigned char c : value) if ((c < 32 && c != '\t') || c == 127) return 400;
        const auto begin = value.find_first_not_of(" \t"), last = value.find_last_not_of(" \t");
        value = begin == std::string::npos ? "" : value.substr(begin, last - begin + 1);
        if (name == "host") { if (host || value.empty()) return 400; host = true; }
        if (name == "content-length") { if (length || value != "0") return 400; length = true; }
        if (name == "transfer-encoding" || name == "expect") return 400;
        at = end + 2;
    }
    return 400;
}
} // namespace

struct HttpMetrics::Impl {
    HttpMetricsConfig config;
    Producer produce;
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> tls{nullptr, SSL_CTX_free};
    Socket listener;
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    std::condition_variable changed;
    std::set<int> clients;
    struct Pending { int fd; Clock::time_point deadline; };
    std::deque<Pending> queued;
    std::thread acceptor;
    std::vector<std::thread> workers;

    bool Poll(int fd, short events, Clock::time_point deadline) const {
        while (!stopping.load(std::memory_order_acquire)) {
            const auto now = Clock::now(); if (now >= deadline) return false;
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            pollfd descriptor{fd, events, 0};
            const int result = ::poll(&descriptor, 1, static_cast<int>(std::max<int64_t>(1, std::min<int64_t>(INT_MAX, left))));
            if (result < 0 && errno == EINTR) continue;
            return result > 0 && (descriptor.revents & events) && !(descriptor.revents & (POLLERR | POLLNVAL));
        }
        return false;
    }
    bool Again(SSL* connection, int result, Clock::time_point deadline) const {
        const int error = SSL_get_error(connection, result);
        if (error == SSL_ERROR_WANT_READ) return Poll(SSL_get_fd(connection), POLLIN, deadline);
        if (error == SSL_ERROR_WANT_WRITE) return Poll(SSL_get_fd(connection), POLLOUT, deadline);
        return false;
    }
    bool Write(SSL* connection, std::string_view text, Clock::time_point deadline) const {
        while (!text.empty() && !stopping.load(std::memory_order_acquire) && Clock::now() < deadline) {
            const int n = SSL_write(connection, text.data(), static_cast<int>(std::min<size_t>(INT_MAX, text.size())));
            if (n > 0) text.remove_prefix(static_cast<size_t>(n));
            else if (!Again(connection, n, deadline)) return false;
        }
        return text.empty();
    }
    void Serve(int fd, Clock::time_point deadline) {
        if (Clock::now() >= deadline) return;
        std::unique_ptr<SSL, decltype(&SSL_free)> connection(SSL_new(tls.get()), SSL_free);
        if (!connection || SSL_set_fd(connection.get(), fd) != 1) return;
        for (;;) {
            if (stopping.load(std::memory_order_acquire) || Clock::now() >= deadline) return;
            const int result = SSL_accept(connection.get());
            if (result == 1) break;
            if (!Again(connection.get(), result, deadline)) return;
        }
        const bool authorized = Admin(connection.get(), config.admin_identities);
        int code;
        {
            std::string request;
            std::vector<char> input(config.max_header_bytes);
            code = 431;
            while (request.size() < config.max_header_bytes) {
                if (stopping.load(std::memory_order_acquire) || Clock::now() >= deadline) return;
                const int n = SSL_read(connection.get(), input.data(), static_cast<int>(config.max_header_bytes - request.size()));
                if (n > 0) {
                    request.append(input.data(), static_cast<size_t>(n));
                    if (request.find("\r\n\r\n") != std::string::npos) { code = Request(request); break; }
                } else if (!Again(connection.get(), n, deadline)) return;
            }
        }
        if (!authorized) code = 403;
        std::string body;
        if (code == 200) {
            if (stopping.load(std::memory_order_acquire) || Clock::now() >= deadline) return;
            const auto status = produce(&body);
            if (!status.ok()) { body.clear(); code = 503; }
            else if (body.size() > config.max_response_bytes) { body.clear(); code = 503; }
        }
        const char* reason = code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" :
                             code == 431 ? "Request Header Fields Too Large" : code == 503 ? "Service Unavailable" : "Bad Request";
        if (code != 200) body = std::string(reason) + '\n';
        if (body.size() > config.max_response_bytes) body.resize(config.max_response_bytes);
        const auto response = std::string("HTTP/1.1 ") + std::to_string(code) + ' ' + reason +
            "\r\nConnection: close\r\nContent-Type: text/plain; version=0.0.4; charset=utf-8\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\nCache-Control: no-store\r\n\r\n";
        if (Write(connection.get(), response, deadline)) Write(connection.get(), body, deadline);
        // One nonblocking close_notify attempt; never wait beyond the request.
        SSL_shutdown(connection.get());
    }
    void Worker() noexcept {
        sigset_t blocked; sigemptyset(&blocked); sigaddset(&blocked, SIGPIPE);
        if (pthread_sigmask(SIG_BLOCK, &blocked, nullptr) != 0) return;
        for (;;) {
            Pending pending;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [&] { return stopping.load(std::memory_order_acquire) || !queued.empty(); });
                if (queued.empty()) return;
                pending = queued.front(); queued.pop_front();
            }
            if (!stopping.load(std::memory_order_acquire)) try { Serve(pending.fd, pending.deadline); } catch (...) {}
            {
                std::lock_guard<std::mutex> lock(mutex);
                clients.erase(pending.fd); ::close(pending.fd);
            }
        }
    }
    void Accept() noexcept {
        while (!stopping.load(std::memory_order_acquire)) {
            pollfd descriptor{listener.fd, POLLIN, 0};
            const int ready = ::poll(&descriptor, 1, -1);
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0 || stopping.load(std::memory_order_acquire)) break;
            const int fd = ::accept4(listener.fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd < 0) { if (errno == EAGAIN || errno == EINTR) continue; break; }
            try {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping.load(std::memory_order_acquire) || clients.size() >= config.max_connections) { ::close(fd); continue; }
                clients.insert(fd);
                try { queued.push_back({fd, Clock::now() + std::chrono::milliseconds(config.request_duration_ms)}); }
                catch (...) { clients.erase(fd); throw; }
                changed.notify_one();
            } catch (...) { ::close(fd); }
        }
    }
    void Stop() noexcept {
        stopping.store(true, std::memory_order_release);
        if (listener.fd >= 0) ::shutdown(listener.fd, SHUT_RDWR);
        { std::lock_guard<std::mutex> lock(mutex); for (const int fd : clients) ::shutdown(fd, SHUT_RDWR); }
        changed.notify_all();
    }
    void Wait() noexcept {
        if (acceptor.joinable()) acceptor.join();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
    }
    ~Impl() { Stop(); Wait(); }
};

HttpMetrics::HttpMetrics(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
HttpMetrics::~HttpMetrics() = default;
void HttpMetrics::Stop() noexcept { impl_->Stop(); }
void HttpMetrics::Wait() noexcept { impl_->Wait(); }
Status HttpMetrics::ValidateConfig(const HttpMetricsConfig& config) {
    return Guard([&]() -> Status {
        if (!config.worker_threads || !config.max_connections || config.worker_threads > config.max_connections ||
            config.max_connections > INT_MAX || !config.max_header_bytes || config.max_header_bytes > INT_MAX ||
            !config.max_response_bytes || config.request_duration_ms <= 0 || config.request_duration_ms > INT_MAX)
            return Status::InvalidArgument("HTTPS exporter requires explicit positive resource limits");
        sockaddr_storage address{}; socklen_t length = 0;
        if (!Address(config.listen, &address, &length))
            return Status::InvalidArgument("HTTPS metrics listen requires a numeric IP address and port");
        return {};
    });
}
Status HttpMetrics::Open(HttpMetricsConfig config, Producer produce, std::unique_ptr<HttpMetrics>* output) {
    if (!output) return Status::InvalidArgument("null HTTPS exporter output");
    output->reset();
    return Guard([&]() -> Status {
        if (!produce) return Status::InvalidArgument("HTTPS exporter requires a metrics producer");
        auto valid = ValidateConfig(config); if (!valid.ok()) return valid;
        sockaddr_storage address{}; socklen_t length = 0;
        if (!Address(config.listen, &address, &length)) return Status::InvalidArgument("HTTPS metrics listen requires a numeric IP address and port");
        auto impl = std::make_unique<Impl>(); impl->config = std::move(config); impl->produce = std::move(produce);
        impl->tls.reset(SSL_CTX_new(TLS_server_method()));
        if (!impl->tls || SSL_CTX_set_min_proto_version(impl->tls.get(), TLS1_2_VERSION) != 1 ||
            SSL_CTX_use_certificate_chain_file(impl->tls.get(), impl->config.certificate.c_str()) != 1 ||
            SSL_CTX_use_PrivateKey_file(impl->tls.get(), impl->config.private_key.c_str(), SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(impl->tls.get()) != 1 ||
            SSL_CTX_load_verify_locations(impl->tls.get(), impl->config.client_ca.c_str(), nullptr) != 1)
            return Status::InvalidArgument("HTTPS metrics credentials could not be loaded");
        SSL_CTX_set_verify(impl->tls.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
        SSL_CTX_set_session_cache_mode(impl->tls.get(), SSL_SESS_CACHE_OFF);
        SSL_CTX_set_options(impl->tls.get(), SSL_OP_NO_TICKET);
        impl->listener.fd = ::socket(address.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (impl->listener.fd < 0) return Io();
        const int yes = 1;
        if (::setsockopt(impl->listener.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) != 0 ||
            ::bind(impl->listener.fd, reinterpret_cast<sockaddr*>(&address), length) != 0 ||
            ::listen(impl->listener.fd, static_cast<int>(impl->config.max_connections)) != 0) return Io();
        impl->workers.reserve(impl->config.worker_threads);
        for (size_t i = 0; i < impl->config.worker_threads; ++i) impl->workers.emplace_back([state = impl.get()] { state->Worker(); });
        impl->acceptor = std::thread([state = impl.get()] { state->Accept(); });
        output->reset(new HttpMetrics(std::move(impl))); return {};
    });
}
} // namespace axiom::server
