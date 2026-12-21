#pragma once

#include <cstdint>

namespace sdk {

struct Vector3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

class Entity {
public:
    explicit Entity(std::uintptr_t address = 0) : address_(address) {}

    std::uintptr_t address() const { return address_; }
    bool valid() const { return address_ != 0; }

private:
    std::uintptr_t address_ = 0;
};

} // namespace sdk
