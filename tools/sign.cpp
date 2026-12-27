// Signs releases. The secret key stays on the owner's Mac.
//   sign new KEYFILE          makes a key and prints its public half
//   sign public KEYFILE
//   sign note KEYFILE FILE    prints FILE with its signature on top
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <unistd.h>

#include <monocypher.h>

static std::string hex(const uint8_t* b, size_t n) {
    std::string out;
    char two[3];
    for (size_t i = 0; i < n; ++i) std::snprintf(two, sizeof two, "%02x", b[i]), out += two;
    return out;
}
static std::string read(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

int main(int argc, char** argv) {
    std::string what = argc > 2 ? argv[1] : "";
    uint8_t secret[64], open[32];
    if (what == "new") {
        uint8_t seed[32];
        arc4random_buf(seed, sizeof seed);
        crypto_eddsa_key_pair(secret, open, seed);
        int fd = ::open(argv[2], O_WRONLY | O_CREAT | O_EXCL, 0600); // never over an existing one
        if (fd < 0 || write(fd, secret, sizeof secret) != sizeof secret) return std::perror(argv[2]), 1;
        close(fd);
        std::cout << hex(open, 32) << "\n";
        return 0;
    }
    std::string key = read(argc > 2 ? argv[2] : "");
    if (key.size() != 64) return std::cerr << "usage: sign new|public|note KEYFILE [FILE]\n", 1;
    std::copy(key.begin(), key.end(), secret);
    if (what == "public") return std::cout << hex(secret + 32, 32) << "\n", 0;
    if (what != "note" || argc != 4) return 1;
    std::string text = read(argv[3]);
    uint8_t signature[64];
    crypto_eddsa_sign(signature, secret, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    std::cout << "signature " << hex(signature, 64) << "\n" << text;
}
