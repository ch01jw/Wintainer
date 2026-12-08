// The INF built into WintainerDisplay.exe must be byte for byte the file Inf2Cat hashed into the catalog
// (make_package_header.cmake); otherwise the install in the VM fails on the catalog (D-20261110-02).
#include "display_package.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: dbi_display_package_tests <WintainerDisplay.inf>\n");
        return 2;
    }
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<char> inf((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    bool same = inf.size() == sizeof(dbi::display::kInf);
    for (size_t i = 0; same && i < inf.size(); ++i) same = static_cast<unsigned char>(inf[i]) == dbi::display::kInf[i];
    const bool catalog = sizeof(dbi::display::kCatalog) > 64 && dbi::display::kCatalog[0] == 0x30;  // DER SEQUENCE (PKCS #7)
    std::printf("display package: inf %zu bytes %s, catalog %zu bytes %s\n", inf.size(), same ? "matches" : "DIFFERS",
                sizeof(dbi::display::kCatalog), catalog ? "looks like PKCS #7" : "UNEXPECTED");
    return same && catalog ? 0 : 1;
}
