#pragma once

#include "../common.h"
#include "doctest.h"

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <fstream>
#include <random>

namespace promod::test {

// A folder removed at the end of the test.
struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const char* given = std::getenv("PROMOD_TEST_TMP");   // tests/windows.sh: Wine's own is not found
        path = (given ? fs::path(given) : fs::temp_directory_path()) /
               ("promod-test-" + std::to_string(stamp) + "-" + std::to_string(counter++));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path write(const std::string& name, const std::string& text) const {
        const fs::path file = path / name;
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
        return file;
    }
};

inline fs::path fixture(const std::string& name) {
    return fs::path(__FILE__).parent_path() / "fixtures" / name;
}

}  // namespace promod::test
