#include "WorldCommandQueue.hpp"
#include <cassert>
#include <atomic>
#include <thread>
#include <vector>
int main() {
    zephyr::android::WorldCommandQueue q;
    assert(!q.submit("") && !q.submit("BAD\nNAME"));
    assert(!q.submit("123456789012345678901234567890123"));
    assert(q.submit("TEST:DOOR") && !q.submit("OTHER") && q.result() == 1);
    assert(q.take().value() == "TEST:DOOR" && !q.submit("OTHER"));
    q.complete(0); assert(q.result() == 2 && q.submit("OTHER"));
    assert(q.take().value() == "OTHER"); q.complete(42); assert(q.result() == 142);
    q.clear(); assert(q.result() == 0 && !q.take());
    std::atomic<int> accepted{0};
    std::vector<std::thread> writers;
    for (int i = 0; i < 16; ++i) writers.emplace_back([&] { if (q.submit("WORLD")) ++accepted; });
    for (auto& writer : writers) writer.join();
    assert(accepted == 1 && q.take().value() == "WORLD");
    q.complete(0); assert(q.result() == 2);
}
