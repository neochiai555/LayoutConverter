// Minimal byte streams with fixed-size buffers (bounded memory regardless of input size).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

namespace cnab {

class InStream {
public:
    virtual ~InStream() = default;
    // Reads up to n bytes; returns 0 only at end of stream. Throws on I/O errors.
    virtual size_t read(char* buf, size_t n) = 0;
};

class OutStream {
public:
    virtual ~OutStream() = default;
    virtual void write(const char* data, size_t n) = 0;
    virtual void flush() {}
    void write(std::string_view s) { write(s.data(), s.size()); }
};

class FileIn : public InStream {
public:
    explicit FileIn(const std::string& path);  // "-" = stdin
    ~FileIn() override;
    size_t read(char* buf, size_t n) override;
    const std::string& path() const { return path_; }

private:
    std::FILE* f_ = nullptr;
    bool owned_ = true;
    std::string path_;
};

class FileOut : public OutStream {
public:
    explicit FileOut(const std::string& path);  // "-" = stdout
    ~FileOut() override;
    void write(const char* data, size_t n) override;
    using OutStream::write;
    void flush() override;
    void close();

private:
    std::FILE* f_ = nullptr;
    bool owned_ = true;
    std::string path_;
};

class StringIn : public InStream {
public:
    explicit StringIn(std::string s) : s_(std::move(s)) {}
    size_t read(char* buf, size_t n) override;

private:
    std::string s_;
    size_t pos_ = 0;
};

class StringOut : public OutStream {
public:
    void write(const char* data, size_t n) override { s_.append(data, n); }
    using OutStream::write;
    std::string& str() { return s_; }

private:
    std::string s_;
};

// Counts bytes written and forwards to another stream (or discards).
class CountingOut : public OutStream {
public:
    explicit CountingOut(OutStream* next = nullptr) : next_(next) {}
    using OutStream::write;
    void write(const char* d, size_t n) override {
        count_ += n;
        if (next_) next_->write(d, n);
    }
    void flush() override {
        if (next_) next_->flush();
    }
    uint64_t count() const { return count_; }

private:
    OutStream* next_;
    uint64_t count_ = 0;
};

// Buffered reader with byte-level access and line/column tracking helpers.
class BufferedIn {
public:
    explicit BufferedIn(InStream& in, size_t bufsize = 1 << 20);

    // -1 at EOF
    int peek() {
        if (pos_ < end_) return static_cast<unsigned char>(buf_[pos_]);
        return fill() ? static_cast<unsigned char>(buf_[pos_]) : -1;
    }
    int get() {
        if (pos_ < end_) {
            ++consumed_;
            return static_cast<unsigned char>(buf_[pos_++]);
        }
        if (!fill()) return -1;
        ++consumed_;
        return static_cast<unsigned char>(buf_[pos_++]);
    }
    // Reads bytes up to (not including) '\n'. The '\n' is consumed.
    // Returns: 1 if a newline was found, 0 if EOF was reached (out may be non-empty),
    // -1 if more than max bytes were read without a newline (out holds max bytes).
    int read_line(std::string& out, size_t max);
    // Reads exactly n bytes unless EOF; returns bytes read.
    size_t read_exact(std::string& out, size_t n);
    uint64_t consumed() const { return consumed_; }

private:
    bool fill();
    InStream& in_;
    std::unique_ptr<char[]> buf_;
    size_t cap_;
    size_t pos_ = 0, end_ = 0;
    uint64_t consumed_ = 0;
};

// Buffered writer.
class BufferedOut : public OutStream {
public:
    explicit BufferedOut(OutStream& out, size_t bufsize = 1 << 20);
    ~BufferedOut() override;
    void write(const char* data, size_t n) override {
        if (n <= cap_ - len_) {
            std::memcpy(buf_.get() + len_, data, n);
            len_ += n;
        } else {
            write_slow(data, n);
        }
    }
    using OutStream::write;
    void put(char c) {
        if (len_ == cap_) drain();
        buf_[len_++] = c;
    }
    void flush() override;
    uint64_t written() const { return written_ + len_; }

private:
    void write_slow(const char* data, size_t n);
    void drain();
    OutStream& out_;
    std::unique_ptr<char[]> buf_;
    size_t cap_;
    size_t len_ = 0;
    uint64_t written_ = 0;
};

// Output to path via "<path>.tmp" then rename on commit(); removed if not committed.
class AtomicFileOut : public OutStream {
public:
    explicit AtomicFileOut(const std::string& path);
    ~AtomicFileOut() override;
    void write(const char* data, size_t n) override { f_->write(data, n); }
    using OutStream::write;
    void flush() override { f_->flush(); }
    void commit();

private:
    std::string path_, tmp_;
    std::unique_ptr<FileOut> f_;
    bool committed_ = false;
    bool is_stdout_ = false;
};

void set_binary_stdio();

}  // namespace cnab
