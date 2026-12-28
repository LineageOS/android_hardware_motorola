#pragma once
#include <iostream>
struct FakeLog {
    template <class T>
    FakeLog& operator<<(const T&) {
        return *this;
    }
};
#define LOG(x) FakeLog()
#define CHECK_EQ(a, b) FakeLog()
