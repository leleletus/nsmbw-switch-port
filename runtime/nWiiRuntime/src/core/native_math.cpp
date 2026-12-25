// Native versions of six small nw4r/SDK maths functions that the game calls thousands of times per frame:
//   nw4r::math::SinFIdx / CosFIdx, PSMTXConcat, PSMTXCopy, PSMTXMultVec, PSMTXIdentity.
//
// They are put in place by the linker (-Wl,--wrap=<name>_g6, see CMakeLists.txt), so the generated code and its
// PGO profiles do not change. Each one leaves EXACTLY what the generated function leaves: result, volatile
// registers, CR0, guest stack and guest memory. Anything out of the ordinary (entry in the middle, exact mode, an
// interrupt poll that is due, quantised GQR0, addresses outside RAM, overlapping operands, NaN, infinity or
// denormals) goes to the generated function (__real_*).
//
// Why single precision is enough: the generated code does a*c+b in double with Dolphin's tie correction and then
// rounds to single, which is the correctly rounded single result, i.e. what one single-precision FMA gives.
//
// NWII_NATIVE_MATH_CHECK=1 runs both versions on every call and compares them. NWII_NATIVE_MATH_OFF=1: generated ones.
#include "runtime/cpu_context.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

using nwii::runtime::CPUContext;
using nwii::runtime::MMU;

#define NM_LIST(X)                                                                                  \
  X(func_80237BD0_g6, sin_fidx, 27)                                                                 \
  X(func_80237C40_g6, cos_fidx, 23)                                                                 \
  X(PSMTXConcat_801C0540_g6, mtx_concat, 51)                                                        \
  X(PSMTXCopy__mtx_a_mtx_o_801C0500_g6, mtx_copy, 13)                                               \
  X(PSMTXMultVec__mtx_a_mtxvec_o_801C1160_g6, mtx_mult_vec, 21)                                     \
  X(PSMTXIdentity__mtx_a_mtx_o_801C04D0_g6, mtx_identity, 11)

extern "C" {
#define X(name, fn, ic) uint64_t __real_##name(CPUContext &ctx, uint64_t ic_in, uint64_t lr0);
NM_LIST(X)
#undef X
}

namespace {

enum State : int { kInit = 0, kFast = 1, kReal = 2, kCheck = 3 };
int g_state = kInit;

constexpr uint32_t kSinTable = 0x802F74A0u;  // 256 x {sin, cos, sin delta, cos delta}
constexpr uint32_t kUnit01 = 0x804295A0u;    // {0.0f, 1.0f}

#define NM_INLINE __attribute__((always_inline)) inline

NM_INLINE uint32_t be32(const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
NM_INLINE float bef(const uint8_t *p) { const uint32_t v = be32(p); float f; std::memcpy(&f, &v, 4); return f; }
NM_INLINE void put32(uint8_t *p, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }
NM_INLINE void put16(uint8_t *p, uint16_t v) { v = __builtin_bswap16(v); std::memcpy(p, &v, 2); }
NM_INLINE void put64(uint8_t *p, double d) { uint64_t v; std::memcpy(&v, &d, 8); v = __builtin_bswap64(v); std::memcpy(p, &v, 8); }

// [ea, ea + n) in MEM1, MEM2 or the locked cache (g3d works out the bones of the models there), or null
NM_INLINE uint8_t *guest(MMU &m, uint32_t ea, uint32_t n) {
  const uint32_t pa = ea & 0x3FFFFFFFu;
  if (__builtin_expect(pa - 0x10u < MMU::kMem1Size - 0x10u - n, 1)) return m.mem1.data() + pa;
  if (pa - 0x10000000u < MMU::kMem2Size - n) return m.mem2.data() + (pa - 0x10000000u);
  if (ea - MMU::kLCBase < MMU::kLCSize - n) return &m.lc[ea - MMU::kLCBase];
  return nullptr;
}

// ---- four floats -----------------------------------------------------------------------------
#if defined(__aarch64__)
using V4 = float32x4_t;
NM_INLINE V4 load4(const uint8_t *p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); }
NM_INLINE void store4(uint8_t *p, V4 v) { vst1q_u8(p, vrev32q_u8(vreinterpretq_u8_f32(v))); }
NM_INLINE V4 v4(float a, float b, float c, float d) { const float t[4] = {a, b, c, d}; return vld1q_f32(t); }
template <int L> NM_INLINE V4 mul_lane(V4 a, V4 c) { return vmulq_laneq_f32(a, c, L); }
template <int L> NM_INLINE V4 madd_lane(V4 a, V4 c, V4 b) { return vfmaq_laneq_f32(b, a, c, L); }
// lanes 2 and 3 only: b + {0, 1} * c[3]
NM_INLINE V4 add_translation(V4 b, V4 c) {
  const float32x2_t k = vcreate_f32(0x3F80000000000000ull);
  return vcombine_f32(vget_low_f32(b), vfma_laneq_f32(vget_high_f32(b), k, c, 3));
}
NM_INLINE float lane(V4 v, int i) { float t[4]; vst1q_f32(t, v); return t[i]; }
NM_INLINE void set_pairs(CPUContext &c, uint32_t lo, uint32_t hi, V4 v) {
  const float64x2_t a = vcvt_f64_f32(vget_low_f32(v)), b = vcvt_high_f64_f32(v);
  vst1q_lane_f64(&c.fpr[lo], a, 0); vst1q_lane_f64(&c.ps1[lo], a, 1);
  vst1q_lane_f64(&c.fpr[hi], b, 0); vst1q_lane_f64(&c.ps1[hi], b, 1);
}
// every lane is zero or a normal number
NM_INLINE bool plain(V4 a, V4 b, V4 c) {
  const uint32x4_t one = vdupq_n_u32(1);
  const uint32x4_t x = vshlq_n_u32(vreinterpretq_u32_f32(a), 1), y = vshlq_n_u32(vreinterpretq_u32_f32(b), 1),
                   z = vshlq_n_u32(vreinterpretq_u32_f32(c), 1);
  const uint32_t hi = vmaxvq_u32(vmaxq_u32(vmaxq_u32(x, y), z));
  const uint32_t lo = vminvq_u32(vminq_u32(vminq_u32(vsubq_u32(x, one), vsubq_u32(y, one)), vsubq_u32(z, one)));
  return hi < 0xFF000000u && lo >= 0x00FFFFFFu;
}
#else
struct V4 { float f[4]; };
NM_INLINE V4 load4(const uint8_t *p) { return {{bef(p), bef(p + 4), bef(p + 8), bef(p + 12)}}; }
NM_INLINE void store4(uint8_t *p, V4 v) { for (int i = 0; i < 4; i++) { uint32_t u; std::memcpy(&u, &v.f[i], 4); put32(p + 4 * i, u); } }
NM_INLINE V4 v4(float a, float b, float c, float d) { return {{a, b, c, d}}; }
template <int L> NM_INLINE V4 mul_lane(V4 a, V4 c) { for (float &x : a.f) x *= c.f[L]; return a; }
template <int L> NM_INLINE V4 madd_lane(V4 a, V4 c, V4 b) { for (int i = 0; i < 4; i++) b.f[i] = std::fmaf(a.f[i], c.f[L], b.f[i]); return b; }
NM_INLINE V4 add_translation(V4 b, V4 c) { b.f[2] = std::fmaf(0.0f, c.f[3], b.f[2]); b.f[3] = std::fmaf(1.0f, c.f[3], b.f[3]); return b; }
NM_INLINE float lane(V4 v, int i) { return v.f[i]; }
NM_INLINE void set_pairs(CPUContext &c, uint32_t lo, uint32_t hi, V4 v) {
  c.fpr[lo] = v.f[0]; c.ps1[lo] = v.f[1]; c.fpr[hi] = v.f[2]; c.ps1[hi] = v.f[3];
}
NM_INLINE bool plain1(float f) {
  uint32_t u; std::memcpy(&u, &f, 4); u <<= 1;
  return u < 0xFF000000u && u - 1 >= 0x00FFFFFFu;
}
NM_INLINE bool plain(V4 a, V4 b, V4 c) {
  for (int i = 0; i < 4; i++) if (!plain1(a.f[i]) || !plain1(b.f[i]) || !plain1(c.f[i])) return false;
  return true;
}
#endif

NM_INLINE void set_cr0(CPUContext &c, bool lt, bool gt, bool eq) {
  const uint32_t w = (uint32_t)lt | (uint32_t)gt << 8 | (uint32_t)eq << 16;
  std::memcpy(&c.cr[0], &w, 4);
}
NM_INLINE bool gqr0_float(const CPUContext &c) { return (c.gqr[0] & 0x00070007u) == 0; }

// ---- the six functions: true if done, false = nothing touched, use the generated one ---------

// Common part of sine and cosine: angle in 1/256 of a turn -> table entry and fraction.
NM_INLINE bool fidx(CPUContext &c, double a, uint32_t &entry, float &idxf, float &frac, uint8_t *&tab) {
  if (!(a <= 65536.0)) return false;  // also NaN; the subtraction loop is not worth copying
  if ((c.gqr[3] & 0x3F073F07u) != 0x00050005u) return false;
  const int32_t left = c.poll_left.load(std::memory_order_relaxed);
  if (left <= 1) return false;
  const uint32_t sp = c.gpr[1];
  uint8_t *st = guest(c.mmu, sp - 16, 16);
  if (__builtin_expect(!st, 0)) return false;
  c.poll_left.store(left - 1, std::memory_order_relaxed);
  const float f = (float)a;
  const uint32_t idx = f > 65535.0f ? 65535u : (uint32_t)f;
  put32(st, sp);
  put16(st + 12, (uint16_t)idx);
  put16(st + 8, (uint16_t)idx);
  idxf = (float)idx;
  frac = (float)(a - (double)idxf);
  c.gpr[0] = (idx << 4) & 0xFF0u;
  entry = kSinTable + c.gpr[0];
  c.gpr[3] = entry;
  tab = c.mmu.mem1.data() + (entry & 0x3FFFFFFFu);
  return true;
}

NM_INLINE bool sin_fidx(CPUContext &c) {
  const double x = c.fpr[1];
  uint32_t entry; float idxf, frac; uint8_t *t;
  if (!fidx(c, std::fabs(x), entry, idxf, frac, t)) return false;
  const float s = bef(t), d = bef(t + 8);
  const float m = frac * d;
  const double r = (double)(s + m);
  c.gpr[4] = kSinTable;
  c.fill(0, (double)m); c.fill(2, (double)s); c.fill(3, (double)d); c.fill(4, (double)frac);
  c.ps1[1] = r;
  c.fpr[1] = x < 0.0 ? -r : r;
  set_cr0(c, x < 0.0, x > 0.0, x == 0.0);
  return true;
}

NM_INLINE bool cos_fidx(CPUContext &c) {
  const double a = std::fabs(c.fpr[1]);
  uint32_t entry; float idxf, frac; uint8_t *t;
  if (!fidx(c, a, entry, idxf, frac, t)) return false;
  const float s = bef(t + 4), d = bef(t + 12);
  c.fill(0, (double)s); c.fill(2, (double)frac);
  c.fill(1, (double)(s + frac * d));
  set_cr0(c, a < 65536.0, false, a == 65536.0);
  return true;
}

NM_INLINE bool mtx_concat(CPUContext &c) {
  if (!gqr0_float(c)) return false;
  const uint32_t sp = c.gpr[1];
  const uint8_t *a = guest(c.mmu, c.gpr[3], 48), *b = guest(c.mmu, c.gpr[4], 48);
  uint8_t *o = guest(c.mmu, c.gpr[5], 48), *st = guest(c.mmu, sp - 64, 64);
  if (__builtin_expect(!a || !b || !o || !st, 0)) return false;
  const V4 a0 = load4(a), a1 = load4(a + 16), a2 = load4(a + 32);
  const V4 b0 = load4(b), b1 = load4(b + 16), b2 = load4(b + 32);
  const V4 r0 = add_translation(madd_lane<2>(b2, a0, madd_lane<1>(b1, a0, mul_lane<0>(b0, a0))), a0);
  const V4 r1 = add_translation(madd_lane<2>(b2, a1, madd_lane<1>(b1, a1, mul_lane<0>(b0, a1))), a1);
  const V4 r2 = add_translation(madd_lane<2>(b2, a2, madd_lane<1>(b1, a2, mul_lane<0>(b0, a2))), a2);
  if (__builtin_expect(!plain(r0, r1, r2), 0)) return false;
  put32(st, sp);
  put64(st + 8, c.fpr[14]); put64(st + 16, c.fpr[15]); put64(st + 40, c.fpr[31]);
  store4(o, r0); store4(o + 16, r1); store4(o + 32, r2);
  c.gpr[6] = kUnit01;
  c.fpr[1] = lane(a0, 2); c.ps1[1] = lane(a0, 3);
  c.fpr[3] = lane(a1, 2); c.ps1[3] = lane(a1, 3);
  set_pairs(c, 4, 5, a2);
  set_pairs(c, 6, 7, b0); set_pairs(c, 8, 9, b1); set_pairs(c, 10, 11, b2);
  set_pairs(c, 12, 13, r0);
  c.ps1[14] = lane(r1, 1); c.ps1[15] = lane(r1, 3); c.ps1[31] = 1.0;
  set_pairs(c, 2, 0, r2);
  return true;
}

NM_INLINE bool mtx_copy(CPUContext &c) {
  if (!gqr0_float(c)) return false;
  const uint32_t ga = c.gpr[3], go = c.gpr[4];
  const uint8_t *a = guest(c.mmu, ga, 48);
  uint8_t *o = guest(c.mmu, go, 48);
  if (__builtin_expect(!a || !o, 0)) return false;
  if (__builtin_expect(ga != go && go - ga + 47u < 95u, 0)) return false;  // partial overlap: order matters
  const V4 r0 = load4(a), r1 = load4(a + 16), r2 = load4(a + 32);
  if (__builtin_expect(!plain(r0, r1, r2), 0)) return false;
  store4(o, r0); store4(o + 16, r1); store4(o + 32, r2);
  set_pairs(c, 0, 1, r0); set_pairs(c, 2, 3, r1); set_pairs(c, 4, 5, r2);
  return true;
}

NM_INLINE bool mtx_mult_vec(CPUContext &c) {
  if (!gqr0_float(c)) return false;
  const uint32_t gm = c.gpr[3], go = c.gpr[5];
  const uint8_t *m = guest(c.mmu, gm, 48), *v = guest(c.mmu, c.gpr[4], 12);
  uint8_t *o = guest(c.mmu, go, 12);
  if (__builtin_expect(!m || !v || !o, 0)) return false;
  if (__builtin_expect(go - gm + 11u < 59u, 0)) return false;  // writes into the matrix while reading it
  float r[3], p0 = 0, p1 = 0, s0 = 0, s1 = 0, q0, q1, t0, t1;
  const float x = bef(v), y = bef(v + 4), z = bef(v + 8);
  float w[4];
  auto row = [&](const uint8_t *p, float &a0, float &a1, float &b0, float &b1) {
    for (int i = 0; i < 4; i++) w[i] = bef(p + 4 * i);
    a0 = w[0] * x; a1 = w[1] * y;
    b0 = __builtin_fmaf(w[2], z, a0); b1 = __builtin_fmaf(w[3], 1.0f, a1);
    return b0 + b1;
  };
  r[0] = row(m, p0, p1, s0, s1);
  r[1] = row(m + 16, q0, q1, t0, t1);
  const float n0 = w[0], n1 = w[1], n2 = w[2], n3 = w[3];
  r[2] = row(m + 32, p0, p1, s0, s1);
  if (__builtin_expect(!plain(v4(r[0], r[1], r[2], 0.0f), v4(p0, p1, q0, q1), v4(s0, s1, t0, t1)), 0)) return false;
  for (int i = 0; i < 3; i++) { uint32_t u; std::memcpy(&u, &r[i], 4); put32(o + 4 * i, u); }
  auto set = [&](uint32_t d, float a, float b) { c.fpr[d] = a; c.ps1[d] = b; };
  set(0, x, y); set(1, z, 1.0f);
  set(2, w[0], w[1]); set(3, w[2], w[3]); set(4, p0, p1); set(5, s0, s1);
  set(8, n0, n1); set(9, n2, n3); set(10, q0, q1); set(11, t0, t1);
  c.fpr[6] = r[2]; c.ps1[6] = (double)(float)c.ps1[6];
  c.fpr[12] = r[1]; c.ps1[12] = (double)(float)c.ps1[12];
  return true;
}

NM_INLINE bool mtx_identity(CPUContext &c) {
  if (!gqr0_float(c)) return false;
  uint8_t *o = guest(c.mmu, c.gpr[3], 48);
  if (__builtin_expect(!o, 0)) return false;
  store4(o, v4(1, 0, 0, 0)); store4(o + 16, v4(0, 1, 0, 0)); store4(o + 32, v4(0, 0, 1, 0));
  c.fill(0, 0.0);
  c.fpr[1] = 0.0; c.ps1[1] = 1.0;
  c.fpr[2] = 1.0; c.ps1[2] = 0.0;
  return true;
}

// ---- start-up and check mode -----------------------------------------------------------------

using Real = uint64_t (*)(CPUContext &, uint64_t, uint64_t);

int first_call(CPUContext &c) {
  const char *off = std::getenv("NWII_NATIVE_MATH_OFF"), *chk = std::getenv("NWII_NATIVE_MATH_CHECK");
  // the constants that the functions above take for granted, read from the running game
  const uint8_t *k = c.mmu.mem1.data() + (kUnit01 & 0x3FFFFFFFu), *r2 = guest(c.mmu, c.gpr[2] - 20304, 1024);
  const bool good = r2 && bef(k) == 0.0f && bef(k + 4) == 1.0f && bef(r2) == 1.0f && bef(r2 + 4) == 0.0f &&
                    bef(r2 + 880) == 65536.0f && bef(r2 + 884) == 0.0f && nwii::runtime::g_watch_addr == 0;
  const int s = !good || (off && *off == '1') ? kReal : chk && *chk == '1' ? kCheck : kFast;
  std::fprintf(stderr, "[NMATH] native maths: %s\n", s == kFast ? "on" : s == kCheck ? "check" : good ? "off" : "off (constants differ)");
  g_state = s;
  return s;
}

struct Snap {
  std::array<uint32_t, 32> gpr;
  std::array<double, 32> fpr, ps1;
  uint8_t cr[32];
  int32_t poll;
  uint8_t stack[64], out[4][48];
};
void take(CPUContext &c, uint8_t *const *w, Snap &s) {
  s.gpr = c.gpr; s.fpr = c.fpr; s.ps1 = c.ps1;
  std::memcpy(s.cr, &c.cr[0], 32);
  s.poll = c.poll_left.load(std::memory_order_relaxed);
  if (w[0]) std::memcpy(s.stack, w[0], 64);
  for (int i = 0; i < 3; i++) if (w[i + 1]) std::memcpy(s.out[i], w[i + 1], 48);
}
void put(CPUContext &c, uint8_t *const *w, const Snap &s) {
  c.gpr = s.gpr; c.fpr = s.fpr; c.ps1 = s.ps1;
  std::memcpy(&c.cr[0], s.cr, 32);
  c.poll_left.store(s.poll, std::memory_order_relaxed);
  if (w[0]) std::memcpy(w[0], s.stack, 64);
  for (int i = 0; i < 3; i++) if (w[i + 1]) std::memcpy(w[i + 1], s.out[i], 48);
}

template <class Fn>
uint64_t slow(CPUContext &c, uint64_t ic, uint64_t lr0, Real real, Fn fn, const char *name, int id) {
  int s = g_state;
  if (s == kInit) s = first_call(c);
  if (s != kCheck || (lr0 >> 32)) return real(c, ic, lr0);
  static std::atomic<uint64_t> calls[6], fast[6], bad[6];
  uint8_t *w[4] = {guest(c.mmu, c.gpr[1] - 64, 64), guest(c.mmu, c.gpr[3], 48), guest(c.mmu, c.gpr[4], 48), guest(c.mmu, c.gpr[5], 48)};
  Snap before{}, mine{}, theirs{};
  take(c, w, before);
  const bool done = fn(c);
  take(c, w, mine);
  put(c, w, before);
  const uint64_t r = real(c, ic, lr0);
  const uint64_t n = ++calls[id];
  if (done) {
    ++fast[id];
    take(c, w, theirs);
    // poll_left may be changed by other threads (poll_kick): not compared
    const bool same = !std::memcmp(&mine.gpr, &theirs.gpr, sizeof mine.gpr) && !std::memcmp(&mine.fpr, &theirs.fpr, sizeof mine.fpr) &&
                      !std::memcmp(&mine.ps1, &theirs.ps1, sizeof mine.ps1) && !std::memcmp(mine.cr, theirs.cr, 32) &&
                      !std::memcmp(mine.stack, theirs.stack, 64) && !std::memcmp(mine.out, theirs.out, sizeof mine.out);
    if (!same && ++bad[id] <= 5) {
      std::fprintf(stderr, "[NMATH] DIFFERENT %s call %llu\n", name, (unsigned long long)n);
      for (int i = 0; i < 32; i++) {
        if (mine.gpr[i] != theirs.gpr[i]) std::fprintf(stderr, "[NMATH]   r%d %08x / %08x\n", i, mine.gpr[i], theirs.gpr[i]);
        if (std::memcmp(&mine.fpr[i], &theirs.fpr[i], 8)) std::fprintf(stderr, "[NMATH]   f%d %a / %a\n", i, mine.fpr[i], theirs.fpr[i]);
        if (std::memcmp(&mine.ps1[i], &theirs.ps1[i], 8)) std::fprintf(stderr, "[NMATH]   ps1[%d] %a / %a\n", i, mine.ps1[i], theirs.ps1[i]);
      }
      if (std::memcmp(mine.cr, theirs.cr, 32)) std::fprintf(stderr, "[NMATH]   CR\n");
      if (std::memcmp(mine.stack, theirs.stack, 64)) std::fprintf(stderr, "[NMATH]   stack\n");
      if (std::memcmp(mine.out, theirs.out, sizeof mine.out)) std::fprintf(stderr, "[NMATH]   memory\n");
    }
  }
  if ((n & (n - 1)) == 0 && n >= 1024)
    std::fprintf(stderr, "[NMATH] %s: %llu calls, %llu native, %llu different\n", name, (unsigned long long)n,
                 (unsigned long long)fast[id].load(), (unsigned long long)bad[id].load());
  return r;
}

enum { sin_fidx_id, cos_fidx_id, mtx_concat_id, mtx_copy_id, mtx_mult_vec_id, mtx_identity_id };
#if defined(__SWITCH__)
constexpr bool kCount = false;  // the generated code is built with G7_NOIC there
#else
constexpr bool kCount = true;
#endif

}  // namespace

extern "C" {
#define X(name, fn, ic)                                                                             \
  __attribute__((hot)) uint64_t __wrap_##name(CPUContext &ctx, uint64_t ic_in, uint64_t lr0) {      \
    if (__builtin_expect(g_state != kFast, 0))                                                      \
      return slow(ctx, ic_in, lr0, __real_##name, [](CPUContext &c) { return fn(c); }, #fn, fn##_id); \
    if (__builtin_expect((lr0 >> 32) != 0, 0) || __builtin_expect(!fn(ctx), 0)) return __real_##name(ctx, ic_in, lr0); \
    return kCount ? ic_in + (ic) : ic_in;                                                           \
  }
NM_LIST(X)
#undef X
}
