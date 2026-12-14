#pragma once

#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace dsm {

enum class ErrorCode {
    // Values are used by wire protocol v1. Append new codes; do not reorder.
    ok,
    invalid_argument,
    already_exists,
    not_found,
    out_of_bounds,
    invalid_alignment,
    resource_exhausted,
    io_error,
    not_supported,
    node_closed,
    peer_unavailable,
    deadline_exceeded,
    transport_error,
    configuration_mismatch,
    would_block,
};

class [[nodiscard]] Status {
public:
    Status() = default;
    Status(ErrorCode code, std::string message)
        : code_(code), message_(std::move(message)) {}

    bool ok() const noexcept { return code_ == ErrorCode::ok; }
    ErrorCode code() const noexcept { return code_; }
    const std::string& message() const noexcept { return message_; }

private:
    ErrorCode code_ = ErrorCode::ok;
    std::string message_;
};

// Expected failures are returned as Status. value() on a failed Result is a
// caller error and throws std::logic_error; callers should check ok() first.
template <typename T>
class [[nodiscard]] Result {
public:
    Result(T value) : data_(std::move(value)) {}
    Result(Status error) : data_(std::move(error)) {
        if (std::get<Status>(data_).ok()) {
            throw std::invalid_argument("Result requires a value or an error");
        }
    }

    bool ok() const noexcept { return std::holds_alternative<T>(data_); }
    const Status& status() const noexcept {
        static const Status success;
        return ok() ? success : std::get<Status>(data_);
    }
    T& value() & { check(); return std::get<T>(data_); }
    const T& value() const & { check(); return std::get<T>(data_); }
    T&& value() && { check(); return std::get<T>(std::move(data_)); }

private:
    void check() const {
        if (!ok()) {
            throw std::logic_error(status().message());
        }
    }
    std::variant<T, Status> data_;
};

}  // namespace dsm
