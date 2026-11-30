// obf.h - compile-time string encryption.
//
// Every literal the executor would rather not hand to a byte scan ("zaka",
// "[zaka]", the banner, the config folder, ...) goes through OB(). The literal
// is XOR-ed while the image is built, so the file on disk and the module's
// pages only ever carry ciphertext. At run time the plaintext is rebuilt into
// a stack buffer / a short-lived SSO std::string and never written back into
// the module's own pages, so a memory scan over the mapped image finds no
// readable phrase either.
//
//   printf("%s", OB("text").c_str());   // temporary: valid for the statement
//   const std::string s = OB("text");
//
// OB() takes a string *literal* only (it uses sizeof() on its argument).
#pragma once

#include <cstddef>
#include <string>

namespace obf {
namespace detail {

constexpr unsigned kSeed = 0x9E3779B9u;

// Non-linear mix of the byte index. Inlined into both the compile-time
// encryptor and the run-time decryptor, so the key material lives in code
// (instructions) instead of a key table sitting in .rdata.
constexpr unsigned char Mix(unsigned i) {
    unsigned x = (i + 1u) * kSeed;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 13;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return static_cast<unsigned char>(x);
}

}  // namespace detail

template <size_t N>
class Blob {
  public:
    constexpr Blob(const char (&s)[N]) : enc_{} {
        for (size_t i = 0; i < N; ++i) {
            enc_[i] = static_cast<unsigned char>(s[i]) ^
                      detail::Mix(static_cast<unsigned>(i));
        }
    }

    // Writes the plaintext (N bytes, terminator included) into `out`.
    //
    // The ciphertext is read through a volatile pointer on purpose: every
    // load then counts as an observable access with a value the optimiser may
    // not assume, so the decryption cannot be constant-folded back into a
    // string literal (it does exactly that without the volatile - the plain
    // bytes reappear in .rodata as folded 16-byte stores).
    void Copy(char* out) const {
        const volatile unsigned char* p =
            reinterpret_cast<const volatile unsigned char*>(enc_);
        for (size_t i = 0; i < N; ++i) {
            out[i] = static_cast<char>(p[i] ^
                                       detail::Mix(static_cast<unsigned>(i)));
        }
    }

    std::string Str() const {
        char buf[N];
        Copy(buf);
        return std::string(buf, N - 1);
    }

  private:
    unsigned char enc_[N];
};

}  // namespace obf

// The blob is `static constexpr`, so only the ciphertext lands in .rdata; the
// ciphertext object is constructed during compilation, never loaded from the
// literal itself.
#define OB(lit)                                          \
    ([] {                                                \
        static constexpr ::obf::Blob<sizeof(lit)> ob(lit); \
        return ob.Str();                                  \
    }())
