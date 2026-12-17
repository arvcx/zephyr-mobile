#include "LicenseUrlValidation.hpp"
#include <cassert>
int main() {
 using zephyr::android::validLicenseUrlText;
 assert(validLicenseUrlText("https://trusted.example"));
 assert(validLicenseUrlText("https://127.0.0.1:443"));
 assert(validLicenseUrlText("http://trusted.example"));
 assert(validLicenseUrlText("http://127.0.0.1:8787"));
 assert(!validLicenseUrlText("https://host\tbad"));
 assert(!validLicenseUrlText("https://user@host"));
 assert(!validLicenseUrlText("https://host\\path"));
}
