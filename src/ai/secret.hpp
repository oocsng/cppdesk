#pragma once

#include <cstddef>
#include <string_view>
#include <utility>

namespace cppdesk::ai {

// A key or a login. It lives in memory pages of its own, kept out of the swap file and of crash reports where the system
// allows it, and is wiped when it goes. It cannot be copied, printed or turned into a string: view() is the only way in.
class Secret {
public:
    Secret() = default;
    explicit Secret(std::string_view text);   // a copy: the caller wipes its own
    ~Secret() { wipe(); }
    Secret(Secret&& o) noexcept : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)) {}
    Secret& operator=(Secret&& o) noexcept {
        if (this != &o) {
            wipe();
            data_ = std::exchange(o.data_, nullptr);
            size_ = std::exchange(o.size_, 0);
        }
        return *this;
    }

    std::string_view view() const { return { data_, size_ }; }
    bool empty() const { return size_ == 0; }
    void wipe() noexcept;

private:
    char* data_ = nullptr;
    size_t size_ = 0;
};

} // namespace cppdesk::ai
