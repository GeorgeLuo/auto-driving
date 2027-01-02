#include "lab/sha256.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace sim::lab {
namespace {
// FIPS 180-4.
constexpr std::uint32_t rounds[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};

std::uint32_t rotated(std::uint32_t value, int bits) { return value >> bits | value << (32-bits); }

void mix(std::array<std::uint32_t,8>& state, const unsigned char* block) {
    std::uint32_t words[64];
    for (int i=0;i<16;++i)
        words[i] = std::uint32_t(block[4*i])<<24 | std::uint32_t(block[4*i+1])<<16 |
                   std::uint32_t(block[4*i+2])<<8 | std::uint32_t(block[4*i+3]);
    for (int i=16;i<64;++i) {
        const auto a = words[i-15], b = words[i-2];
        words[i] = words[i-16]+words[i-7]+(rotated(a,7)^rotated(a,18)^(a>>3))+(rotated(b,17)^rotated(b,19)^(b>>10));
    }
    auto [a,b,c,d,e,f,g,h] = state;
    for (int i=0;i<64;++i) {
        const auto x = h+(rotated(e,6)^rotated(e,11)^rotated(e,25))+((e&f)^(~e&g))+rounds[i]+words[i];
        const auto y = (rotated(a,2)^rotated(a,13)^rotated(a,22))+((a&b)^(a&c)^(b&c));
        h = g; g = f; f = e; e = d+x;
        d = c; c = b; b = a; a = x+y;
    }
    const std::uint32_t added[] = {a,b,c,d,e,f,g,h};
    for (std::size_t i=0;i<state.size();++i) state[i] += added[i];
}
}

std::string sha256(const std::vector<unsigned char>& bytes) {
    std::array<std::uint32_t,8> state{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    const auto whole = bytes.size()/64*64;
    for (std::size_t i=0;i<whole;i+=64) mix(state,bytes.data()+i);
    // The rest, a one bit and the length in bits fill up one or two blocks.
    std::array<unsigned char,128> last{};
    const auto rest = bytes.size()-whole, size = std::size_t(rest < 56 ? 64 : 128);
    for (std::size_t i=0;i<rest;++i) last[i] = bytes[whole+i];
    last[rest] = 0x80;
    const auto bits = std::uint64_t(bytes.size())*8;
    for (int i=0;i<8;++i) last[size-1-i] = static_cast<unsigned char>(bits >> 8*i);
    for (std::size_t i=0;i<size;i+=64) mix(state,last.data()+i);
    std::string text;
    for (const auto word : state) for (int shift=28;shift>=0;shift-=4) text += "0123456789abcdef"[word >> shift & 15];
    return text;
}
}
