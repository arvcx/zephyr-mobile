// Encrypted string literals.
//
// The build step (tools/encrypt-literals.js) rewrites the string literals of a
// source file into encrypted blobs and calls into this header. The git tree
// keeps the plain literals, so the sources stay readable and the normal
// Release build is untouched; only the protected build compiles the rewritten
// copies.
//
// Why this exists instead of the obfuscator's own `strenc`: that pass
// decrypts a literal into a *per-call stack buffer*, so a `const char*` that
// outlives the call dangles -- and Zephyr hands out `const char*` from
// `toString()`-style functions all over its API. Decoding into a static
// string keeps the pointer valid for the life of the process.

#pragma once

#include <string>

namespace zephyr::core::enc {

// The keystream. tools/encrypt-literals.js implements the same function, so
// the two must be changed together.
inline unsigned char keystream(unsigned key, unsigned index) {
    unsigned x = key + index * 0x9E3779B9u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return static_cast<unsigned char>(x & 0xFFu);
}

inline std::string decode(const char* ciphertext, unsigned size, unsigned key) {
    std::string out;
    out.resize(size);
    for (unsigned i = 0; i < size; ++i) {
        out[i] = static_cast<char>(static_cast<unsigned char>(ciphertext[i]) ^ keystream(key, i));
    }
    return out;
}

// Decrypts one literal and returns the plaintext.
//
// The ciphertext is the literal with every byte XORed against the keystream.
// The key lives in the binary, so this is obfuscation and not cryptography:
// it removes the readable feature map from the image, it does not stop a
// determined reverser who has read this file.
//
// The decoded text lives in a function-local static: it is initialised once,
// on the first call, under the thread-safe rules for local statics, and the
// pointer stays valid for the life of the process. The tag makes every
// literal its own instantiation, so two literals never share a buffer.
template <unsigned Tag>
inline const char* d(const char* ciphertext, unsigned size, unsigned key) {
    static const std::string value = decode(ciphertext, size, key);
    return value.c_str();
}

// The same literal, as a string.
//
// A literal that takes part in a concatenation ("prefix: " + something) needs
// a string on the left: `const char* + const char*` is not an expression C++
// accepts, and the decoder cannot return a type that converts to both
// `const char*` and `std::string` without making every comparison with it
// ambiguous. So the build step uses this form for the concatenations and the
// pointer form everywhere else.
template <unsigned Tag>
inline std::string s(const char* ciphertext, unsigned size, unsigned key) {
    static const std::string value = decode(ciphertext, size, key);
    return value;
}

}  // namespace zephyr::core::enc
