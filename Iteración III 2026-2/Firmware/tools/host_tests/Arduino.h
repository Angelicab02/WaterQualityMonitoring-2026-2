#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <string>
using std::isnan;
#define RTC_DATA_ATTR
struct String : std::string {
    using std::string::string;
    String(const std::string& v): std::string(v) {}
    template <class T> String(T v): std::string(std::to_string(v)) {}
};
struct SerialStub {
    operator bool() const {return true;}
    void begin(int) {}
    void println(const char*) {}
    template<typename... T> void printf(const char*, T...) {}
};
inline SerialStub Serial;
inline uint32_t millis() { static uint32_t m=0; return ++m; }
inline void delay(unsigned int) {}
