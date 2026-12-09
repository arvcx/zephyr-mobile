#include "TokenRecovery.hpp"
#include <cassert>
#include <string>
using zephyr::android::packRenewedToken;
int main() {
    assert(packRenewedToken("", "old|rid|mac|wk", "a", "b", "c").empty());
    assert(packRenewedToken("new", "old|rid|mac|wk", "a", "b", "c") == "new|rid|mac|wk");
    assert(packRenewedToken("new", "old", "rid", "mac", "wk") == "new|rid|mac|wk");
    assert(packRenewedToken("new|r2|m2|w2", "old|rid|mac|wk", "a", "b", "c") == "new|r2|m2|w2");
}
