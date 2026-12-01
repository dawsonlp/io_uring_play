#pragma once

#include <utility>
#include <variant>

namespace io_uring_async {

template<class E>
struct Unexpected {
    E error;
};

template<class T, class E>
class Result {
public:
    Result(T value) : data_(std::in_place_index<0>, std::move(value)) {}
    Result(Unexpected<E> failure) : data_(std::in_place_index<1>, std::move(failure.error)) {}

    bool has_value() const noexcept { return data_.index() == 0; }
    explicit operator bool() const noexcept { return has_value(); }
    T& value() & { return std::get<0>(data_); }
    const T& value() const & { return std::get<0>(data_); }
    T&& value() && { return std::get<0>(std::move(data_)); }
    E& error() { return std::get<1>(data_); }
    const E& error() const { return std::get<1>(data_); }

private:
    std::variant<T, E> data_;
};

template<class E>
class Result<void, E> {
public:
    Result() = default;
    Result(Unexpected<E> failure) : data_(std::in_place_index<1>, std::move(failure.error)) {}

    bool has_value() const noexcept { return data_.index() == 0; }
    explicit operator bool() const noexcept { return has_value(); }
    void value() const { std::get<0>(data_); }
    E& error() { return std::get<1>(data_); }
    const E& error() const { return std::get<1>(data_); }

private:
    std::variant<std::monostate, E> data_;
};

} // namespace io_uring_async
