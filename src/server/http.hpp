// Minimal HTTP/1.1 server (one thread per connection, Connection: close).
// Request bodies are streamed (Content-Length required); responses come from a string or a file.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "util/io.hpp"

namespace cnab::http {

struct Request {
    std::string method;
    std::string target;  // raw request target
    std::string path;    // decoded path without query
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;  // lower-case names
    InStream* body = nullptr;                    // exactly content_length bytes
    uint64_t content_length = 0;
    std::string query_or(const std::string& k, const std::string& def = "") const {
        auto it = query.find(k);
        return it == query.end() ? def : it->second;
    }
    std::string read_body(size_t max_bytes) const;
};

struct Response {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    std::string file_path;     // if set, the body is streamed from this file
    bool delete_file = false;  // remove file_path after sending
    std::vector<std::pair<std::string, std::string>> headers;
    void json(int st, std::string b) {
        status = st;
        content_type = "application/json";
        body = std::move(b);
    }
};

using Handler = std::function<void(Request&, Response&)>;

class Server {
public:
    Server(std::string host, int port, Handler handler);
    // Blocks serving requests. Returns false if the socket could not be bound.
    bool run(std::string& error);
    int port() const { return port_; }

private:
    void serve(intptr_t sock);
    std::string host_;
    int port_;
    Handler handler_;
};

std::string url_decode(const std::string& s);
const char* status_text(int st);

}  // namespace cnab::http
