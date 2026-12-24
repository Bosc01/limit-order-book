#pragma once
// Streaming reader for a BinaryFILE of ITCH messages: a two-byte big-endian
// payload length, then the payload, repeated.
// https://nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf
#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "itch/messages.hpp"

namespace itch {

// Decompresses as it reads. Uncompressed files pass through unchanged.
class GzSource {
public:
    explicit GzSource(const std::string& path) : f_(gzopen(path.c_str(), "rb")) {
        if (f_ != nullptr) gzbuffer(f_, 1u << 18);
    }
    ~GzSource() { if (f_ != nullptr) gzclose_r(f_); }
    GzSource(const GzSource&)            = delete;
    GzSource& operator=(const GzSource&) = delete;

    // Bytes read, 0 at the end of the file, -1 on an error. A gzip stream
    // that stops early is an error, not an end.
    int read(std::uint8_t* out, unsigned n) {
        if (f_ == nullptr) return -1;
        const int got = gzread(f_, out, n);
        if (got > 0) return got;
        int err = Z_OK;
        gzerror(f_, &err);
        return err == Z_OK || err == Z_STREAM_END ? got : -1;
    }

private:
    gzFile f_;
};

// Source: int read(uint8_t* out, unsigned n), as GzSource::read.
template <class Source>
class Reader {
public:
    enum class Status { Message, End, Error };

    explicit Reader(Source& src) : src_(src), buf_(kBuf) {}

    // Message: `m` is the next message; if unknown_type() is true only its
    // type is set. End: the session ended properly. Error: error() says what
    // is wrong and at which message; every later call returns the same.
    Status next(Msg& m) {
        if (done_) return error_.empty() ? Status::End : Status::Error;
        unknown_ = false;
        if (!fill(2)) {
            if (io_failed_) return fail("read or decompression error");
            if (avail() != 0) return fail("truncated: file ends inside a length prefix");
            // The framing marks the end with an empty message. A file
            // without one is accepted only if its last message was the
            // feed's own "end of messages" event.
            if (!saw_final_event_) return fail("truncated: no end of session");
            done_ = true;
            return Status::End;
        }
        const std::size_t len = std::size_t(buf_[pos_]) << 8 | buf_[pos_ + 1];
        if (len == 0) {
            pos_ += 2;
            if (fill(1)) return fail("data after the end-of-session marker");
            if (io_failed_) return fail("read or decompression error");
            done_ = true;
            return Status::End;
        }
        if (!fill(2 + len))
            return fail(io_failed_ ? "read or decompression error"
                                   : "truncated: file ends inside a message");
        const ParseStatus st = parse(&buf_[pos_ + 2], len, m);
        if (st == ParseStatus::BadLength)
            return fail("length " + std::to_string(len) + " is wrong for type '" +
                        std::string(1, m.type) + "'");
        if (st == ParseStatus::BadField)
            return fail("bad field in a message of type '" + std::string(1, m.type) + "'");
        unknown_         = st == ParseStatus::UnknownType;
        saw_final_event_ = m.type == 'S' && m.code == 'C';
        pos_ += 2 + len;
        ++count_;
        return Status::Message;
    }

    bool               unknown_type() const { return unknown_; }
    std::uint64_t      count() const { return count_; }
    const std::string& error() const { return error_; }

private:
    // The largest frame is 2 + 65535 bytes, so it always fits.
    static constexpr std::size_t kBuf = std::size_t{1} << 18;

    std::size_t avail() const { return end_ - pos_; }

    bool fill(std::size_t need) {
        if (avail() >= need) return true;
        std::memmove(buf_.data(), buf_.data() + pos_, avail());
        end_ -= pos_;
        pos_ = 0;
        while (end_ < need) {
            const int got = src_.read(&buf_[end_], unsigned(kBuf - end_));
            if (got <= 0) {
                io_failed_ = got < 0;
                return false;
            }
            end_ += std::size_t(got);
        }
        return true;
    }

    Status fail(const std::string& what) {
        done_  = true;
        error_ = what + " (after " + std::to_string(count_) + " messages)";
        return Status::Error;
    }

    Source&                   src_;
    std::vector<std::uint8_t> buf_;
    std::size_t               pos_ = 0, end_ = 0;
    std::uint64_t             count_ = 0;
    bool                      done_ = false, unknown_ = false;
    bool                      io_failed_ = false, saw_final_event_ = false;
    std::string               error_;
};

} // namespace itch
