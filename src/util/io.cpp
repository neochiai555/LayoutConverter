#include "util/io.hpp"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#include "util/diag.hpp"
#include "util/text.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace cnab {

void set_binary_stdio() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

static std::FILE* open_file(const std::string& path, const char* mode) {
#ifdef _WIN32
    // Use wide API so non-ASCII paths work.
    std::filesystem::path p = fs_path(path);
    std::wstring wmode(mode, mode + std::strlen(mode));
    return _wfopen(p.c_str(), wmode.c_str());
#else
    return std::fopen(path.c_str(), mode);
#endif
}

FileIn::FileIn(const std::string& path) : path_(path) {
    if (path == "-") {
        f_ = stdin;
        owned_ = false;
        return;
    }
    f_ = open_file(path, "rb");
    if (!f_) fail("E_IO", Loc{path, 0, 0}, std::string("cannot open for reading: ") + std::strerror(errno));
}

FileIn::~FileIn() {
    if (f_ && owned_) std::fclose(f_);
}

size_t FileIn::read(char* buf, size_t n) {
    size_t r = std::fread(buf, 1, n, f_);
    if (r == 0 && std::ferror(f_)) fail("E_IO", Loc{path_, 0, 0}, "read error");
    return r;
}

FileOut::FileOut(const std::string& path) : path_(path) {
    if (path == "-") {
        f_ = stdout;
        owned_ = false;
        return;
    }
    f_ = open_file(path, "wb");
    if (!f_) fail("E_IO", Loc{path, 0, 0}, std::string("cannot open for writing: ") + std::strerror(errno));
}

FileOut::~FileOut() {
    try {
        close();
    } catch (...) {
    }
}

void FileOut::write(const char* data, size_t n) {
    if (n && std::fwrite(data, 1, n, f_) != n) fail("E_IO", Loc{path_, 0, 0}, "write error (disk full?)");
}

void FileOut::flush() {
    if (f_ && std::fflush(f_) != 0) fail("E_IO", Loc{path_, 0, 0}, "flush error");
}

void FileOut::close() {
    if (!f_) return;
    if (owned_) {
        int rc = std::fclose(f_);
        f_ = nullptr;
        if (rc != 0) fail("E_IO", Loc{path_, 0, 0}, "close error");
    } else {
        std::fflush(f_);
        f_ = nullptr;
    }
}

size_t StringIn::read(char* buf, size_t n) {
    size_t k = std::min(n, s_.size() - pos_);
    std::memcpy(buf, s_.data() + pos_, k);
    pos_ += k;
    return k;
}

BufferedIn::BufferedIn(InStream& in, size_t bufsize) : in_(in), buf_(new char[bufsize]), cap_(bufsize) {}

bool BufferedIn::fill() {
    pos_ = 0;
    end_ = in_.read(buf_.get(), cap_);
    return end_ > 0;
}

int BufferedIn::read_line(std::string& out, size_t max) {
    out.clear();
    for (;;) {
        if (pos_ >= end_ && !fill()) return 0;
        const char* start = buf_.get() + pos_;
        size_t avail = end_ - pos_;
        const void* nl = std::memchr(start, '\n', avail);
        size_t take = nl ? static_cast<size_t>(static_cast<const char*>(nl) - start) : avail;
        if (out.size() + take > max) {
            size_t k = max - out.size();
            out.append(start, k);
            pos_ += k;
            consumed_ += k;
            return -1;
        }
        out.append(start, take);
        pos_ += take;
        consumed_ += take;
        if (nl) {
            ++pos_;
            ++consumed_;
            return 1;
        }
    }
}

size_t BufferedIn::read_exact(std::string& out, size_t n) {
    out.clear();
    while (out.size() < n) {
        if (pos_ >= end_ && !fill()) break;
        size_t k = std::min(n - out.size(), end_ - pos_);
        out.append(buf_.get() + pos_, k);
        pos_ += k;
        consumed_ += k;
    }
    return out.size();
}

BufferedOut::BufferedOut(OutStream& out, size_t bufsize) : out_(out), buf_(new char[bufsize]), cap_(bufsize) {}

BufferedOut::~BufferedOut() {
    try {
        drain();
    } catch (...) {
    }
}

void BufferedOut::drain() {
    if (len_) {
        out_.write(buf_.get(), len_);
        written_ += len_;
        len_ = 0;
    }
}

void BufferedOut::write_slow(const char* data, size_t n) {
    drain();
    if (n >= cap_) {
        out_.write(data, n);
        written_ += n;
    } else {
        std::memcpy(buf_.get(), data, n);
        len_ = n;
    }
}

void BufferedOut::flush() {
    drain();
    out_.flush();
}

AtomicFileOut::AtomicFileOut(const std::string& path) : path_(path) {
    if (path == "-") {
        is_stdout_ = true;
        f_ = std::make_unique<FileOut>(path);
        return;
    }
    tmp_ = path + ".tmp";
    f_ = std::make_unique<FileOut>(tmp_);
}

AtomicFileOut::~AtomicFileOut() {
    if (!committed_ && !is_stdout_) {
        try {
            f_->close();
        } catch (...) {
        }
        std::error_code ec;
        std::filesystem::remove(fs_path(tmp_), ec);
    }
}

void AtomicFileOut::commit() {
    f_->close();
    committed_ = true;
    if (is_stdout_) return;
    std::error_code ec;
    auto target = fs_path(path_);
    std::filesystem::remove(target, ec);
    std::filesystem::rename(fs_path(tmp_), target, ec);
    if (ec) fail("E_IO", Loc{path_, 0, 0}, "cannot rename temporary output: " + ec.message());
}

}  // namespace cnab
