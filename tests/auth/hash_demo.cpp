#include <sodium.h>
#include <sys/resource.h>
#include <chrono>
#include <iostream>

int main()
{
    if (sodium_init() < 0) return 1;
    char input[24], encoded[crypto_pwhash_STRBYTES];
    randombytes_buf(input, sizeof(input));
    using Clock = std::chrono::steady_clock;
    auto start = Clock::now();
    if (crypto_pwhash_str(encoded, input, sizeof(input),
                          crypto_pwhash_OPSLIMIT_INTERACTIVE,
                          crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0) return 1;
    auto middle = Clock::now();
    if (crypto_pwhash_str_verify(encoded, input, sizeof(input)) != 0) return 1;
    auto end = Clock::now();
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage)) return 1;
    input[0] ^= 1;
    if (crypto_pwhash_str_verify(encoded, input, sizeof(input)) == 0) return 1;
    sodium_memzero(input, sizeof(input));
    using Ms = std::chrono::duration<double, std::milli>;
    std::cout << "hash_ms=" << Ms(middle - start).count()
              << " verify_ms=" << Ms(end - middle).count()
              << " memlimit=" << crypto_pwhash_MEMLIMIT_INTERACTIVE
              << " peak_kib=" << usage.ru_maxrss << " wrong=rejected\n";
}
