#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// Redirect only firmware cache paths into the script's temporary directory.
static std::string mapped(const char* path) {
    constexpr char prefix[] = "/flash/config/";
    if (std::strncmp(path, prefix, sizeof(prefix) - 1) != 0) return path;
    return std::string(std::getenv("RLCD_TEST_STORAGE")) + "/" + (path + sizeof(prefix) - 1);
}
extern "C" FILE* __real_fopen(const char*, const char*);
extern "C" int __real_unlink(const char*);
extern "C" int __real_rename(const char*, const char*);
extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
    return __real_fopen(mapped(path).c_str(), mode);
}
extern "C" int __wrap_unlink(const char* path) { return __real_unlink(mapped(path).c_str()); }
extern "C" int __wrap_rename(const char* from, const char* to) {
    return __real_rename(mapped(from).c_str(), mapped(to).c_str());
}
