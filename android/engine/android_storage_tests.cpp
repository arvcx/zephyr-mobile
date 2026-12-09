#include "Core/Storage.hpp"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using zephyr::core::Storage;

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class TempDir {
public:
    TempDir() {
        std::string pattern = (fs::temp_directory_path() / "zephyr-storage-test-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        char* made = ::mkdtemp(buffer.data());
        if (!made) throw std::runtime_error("cannot create temporary test directory");
        path = made;
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

void testStorage() {
    TempDir temp;
    const fs::path root = temp.path / "root";
    Storage::setDefaultRoot(root.string());
    Storage storage(Storage::defaultRoot());
    check(storage.ensureLayout().isOk(), "could not create storage layout");
    check(fs::is_directory(root / "config"), "missing config directory");

    const std::string initial("a\0b", 3);
    const std::string replacement(4096, 'z');
    check(storage.writeFileAtomic("config/data", initial).isOk(), "first write failed");
    std::string contents;
    check(storage.readFile("config/data", contents).isOk() && contents == initial, "binary read mismatch");
    check(storage.writeFileAtomic(storage.path("config/data"), replacement).isOk(), "replacement failed");
    check(storage.readFile("config/data", contents).isOk() && contents == replacement, "replacement mismatch");
    check(storage.listDirectory("config").size() == 1, "temporary file left after write");

    const std::string alternative(4096, 'x');
    std::atomic<bool> failed{false};
    std::thread writer([&] {
        for (int i = 0; i < 30; ++i)
            if (!storage.writeFileAtomic("config/data", i % 2 ? replacement : alternative).isOk()) failed = true;
    });
    for (int i = 0; i < 100; ++i) {
        std::string observed;
        if (!storage.readFile("config/data", observed).isOk() ||
            (observed != replacement && observed != alternative)) failed = true;
    }
    writer.join();
    check(!failed, "reader observed a partial atomic replacement");

    check(!storage.isInsideRoot("../escape"), "parent traversal accepted");
    check(storage.path("../escape").empty(), "path allowed parent traversal");
    check(!storage.writeFileAtomic("../escape", "bad").isOk(), "parent traversal write accepted");
    check(!storage.readFile((temp.path / "outside").string(), contents).isOk(), "outside read accepted");
    const fs::path sibling = temp.path / "root-other";
    check(!storage.isInsideRoot(sibling.string()), "sibling prefix accepted as root");
    fs::create_directory_symlink(temp.path, root / "link");
    check(!storage.writeFileAtomic("link/escape", "bad").isOk(), "symlink escape write accepted");
    check(!fs::exists(temp.path / "escape"), "escape file was created");

    Storage::setDefaultRoot("");
    Storage unset(Storage::defaultRoot());
    check(!unset.ensureLayout().isOk(), "empty root layout accepted");
    check(!unset.writeFileAtomic("accidental", "bad").isOk(), "empty root write accepted");
    Storage::setDefaultRoot("relative-root");
    check(Storage::defaultRoot().empty(), "relative root accepted");
}
} // namespace

int main() {
    try {
        testStorage();
        std::cout << "AndroidStorage tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "AndroidStorage test failed: " << error.what() << '\n';
        return 1;
    }
}
