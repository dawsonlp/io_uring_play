#pragma once

#include <cerrno>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace io_uring_async {

class Error {
public:
    Error(int code, std::string message) : code_(code), message_(std::move(message)) {}

    static Error custom(int code, std::string message) {
        return Error(code, std::move(message));
    }

    static Error from_io_uring_result(int result, std::string_view operation) {
        int code = -result;
        return Error(code, std::string(operation) + ": " + std::generic_category().message(code));
    }

    static Error from_errno(std::string_view operation) {
        return from_io_uring_result(-errno, operation);
    }

    int code() const noexcept { return code_; }
    const std::string& what() const noexcept { return message_; }

private:
    int code_;
    std::string message_;
};

} // namespace io_uring_async
