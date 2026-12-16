#include "server/http.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <thread>

#include "util/diag.hpp"
#include "util/text.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static void close_socket(socket_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static void close_socket(socket_t s) { ::close(s); }
#endif

namespace cnab::http {

const char* status_text(int st) {
    switch (st) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 411: return "Length Required";
        case 413: return "Payload Too Large";
        case 422: return "Unprocessable Entity";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        default: return "Status";
    }
}

std::string url_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                 std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else o += s[i];
    }
    return o;
}

std::string Request::read_body(size_t max_bytes) const {
    if (content_length > max_bytes) fail("E_HTTP", Loc{}, "request body too large");
    std::string s;
    if (!body) return s;
    char buf[65536];
    size_t n;
    while ((n = body->read(buf, sizeof buf)) > 0) s.append(buf, n);
    return s;
}

namespace {

class SocketIn : public InStream {
public:
    SocketIn(socket_t s, std::string pre, uint64_t limit) : s_(s), pre_(std::move(pre)), left_(limit) {}
    size_t read(char* buf, size_t n) override {
        if (left_ == 0) return 0;
        n = static_cast<size_t>(std::min<uint64_t>(n, left_));
        if (pos_ < pre_.size()) {
            size_t k = std::min(n, pre_.size() - pos_);
            std::memcpy(buf, pre_.data() + pos_, k);
            pos_ += k;
            left_ -= k;
            return k;
        }
        int r = recv(s_, buf, static_cast<int>(std::min<size_t>(n, 1 << 20)), 0);
        if (r <= 0) fail("E_HTTP", Loc{}, "connection closed before the request body was complete");
        left_ -= static_cast<uint64_t>(r);
        return static_cast<size_t>(r);
    }

private:
    socket_t s_;
    std::string pre_;
    size_t pos_ = 0;
    uint64_t left_;
};

bool send_all(socket_t s, const char* d, size_t n) {
    while (n) {
        int r = send(s, d, static_cast<int>(std::min<size_t>(n, 1 << 20)), 0);
        if (r <= 0) return false;
        d += r;
        n -= static_cast<size_t>(r);
    }
    return true;
}

void send_response(socket_t s, Response& res) {
    uint64_t len = res.body.size();
    std::FILE* f = nullptr;
    if (!res.file_path.empty()) {
#ifdef _WIN32
        f = _wfopen(fs_path(res.file_path).c_str(), L"rb");
#else
        f = std::fopen(res.file_path.c_str(), "rb");
#endif
        std::error_code ec;
        len = f ? std::filesystem::file_size(fs_path(res.file_path), ec) : 0;
    }
    std::string head = "HTTP/1.1 " + std::to_string(res.status) + " " + status_text(res.status) + "\r\n";
    head += "Content-Type: " + res.content_type + "\r\n";
    head += "Content-Length: " + std::to_string(len) + "\r\n";
    head += "Connection: close\r\n";
    head += "Access-Control-Allow-Origin: *\r\n";
    head += "Access-Control-Allow-Methods: GET, PUT, POST, DELETE, OPTIONS\r\n";
    head += "Access-Control-Allow-Headers: Content-Type\r\n";
    for (const auto& h : res.headers) head += h.first + ": " + h.second + "\r\n";
    head += "\r\n";
    bool ok = send_all(s, head.data(), head.size());
    if (f) {
        std::vector<char> buf(1 << 20);
        size_t n;
        while (ok && (n = std::fread(buf.data(), 1, buf.size(), f)) > 0) ok = send_all(s, buf.data(), n);
        std::fclose(f);
    } else if (ok) {
        send_all(s, res.body.data(), res.body.size());
    }
    if (res.delete_file && !res.file_path.empty()) {
        std::error_code ec;
        std::filesystem::remove(fs_path(res.file_path), ec);
    }
}

}  // namespace

Server::Server(std::string host, int port, Handler handler) : host_(std::move(host)), port_(port), handler_(std::move(handler)) {}

void Server::serve(intptr_t raw) {
    socket_t s = static_cast<socket_t>(raw);
    Response res;
    try {
        std::string buf;
        char tmp[8192];
        size_t hdr_end = std::string::npos;
        while ((hdr_end = buf.find("\r\n\r\n")) == std::string::npos) {
            if (buf.size() > 64 * 1024) throw std::runtime_error("headers too large");
            int r = recv(s, tmp, sizeof tmp, 0);
            if (r <= 0) {
                close_socket(s);
                return;
            }
            buf.append(tmp, static_cast<size_t>(r));
        }
        Request req;
        std::string head = buf.substr(0, hdr_end);
        std::string rest = buf.substr(hdr_end + 4);
        size_t eol = head.find("\r\n");
        std::string line = head.substr(0, eol);
        size_t sp1 = line.find(' '), sp2 = line.rfind(' ');
        if (sp1 == std::string::npos || sp2 == sp1) throw std::runtime_error("bad request line");
        req.method = line.substr(0, sp1);
        req.target = line.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t qm = req.target.find('?');
        req.path = url_decode(req.target.substr(0, qm));
        if (qm != std::string::npos) {
            std::string q = req.target.substr(qm + 1);
            size_t p = 0;
            while (p <= q.size()) {
                size_t amp = q.find('&', p);
                std::string kv = q.substr(p, amp == std::string::npos ? std::string::npos : amp - p);
                size_t eq = kv.find('=');
                if (!kv.empty()) req.query[url_decode(kv.substr(0, eq))] = eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1));
                if (amp == std::string::npos) break;
                p = amp + 1;
            }
        }
        size_t p = eol == std::string::npos ? head.size() : eol + 2;
        while (p < head.size()) {
            size_t e = head.find("\r\n", p);
            if (e == std::string::npos) e = head.size();
            std::string h = head.substr(p, e - p);
            size_t c = h.find(':');
            if (c != std::string::npos) {
                std::string k = h.substr(0, c);
                std::transform(k.begin(), k.end(), k.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                std::string v = h.substr(c + 1);
                while (!v.empty() && v.front() == ' ') v.erase(v.begin());
                req.headers[k] = v;
            }
            p = e + 2;
        }
        if (req.headers.count("transfer-encoding")) {
            res.json(411, "{\"error\":\"chunked request bodies are not supported; send Content-Length\"}");
        } else {
            if (auto it = req.headers.find("content-length"); it != req.headers.end()) req.content_length = std::stoull(it->second);
            SocketIn body(s, rest, req.content_length);
            req.body = &body;
            if (req.method == "OPTIONS") {
                res.status = 204;
                res.body.clear();
            } else {
                handler_(req, res);
            }
        }
    } catch (const FatalError& e) {
        res = Response();
        res.json(400, "{\"error\":\"" + json_escape(e.what()) + "\"}");
    } catch (const std::exception& e) {
        res = Response();
        res.json(400, "{\"error\":\"" + json_escape(e.what()) + "\"}");
    }
    send_response(s, res);
#ifdef _WIN32
    shutdown(s, SD_SEND);
#else
    shutdown(s, SHUT_WR);
#endif
    close_socket(s);
}

bool Server::run(std::string& error) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        error = "WSAStartup failed";
        return false;
    }
#endif
    socket_t ls = socket(AF_INET, SOCK_STREAM, 0);
#ifndef _WIN32
    int yes = 1;  // on Windows SO_REUSEADDR would allow two servers on one port
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<unsigned short>(port_));
    if (inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
        error = "invalid host address " + host_;
        return false;
    }
    if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(ls, 64) != 0) {
        error = "cannot listen on " + host_ + ":" + std::to_string(port_);
        close_socket(ls);
        return false;
    }
    for (;;) {
        socket_t c = accept(ls, nullptr, nullptr);
#ifdef _WIN32
        if (c == INVALID_SOCKET) continue;
#else
        if (c < 0) continue;
#endif
        std::thread([this, c] { serve(static_cast<intptr_t>(c)); }).detach();
    }
}

}  // namespace cnab::http
