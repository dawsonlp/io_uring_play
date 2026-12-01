#include "io_uring_async/core/error.hpp"
#include "io_uring_async/core/result.hpp"
#include <cassert>
#include <memory>

using namespace io_uring_async;

int main() {
    Result<std::unique_ptr<int>, Error> value = std::make_unique<int>(42);
    assert(value && *value.value() == 42);
    auto moved = std::move(value).value();
    assert(*moved == 42);

    Result<int, Error> failure = Unexpected(Error::custom(1, "division by zero"));
    assert(!failure && failure.error().code() == 1);
    assert(failure.error().what() == "division by zero");

    Result<void, Error> ok;
    assert(ok);
    ok.value();
    Result<void, Error> bad_fd = Unexpected(Error::from_io_uring_result(-EBADF, "read"));
    assert(!bad_fd && bad_fd.error().code() == EBADF);
}
