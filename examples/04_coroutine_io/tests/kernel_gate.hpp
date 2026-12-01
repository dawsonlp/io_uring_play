#pragma once
#include "io_uring_async/core/error.hpp"
#include <iostream>

inline int ring_setup_failure(const io_uring_async::Error& error) {
    if (error.code() == EPERM || error.code() == EACCES || error.code() == ENOSYS) {
        std::cerr << "SKIP: " << error.what() << '\n';
        return 77;
    }
    std::cerr << error.what() << '\n';
    return 1;
}
