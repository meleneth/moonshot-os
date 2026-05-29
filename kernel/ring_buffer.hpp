#pragma once

#include <stddef.h>
#include <stdint.h>

namespace kernel {

template <typename T, size_t Capacity>
class RingBuffer {
public:
    static_assert(Capacity > 1);

    bool push(T value) {
        const size_t next = (head_ + 1) % Capacity;
        if (next == tail_) {
            return false;
        }
        buffer_[head_] = value;
        head_ = next;
        return true;
    }

    bool pop(T* out) {
        if (out == nullptr || empty()) {
            return false;
        }
        *out = buffer_[tail_];
        tail_ = (tail_ + 1) % Capacity;
        return true;
    }

    bool empty() const {
        return head_ == tail_;
    }

    bool full() const {
        return (head_ + 1) % Capacity == tail_;
    }

    size_t size() const {
        if (head_ >= tail_) {
            return head_ - tail_;
        }
        return Capacity - tail_ + head_;
    }

    size_t capacity() const {
        return Capacity - 1;
    }

private:
    size_t head_ = 0;
    size_t tail_ = 0;
    T buffer_[Capacity]{};
};

} // namespace kernel
