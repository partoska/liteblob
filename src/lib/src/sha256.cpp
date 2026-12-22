/*
 * LiteBlob - Simple, streaming object storage.
 * Copyright (C) 2024-2026 Fabrika Charvat s.r.o. All rights reserved.
 * Developed by Partoska Laboratory team, <https://lab.partoska.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * You can contact the author(s) via email at ask <at> partoska.com.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "sha256.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#if defined(__aarch64__) && !defined(_MSC_VER)
#define LB_SHA_ARM 1
#include <arm_neon.h>
#if defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif
#endif

#if (defined(__x86_64__) || defined(_M_X64))                                  \
    && (defined(__GNUC__) || defined(__clang__) || defined(_MSC_VER))
#define LB_SHA_X86 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

constexpr std::uint32_t K[64]
    = { 0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
        0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };

constexpr std::uint32_t
rotr (std::uint32_t x, int n)
{
  return (x >> n) | (x << (32 - n));
}

using compress_fn = void (*) (std::uint32_t *state, const std::uint8_t *data,
                              std::size_t blocks);

void
compress_portable (std::uint32_t *state, const std::uint8_t *data,
                   std::size_t blocks)
{
  for (; blocks > 0; --blocks, data += 64)
    {
      std::uint32_t w[64];
      for (int i = 0; i < 16; ++i)
        {
          w[i] = (std::uint32_t (data[i * 4]) << 24)
                 | (std::uint32_t (data[i * 4 + 1]) << 16)
                 | (std::uint32_t (data[i * 4 + 2]) << 8)
                 | std::uint32_t (data[i * 4 + 3]);
        }
      for (int i = 16; i < 64; ++i)
        {
          const std::uint32_t s0
              = rotr (w[i - 15], 7) ^ rotr (w[i - 15], 18) ^ (w[i - 15] >> 3);
          const std::uint32_t s1
              = rotr (w[i - 2], 17) ^ rotr (w[i - 2], 19) ^ (w[i - 2] >> 10);
          w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

      std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
      std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
      for (int i = 0; i < 64; ++i)
        {
          const std::uint32_t s1 = rotr (e, 6) ^ rotr (e, 11) ^ rotr (e, 25);
          const std::uint32_t ch = (e & f) ^ (~e & g);
          const std::uint32_t t1 = h + s1 + ch + K[i] + w[i];
          const std::uint32_t s0 = rotr (a, 2) ^ rotr (a, 13) ^ rotr (a, 22);
          const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
          const std::uint32_t t2 = s0 + maj;
          h = g;
          g = f;
          f = e;
          e = d + t1;
          d = c;
          c = b;
          b = a;
          a = t1 + t2;
        }
      state[0] += a;
      state[1] += b;
      state[2] += c;
      state[3] += d;
      state[4] += e;
      state[5] += f;
      state[6] += g;
      state[7] += h;
    }
}

#if LB_SHA_ARM
// ARMv8 SHA-2 instructions: four rounds per vsha256h/h2 pair.
#if defined(__clang__)
__attribute__ ((target ("sha2")))
#else
__attribute__ ((target ("+sha2")))
#endif
void
compress_armv8 (std::uint32_t *state, const std::uint8_t *data,
                std::size_t blocks)
{
  uint32x4_t s0 = vld1q_u32 (state);
  uint32x4_t s1 = vld1q_u32 (state + 4);
  for (; blocks > 0; --blocks, data += 64)
    {
      const uint32x4_t save0 = s0;
      const uint32x4_t save1 = s1;
      uint32x4_t msg[4];
      for (int k = 0; k < 4; ++k)
        {
          msg[k]
              = vreinterpretq_u32_u8 (vrev32q_u8 (vld1q_u8 (data + 16 * k)));
        }
      for (int i = 0; i < 16; ++i)
        {
          const uint32x4_t wk = vaddq_u32 (msg[i & 3], vld1q_u32 (&K[4 * i]));
          const uint32x4_t abcd = s0;
          s0 = vsha256hq_u32 (s0, s1, wk);
          s1 = vsha256h2q_u32 (s1, abcd, wk);
          if (i < 12)
            {
              msg[i & 3] = vsha256su1q_u32 (
                  vsha256su0q_u32 (msg[i & 3], msg[(i + 1) & 3]),
                  msg[(i + 2) & 3], msg[(i + 3) & 3]);
            }
        }
      s0 = vaddq_u32 (s0, save0);
      s1 = vaddq_u32 (s1, save1);
    }
  vst1q_u32 (state, s0);
  vst1q_u32 (state + 4, s1);
}

bool
has_armv8_sha2 ()
{
#if defined(__APPLE__)
  return true; // Every Apple arm64 processor has them.
#elif defined(__linux__) && defined(HWCAP_SHA2)
  return (getauxval (AT_HWCAP) & HWCAP_SHA2) != 0;
#else
  return false;
#endif
}
#endif

#if LB_SHA_X86
// x86 SHA extensions (SHA-NI): two rounds per sha256rnds2. The state is
// kept as ABEF / CDGH, the order the instructions want.
#if defined(__GNUC__) || defined(__clang__)
__attribute__ ((target ("sha,sse4.1")))
#endif
void
compress_shani (std::uint32_t *state, const std::uint8_t *data,
                std::size_t blocks)
{
  const __m128i mask
      = _mm_set_epi64x (0x0c0d0e0f08090a0bULL, 0x0405060700010203ULL);
  __m128i tmp = _mm_loadu_si128 (reinterpret_cast<const __m128i *> (state));
  __m128i s1 = _mm_loadu_si128 (reinterpret_cast<const __m128i *> (state + 4));
  tmp = _mm_shuffle_epi32 (tmp, 0xB1);       // CDAB
  s1 = _mm_shuffle_epi32 (s1, 0x1B);         // EFGH
  __m128i s0 = _mm_alignr_epi8 (tmp, s1, 8); // ABEF
  s1 = _mm_blend_epi16 (s1, tmp, 0xF0);      // CDGH

  for (; blocks > 0; --blocks, data += 64)
    {
      const __m128i save0 = s0;
      const __m128i save1 = s1;
      __m128i msg[4];
      for (int k = 0; k < 4; ++k)
        {
          msg[k] = _mm_shuffle_epi8 (
              _mm_loadu_si128 (
                  reinterpret_cast<const __m128i *> (data + 16 * k)),
              mask);
        }
      for (int i = 0; i < 16; ++i)
        {
          __m128i wk = _mm_add_epi32 (
              msg[i & 3],
              _mm_loadu_si128 (reinterpret_cast<const __m128i *> (&K[4 * i])));
          s1 = _mm_sha256rnds2_epu32 (s1, s0, wk);
          wk = _mm_shuffle_epi32 (wk, 0x0E);
          s0 = _mm_sha256rnds2_epu32 (s0, s1, wk);
          if (i < 12)
            {
              __m128i t = _mm_sha256msg1_epu32 (msg[i & 3], msg[(i + 1) & 3]);
              t = _mm_add_epi32 (
                  t, _mm_alignr_epi8 (msg[(i + 3) & 3], msg[(i + 2) & 3], 4));
              msg[i & 3] = _mm_sha256msg2_epu32 (t, msg[(i + 3) & 3]);
            }
        }
      s0 = _mm_add_epi32 (s0, save0);
      s1 = _mm_add_epi32 (s1, save1);
    }

  tmp = _mm_shuffle_epi32 (s0, 0x1B);   // FEBA
  s1 = _mm_shuffle_epi32 (s1, 0xB1);    // DCHG
  s0 = _mm_blend_epi16 (tmp, s1, 0xF0); // DCBA
  s1 = _mm_alignr_epi8 (s1, tmp, 8);    // HGFE
  _mm_storeu_si128 (reinterpret_cast<__m128i *> (state), s0);
  _mm_storeu_si128 (reinterpret_cast<__m128i *> (state + 4), s1);
}

bool
has_shani ()
{
#if defined(_MSC_VER)
  int r[4];
  __cpuid (r, 0);
  if (r[0] < 7)
    {
      return false;
    }
  __cpuid (r, 1);
  const bool sse41 = (r[2] & (1 << 19)) != 0;
  __cpuidex (r, 7, 0);
  return sse41 && (r[1] & (1 << 29)) != 0;
#else
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (!__get_cpuid (1, &a, &b, &c, &d) || (c & (1u << 19)) == 0)
    {
      return false;
    }
  if (!__get_cpuid_count (7, 0, &a, &b, &c, &d))
    {
      return false;
    }
  return (b & (1u << 29)) != 0;
#endif
}
#endif

struct implementation
{
  const char *name;
  compress_fn fn;
};

std::vector<implementation>
available ()
{
  std::vector<implementation> out{ { "portable", compress_portable } };
#if LB_SHA_ARM
  if (has_armv8_sha2 ())
    {
      out.push_back ({ "armv8", compress_armv8 });
    }
#endif
#if LB_SHA_X86
  if (has_shani ())
    {
      out.push_back ({ "sha-ni", compress_shani });
    }
#endif
  return out;
}

// The best one: the last available.
implementation &
active ()
{
  static implementation chosen = available ().back ();
  return chosen;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

sha256::sha256 ()
    : _state{ 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
              0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 },
      _buffer{}
{
}

void
sha256::update (const void *data, std::size_t size)
{
  const auto *p = static_cast<const std::uint8_t *> (data);
  _length += size;

  if (_buffered > 0)
    {
      const std::size_t take = std::min (size, _buffer.size () - _buffered);
      std::memcpy (_buffer.data () + _buffered, p, take);
      _buffered += take;
      p += take;
      size -= take;
      if (_buffered < _buffer.size ())
        {
          return;
        }
      active ().fn (_state.data (), _buffer.data (), 1);
      _buffered = 0;
    }

  if (size >= 64)
    {
      const std::size_t blocks = size / 64;
      active ().fn (_state.data (), p, blocks);
      p += blocks * 64;
      size -= blocks * 64;
    }

  if (size > 0)
    {
      std::memcpy (_buffer.data (), p, size);
      _buffered = size;
    }
}

std::string
sha256::hex_digest ()
{
  const std::uint64_t bits = _length * 8;
  const std::uint8_t pad = 0x80;
  update (&pad, 1);
  const std::uint8_t zero = 0;
  while (_buffered != 56)
    {
      update (&zero, 1);
    }
  std::uint8_t len[8];
  for (int i = 0; i < 8; ++i)
    {
      len[i] = static_cast<std::uint8_t> (bits >> (56 - 8 * i));
    }
  update (len, 8);

  static const char *hex = "0123456789abcdef";
  std::string out;
  out.reserve (64);
  for (std::uint32_t v : _state)
    {
      for (int shift = 28; shift >= 0; shift -= 4)
        {
          out.push_back (hex[(v >> shift) & 0xf]);
        }
    }
  return out;
}

const char *
sha256::implementation ()
{
  return active ().name;
}

std::vector<const char *>
sha256::implementations ()
{
  std::vector<const char *> names;
  for (const auto &i : available ())
    {
      names.push_back (i.name);
    }
  return names;
}

bool
sha256::use (const char *name)
{
  for (const auto &i : available ())
    {
      if (std::strcmp (i.name, name) == 0)
        {
          active () = i;
          return true;
        }
    }
  return false;
}

} // namespace liteblob
