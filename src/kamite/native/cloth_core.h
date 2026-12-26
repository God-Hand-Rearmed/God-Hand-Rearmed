#pragma once

// Rung 4's cloth natives (claude/rung4-cloth-map.md, "Grilled" 7-10): the bodies. Floats go through the runtime's own
// FPU / VU functions (ps2_runtime_macros.h: FPU_*_S -> ps2FpuMul / Add / Sub / Divide / Sqrt, ps2VuAdd / Sub / Mul,
// ps2VuSqrt), the ones the recompiled code calls: the results are the recompiled game's by construction, the PS2's
// edges included, so these natives never decline on a float (grill 10). The leaves work on the whole context, as the
// recompiled code leaves it.

#include "kamite/native/ee_ctx.h"
#include "ps2_runtime_macros.h"

#include <cstdint>
#include <cstring>

namespace kamite::native::cloth
{
    // A value the compiler must not know (no float op folded on a path where it knows an operand): GCC folds x + -0.0,
    // x - 0.0 or x * 1.0 to x, which the game thread's flush of denormals (DAZ) does not (shadow_test, Dec 1: Adjust_theta
    // of a denormal on the t1 == 0 path), and folds constants with its own rounding, not the game thread's chop. Every
    // operand of the cloth's float ops passes through it. GCC / clang (the sandbox, the Linux builds): an empty asm that
    // owns the register (free). MSVC (no inline asm on x64; the sweep's (3), Dec 3): an AND with an all-ones mask read at
    // startup through a volatile, so no optimizer (LTCG included) knows it: the bits pass unchanged (bitwise: DAZ and
    // NaNs untouched) and the operand is unknown, so nothing folds; one andps per operand. Until Dec 3 it was a volatile
    // copy (K's A/B, Dec 3: no measurable difference on MSVC; the mask kept as the simpler of the two). The sandbox builds the MSVC path with GCC: -DKAMITE_OPAQUE_MASK.
#if (defined(__GNUC__) || defined(__clang__)) && !defined(KAMITE_OPAQUE_VOLATILE) && !defined(KAMITE_OPAQUE_MASK)
#if defined(__aarch64__)
#define KM_OPAQUE_REG "+w" // ARM64 (Android): a SIMD / FP register; __m128 is sse2neon's float32x4_t there
#else
#define KM_OPAQUE_REG "+x" // an SSE register
#endif
    KM_NATIVE_INLINE float opaque(float v)
    {
        __asm__ volatile("" : KM_OPAQUE_REG(v));
        return v;
    }
    KM_NATIVE_INLINE __m128 opaque(__m128 v)
    {
        __asm__ volatile("" : KM_OPAQUE_REG(v));
        return v;
    }
#elif defined(KAMITE_OPAQUE_VOLATILE) // the old MSVC path on GCC (the sandbox)
    KM_NATIVE_INLINE float opaque(float v)
    {
        volatile float t = v;
        return t;
    }
    KM_NATIVE_INLINE __m128 opaque(__m128 v)
    {
        const __m128i i = _mm_castps_si128(v);
        volatile int64_t lo = _mm_cvtsi128_si64(i), hi = _mm_extract_epi64(i, 1);
        return _mm_castsi128_ps(_mm_set_epi64x(hi, lo));
    }
#else
    inline __m128 opaqueMaskInit()
    {
        volatile uint32_t ones = 0xFFFFFFFFu;
        return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(ones)));
    }
    inline const __m128 g_opaqueMask = opaqueMaskInit();
    KM_NATIVE_INLINE float opaque(float v)
    {
        return _mm_cvtss_f32(_mm_and_ps(_mm_set_ss(v), g_opaqueMask));
    }
    KM_NATIVE_INLINE __m128 opaque(__m128 v)
    {
        return _mm_and_ps(v, g_opaqueMask);
    }
#endif
    // The recompiled code's FPU / VU ops on operands the compiler can't see through
    KM_NATIVE_INLINE float fadd(float a, float b) { return FPU_ADD_S(opaque(a), opaque(b)); }
    KM_NATIVE_INLINE float fsub(float a, float b) { return FPU_SUB_S(opaque(a), opaque(b)); }
    KM_NATIVE_INLINE float fmul(float a, float b) { return FPU_MUL_S(opaque(a), opaque(b)); }
    KM_NATIVE_INLINE __m128 vadd(__m128 a, __m128 b) { return PS2_VADD(opaque(a), opaque(b)); }
    KM_NATIVE_INLINE __m128 vsub(__m128 a, __m128 b) { return PS2_VSUB(opaque(a), opaque(b)); }
    KM_NATIVE_INLINE __m128 vmul(__m128 a, __m128 b) { return PS2_VMUL(opaque(a), opaque(b)); }
    KM_NATIVE_INLINE __m128 vmadd(__m128 acc, __m128 a, __m128 b) { return PS2_VMADD(opaque(acc), opaque(a), opaque(b)); }
    KM_NATIVE_INLINE __m128 vmsub(__m128 acc, __m128 a, __m128 b) { return PS2_VMSUB(opaque(acc), opaque(a), opaque(b)); }

    inline uint32_t fbits(float f)
    {
        uint32_t b;
        std::memcpy(&b, &f, 4);
        return b;
    }
    inline float bitsf(uint32_t b)
    {
        float f;
        std::memcpy(&f, &b, 4);
        return f;
    }
    // a VU result written into the lanes of `mask` (x = bit 0 ... w = bit 3): the generated code's _mm_blendv_ps
    inline __m128 lanes(__m128 old, __m128 r, int mask)
    {
        const __m128i m = _mm_set_epi32((mask & 8) ? -1 : 0, (mask & 4) ? -1 : 0, (mask & 2) ? -1 : 0, (mask & 1) ? -1 : 0);
        return _mm_blendv_ps(old, r, _mm_castsi128_ps(m));
    }
    template <int L>
    inline __m128 bc(__m128 v) // a broadcast field (x = 0 ... w = 3)
    {
        return _mm_shuffle_ps(v, v, _MM_SHUFFLE(L, L, L, L));
    }

    // ---- Adjust_theta 0x1F7D48 (asm, a leaf; f12 = x): x wrapped into (-pi, pi] ---------------------------------------
    // f2 = 1 / pi (0x3EA2F983), f1 = pi (0x40490FDB); f3 = x f2; t0 = x's bits (mfc1: sign-extended); f3 = cvt.w.s(f3);
    // t0 = (0 < t0) (slt on the 64-bit register); t1 = f3's bits; t2 = -2; t1 = t1 + t0 (add: an overflow raises an
    // exception in the recompiled code -> false, decline); t1 &= t2 (64-bit); f3 = cvt.s.w(t1) x f1; f12 = x - f3; f0 =
    // f12 (the jr's delay slot). Writes t0, t1, t2, f0, f1, f2, f3, f12.
    inline bool adjustTheta(R5900Context *ctx)
    {
        const float x = ctx->f[12];
        const float f2 = bitsf(0x3EA2F983u), f1 = bitsf(0x40490FDBu);
        const float f3 = fmul(x, f2);
        const int64_t t0bits = static_cast<int64_t>(static_cast<int32_t>(fbits(x)));
        const int32_t w = FPU_CVT_W_S(opaque(f3));
        const int64_t t0 = (0 < t0bits) ? 1 : 0;
        const int64_t sum = static_cast<int64_t>(w) + t0;
        if (sum > INT32_MAX || sum < INT32_MIN)
            return false;
        const int64_t t1 = static_cast<int64_t>(static_cast<int32_t>(sum)) & static_cast<int64_t>(-2);
        const float f3b = fmul(FPU_CVT_S_W(static_cast<int32_t>(t1)), f1);
        const float f12 = fsub(x, f3b);
        Ps2SetGprScalar64(ctx, 8, t0);
        Ps2SetGprScalar64(ctx, 9, t1);
        Ps2SetGprScalar64(ctx, 10, -2);
        ctx->f[1] = f1;
        ctx->f[2] = f2;
        ctx->f[3] = f3b;
        ctx->f[12] = f12;
        ctx->f[0] = f12;
        return true;
    }

    // ---- capVu0Sin 0x1F7EF0 (asm, a leaf; f12 = x) ------------------------------------------------------------------
    // f0 = 0; c = x < 0 (c.lt.s, fcr31 bit 23); at = 0x3FC90FDB, f0 = pi / 2; c: f12 = f0 + x, a3 = 1; else f12 = f0 - x,
    // a3 = 0. t0 = f12's bits (sign-extended, the register's upper half kept); vf6 = t0 whole (qmtc2.ni); t0 = 0x3BF140,
    // vf5 = the table there (lqc2: read from RAM); then the VU program as generated (motion_core.h's cosBody: s = cos(x)
    // by the polynomial), vf7.x = s^2, vf7.w = 1 - s^2, Q = vsqrt(vf7.w) (VU status I / D as ps2VuSqrt), vf7.x = Q; vf4.x
    // = 0 +- Q (- when a3). t1 = vf4 whole (qmfc2.ni); f12 = vf4.x, f0 = f12. ram: the guest RAM (the table's quadword).
    inline void capVu0Sin(R5900Context *ctx, const uint8_t *table16)
    {
        const float x = ctx->f[12];
        const bool c = FPU_C_OLT_S(opaque(x), opaque(bitsf(0u)));
        ctx->fcr31 = c ? (ctx->fcr31 | 0x800000u) : (ctx->fcr31 & ~0x800000u);
        Ps2SetGprScalar64(ctx, 1, 0x3FC90FDB);
        const float half = bitsf(0x3FC90FDBu);
        float u;
        if (c)
        {
            u = fadd(half, x);
            Ps2SetGprScalar64(ctx, 7, 1);
        }
        else
        {
            u = fsub(half, x);
            Ps2SetGprScalar64(ctx, 7, 0);
        }
        ctx->f[12] = u;
        Ps2SetGprScalar64(ctx, 8, static_cast<int64_t>(static_cast<int32_t>(fbits(u))));
        __m128 vf0 = ctx->vu0_vf[0], vf4 = ctx->vu0_vf[4], vf5, vf6 = _mm_castsi128_ps(ctx->r[8]), vf7 = ctx->vu0_vf[7],
               vf8 = ctx->vu0_vf[8];
        Ps2SetGprScalar64(ctx, 8, 0x3BF140);
        std::memcpy(&vf5, table16, 16);
        vf6 = lanes(vf6, _mm_shuffle_ps(vf6, vf6, _MM_SHUFFLE(0, 3, 2, 1)), 8); // vmr32.w
        vf4 = lanes(vf4, vadd(vf0, bc<0>(vf6)), 1);                         // vaddx.x vf4, vf0, vf6x
        vf6 = lanes(vf6, vmul(vf6, vf6), 1);                                // vmul.x vf6, vf6, vf6
        vf4 = lanes(vf4, vmul(vf4, bc<0>(vf0)), 14);                        // vmulx.yzw vf4, vf4, vf0x
        vf8 = vmul(vf5, bc<3>(vf6));                                        // vmulw.xyzw vf8, vf5, vf6w
        vf5 = vsub(vf0, vf0);                                               // vsub.xyzw vf5, vf0, vf0
        vf8 = vmul(vf8, bc<0>(vf6));                                        // vmulx.xyzw vf8, vf8, vf6x
        vf8 = lanes(vf8, vmul(vf8, bc<0>(vf6)), 7);                         // vmulx.xyz
        vf4 = lanes(vf4, vadd(vf4, bc<3>(vf8)), 1);                         // vaddw.x vf4, vf4, vf8w
        vf8 = lanes(vf8, vmul(vf8, bc<0>(vf6)), 3);                         // vmulx.xy
        vf4 = lanes(vf4, vadd(vf4, bc<2>(vf8)), 1);                         // vaddz.x
        vf8 = lanes(vf8, vmul(vf8, bc<0>(vf6)), 1);                         // vmulx.x
        vf4 = lanes(vf4, vadd(vf4, bc<1>(vf8)), 1);                         // vaddy.x
        vf4 = lanes(vf4, vadd(vf4, bc<0>(vf8)), 1);                         // vaddx.x
        vf4 = lanes(vf4, vadd(vf5, bc<0>(vf4)), 3);                         // vaddx.xy vf4, vf5, vf4x
        vf7 = lanes(vf7, vmul(vf4, vf4), 1);                                // vmul.x vf7, vf4, vf4
        vf7 = lanes(vf7, vsub(vf0, bc<0>(vf7)), 8);                         // vsubx.w vf7, vf0, vf7x
        ctx->vu0_q = ps2VuSqrt(ctx->vu0_status, opaque(_mm_cvtss_f32(bc<3>(vf7))));     // vsqrt Q, vf7w (vwaitq)
        vf7 = lanes(vf7, vadd(vf0, _mm_set1_ps(ctx->vu0_q)), 1);            // vaddq.x vf7, vf0, Q
        if (c)
            vf4 = lanes(vf4, vsub(vf5, bc<0>(vf7)), 1); // vsubx.x vf4, vf5, vf7x
        else
            vf4 = lanes(vf4, vadd(vf5, bc<0>(vf7)), 1); // vaddx.x vf4, vf5, vf7x
        ctx->vu0_vf[4] = vf4;
        ctx->vu0_vf[5] = vf5;
        ctx->vu0_vf[6] = vf6;
        ctx->vu0_vf[7] = vf7;
        ctx->vu0_vf[8] = vf8;
        ctx->r[9] = _mm_castps_si128(vf4); // qmfc2.ni t1, vf4
        ctx->f[12] = _mm_cvtss_f32(vf4);   // mtc1 t1, f12
        ctx->f[0] = ctx->f[12];            // mov.s f0, f12 (the jr's delay slot)
    }

    // ---- func_00107360 (n a0, n_l a1, list a2; asm, frame 0x190): one link's segment pushed out of the body volumes ----
    // The body runs the asm on a copy of the frame (SegFrame: [sp - 0x10, sp + 0x190), the thunk 0x101E28's ra word
    // below it), so the frame ends byte for byte as the original leaves it (C4); the caller wrote the prologue's saves
    // into it and copies it back. Every float op is the recompiled code's (FPU_*_S, ps2FpuDivide / Sqrt, PS2_V*,
    // ps2VuSqrt): no declines. The callees run inline: the thunk + capVu0Length (two calls; ra = the return site into
    // the frame's -0x10 doubleword), sceVu0ApplyMatrix (one call). Precondition (the caller's checks): n_l and n are not
    // the frame's A / B (the beq sp, s6 / fp, s7 copies always run).
    // A copy of a frame [sp - B, sp + N) (below sp: the callees' dead frames, the thunk 0x101E28's sd ra at -0x10);
    // o from sp.
    template <int N, int B = 0x10>
    struct FrameImage
    {
        static constexpr int kBelow = B, kSize = N + B;
        alignas(16) uint8_t b[N + B];
        float lf(int o) const
        {
            float f;
            std::memcpy(&f, b + B + o, 4);
            return f;
        }
        void sf(int o, float f) { std::memcpy(b + B + o, &f, 4); }
        __m128 lq(int o) const
        {
            __m128 v;
            std::memcpy(&v, b + B + o, 16);
            return v;
        }
        void sq(int o, __m128 v) { std::memcpy(b + B + o, &v, 16); }
        void sw(int o, uint32_t w) { std::memcpy(b + B + o, &w, 4); }
        void sd(int o, uint64_t d) { std::memcpy(b + B + o, &d, 8); }
        uint8_t *at(int o) { return b + B + o; }
    };
    using SegFrame = FrameImage<0x190>;
    struct SegVolume
    {
        uint32_t type;           // +0x00 (0: a sphere)
        float c[3], r, h;        // +0x90 / +0x94 / +0x98 (the sphere's centre), +0xB0 radius, +0xB4 height (a capsule)
        __m128 toLocal[4];       // the quadwords at (v + 0x50) & ~0xF (a capsule's)
        __m128 toWorld[4];       // the quadwords at (v + 0x10) & ~0xF
    };
    struct SegResult
    {
        bool writeBack = false; // the end's copies into n_l / n (not on the early returns)
        int calls = 0, loops = 0;
    };
    // capVu0Length on v (vmul.xyz, vaddy.x, vaddz.x, vsqrt Q, vaddq.x vf0): f0
    KM_NATIVE_INLINE float segLength(__m128 vf0, __m128 v)
    {
        __m128 s = lanes(v, vmul(v, v), 7);
        s = lanes(s, vadd(s, bc<1>(s)), 1);
        s = lanes(s, vadd(s, bc<2>(s)), 1);
        uint16_t status = 0;
        const float q = ps2VuSqrt(status, _mm_cvtss_f32(s));
        return _mm_cvtss_f32(vadd(vf0, _mm_set1_ps(q)));
    }
    // sceVu0ApplyMatrix (vmulax, vmadday, vmaddaz, vmaddw)
    KM_NATIVE_INLINE __m128 segApply(const __m128 *m, __m128 b)
    {
        __m128 acc = vmul(m[0], bc<0>(b));
        acc = vmadd(acc, m[1], bc<1>(b));
        acc = vmadd(acc, m[2], bc<2>(b));
        return vmadd(acc, m[3], bc<3>(b));
    }
    // From 0x1073C8 (after the prologue and the four sqc2 vf0; list != 0): nl / n = the nodes' x, y, z words (lwc1).
    // spGuest = the frame's guest address (the sw at +0xB0 keeps sp + 0x40 there).
    inline void segmentBody(SegFrame &F, uint32_t spGuest, __m128 vf0, const float nl[3], const float n[3], int32_t count,
                            const SegVolume *vols, SegResult &res)
    {
        uint32_t fcr = 0; // fcr31's flags (not lasting)
        const float one = bitsf(0x3F800000u), zero = bitsf(0u);
        auto thunk = [&](int o, uint32_t ra) -> float {
            F.sd(-0x10, ra); // the thunk's sd ra, 0(sp)
            res.calls += 2;
            return segLength(vf0, F.lq(o));
        };
        auto apply = [&](const __m128 *m) { // ApplyMatrix(sp + 0xA0, m, sp + 0xA0)
            F.sq(0xA0, segApply(m, F.lq(0xA0)));
            res.calls += 1;
        };
        float f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f20, f21, f22, f23, f24, f25;
        F.sf(0x00, nl[0]), F.sf(0x04, nl[1]), F.sf(0x08, nl[2]);
        F.sf(0x10, n[0]), F.sf(0x14, n[1]), F.sf(0x18, n[2]);
        F.sq(0x50, vf0);
        {
            const __m128 b = F.lq(0x10), a = F.lq(0x00);
            F.sq(0x50, lanes(b, vsub(b, a), 7)); // vsub.xyz
        }
        F.sq(0x40, F.lq(0x50));
        f1 = F.lf(0x00), f0 = F.lf(0x10), f3 = F.lf(0x14);
        f0 = fsub(f0, f1);
        f2 = F.lf(0x04), f4 = F.lf(0x18), f1 = F.lf(0x08);
        f3 = fsub(f3, f2);
        f5 = zero;
        f4 = fsub(f4, f1);
        F.sf(0x20, f0), F.sf(0x24, f3), F.sf(0x28, f4);
        if (FPU_C_EQ_S(f0, f5) && FPU_C_EQ_S(f3, f5) && FPU_C_EQ_S(f4, f5))
            F.sf(0x24, one);
        F.sq(0x50, vf0);
        f0 = thunk(0x20, 0x10749Cu);
        f6 = zero;
        f4 = F.lf(0x20);
        if (FPU_C_OLT_S(f6, f0))
        {
            f1 = ps2FpuDivide(fcr, one, f0);
            f3 = F.lf(0x24), f2 = F.lf(0x28), f0 = F.lf(0x2C);
            F.sf(0x5C, f0);
            f2 = fmul(f2, f1), f4 = fmul(f4, f1), f3 = fmul(f3, f1);
            F.sf(0x58, f2), F.sf(0x50, f4), F.sf(0x54, f3);
        }
        F.sq(0x40, F.lq(0x50));
        f1 = F.lf(0x20), f0 = F.lf(0x24);
        f1 = fmul(f1, f1);
        f2 = F.lf(0x28);
        f0 = fmul(f0, f0);
        f5 = F.lf(0x40);
        f2 = fmul(f2, f2);
        f3 = F.lf(0x44), f4 = F.lf(0x48);
        f1 = fadd(f1, f0);
        F.sf(0x30, f5), F.sf(0x34, f3), F.sf(0x38, f4);
        f23 = fadd(f1, f2);
        f0 = ps2FpuSqrt(fcr, f23);
        if (FPU_C_EQ_S(f0, f6))
            return; // a zero-length link: the epilogue (no copies back)
        f2 = one;
        f25 = ps2FpuDivide(fcr, f2, f23);
        res.writeBack = true;
        if (count == 0)
            return;
        f24 = f6;
        F.sw(0xB0, spGuest + 0x40u); // sw v0 (sp + 0x40), 0xB0(sp): read back before the capsule's first return trip
        f22 = f2;
        for (int32_t k = 0; k < count; ++k)
        {
            if (k)
                res.loops += 1; // the bnel's back-edge
            const SegVolume &v = vols[k];
            if (v.type == 0u)
            {
                // a sphere
                F.sq(0x40, vf0);
                f6 = v.c[0], f4 = v.c[1], f7 = F.lf(0x00), f8 = F.lf(0x04);
                f2 = fsub(f6, f7);
                f5 = v.c[2];
                f4 = fsub(f4, f8);
                f11 = F.lf(0x08), f0 = F.lf(0x20), f1 = F.lf(0x24);
                f5 = fsub(f5, f11);
                f9 = fmul(f2, f0);
                f3 = F.lf(0x28);
                f4 = fmul(f4, f1);
                f0 = v.r;
                f5 = fmul(f5, f3);
                f2 = F.lf(0x30);
                f10 = fmul(f0, f0);
                f1 = F.lf(0x34);
                f9 = fadd(f9, f4);
                f3 = F.lf(0x38);
                f9 = fadd(f9, f5);
                f0 = fmul(f9, f25);
                f2 = fmul(f2, f0), f1 = fmul(f1, f0), f3 = fmul(f3, f0);
                f2 = fadd(f2, f7), f1 = fadd(f1, f8), f3 = fadd(f3, f11);
                f2 = fsub(f2, f6);
                F.sf(0x40, f2);
                f2 = fmul(f2, f2);
                f0 = v.c[1];
                f1 = fsub(f1, f0);
                F.sf(0x44, f1);
                f1 = fmul(f1, f1);
                f0 = v.c[2];
                f3 = fsub(f3, f0);
                f2 = fadd(f2, f1);
                f1 = fmul(f3, f3);
                f20 = fadd(f2, f1);
                F.sf(0x48, f3);
                if (FPU_C_OLE_S(f10, f20))
                    continue;
                f5 = v.c[0], f1 = v.c[1];
                f0 = fsub(f5, f7);
                f2 = v.c[2];
                f3 = fsub(f1, f8);
                f7 = F.lf(0x10);
                f4 = fsub(f2, f11);
                f6 = F.lf(0x14);
                f0 = fmul(f0, f0);
                f8 = F.lf(0x18);
                f3 = fmul(f3, f3);
                f5 = fsub(f5, f7);
                f1 = fsub(f1, f6);
                f0 = fadd(f0, f3);
                f4 = fmul(f4, f4);
                f2 = fsub(f2, f8);
                f5 = fmul(f5, f5);
                f1 = fmul(f1, f1);
                f0 = fadd(f0, f4);
                f2 = fmul(f2, f2);
                f5 = fadd(f5, f1);
                const bool aOut = FPU_C_OLT_S(f10, f0);
                f5 = fadd(f5, f2);
                if (aOut && FPU_C_OLT_S(f10, f5)) // both ends outside: only the segment's middle can be inside
                {
                    if (FPU_C_OLT_S(f9, f24) || FPU_C_OLE_S(f23, f9))
                        continue;
                }
                f0 = ps2FpuSqrt(fcr, f20);
                f3 = zero;
                f1 = F.lf(0x40), f2 = v.r;
                f20 = fsub(f2, f0);
                if (FPU_C_EQ_S(f1, f3))
                {
                    f0 = F.lf(0x44);
                    if (FPU_C_EQ_S(f0, f3))
                    {
                        f0 = F.lf(0x48);
                        if (FPU_C_EQ_S(f0, f3))
                            F.sf(0x44, f22);
                    }
                }
                F.sq(0x60, vf0);
                f0 = thunk(0x40, 0x107748u);
                f3 = F.lf(0x40);
                if (FPU_C_OLT_S(f24, f0))
                {
                    f2 = ps2FpuDivide(fcr, f22, f0);
                    f4 = F.lf(0x44), f1 = F.lf(0x48), f0 = F.lf(0x4C);
                    F.sf(0x6C, f0);
                    f1 = fmul(f1, f2), f3 = fmul(f3, f2), f4 = fmul(f4, f2);
                    F.sf(0x68, f1), F.sf(0x60, f3), F.sf(0x64, f4);
                }
                F.sq(0x50, F.lq(0x60));
                f6 = F.lf(0x50), f7 = F.lf(0x54), f8 = F.lf(0x58);
                f6 = fmul(f6, f20), f7 = fmul(f7, f20);
                f3 = F.lf(0x00);
                f8 = fmul(f8, f20);
                f4 = F.lf(0x04), f5 = F.lf(0x08);
                f3 = fadd(f3, f6);
                f2 = F.lf(0x10);
                f4 = fadd(f4, f7);
                f1 = F.lf(0x14);
                f5 = fadd(f5, f8);
                f0 = F.lf(0x18);
                f2 = fadd(f2, f6), f1 = fadd(f1, f7);
                F.sf(0x00, f3);
                f0 = fadd(f0, f8);
                F.sf(0x04, f4), F.sf(0x08, f5), F.sf(0x10, f2), F.sf(0x14, f1), F.sf(0x18, f0);
                F.sf(0x40, f6), F.sf(0x44, f7), F.sf(0x48, f8);
                continue;
            }
            // a capsule, in its own frame
            F.sq(0x40, vf0), F.sq(0x50, vf0), F.sq(0x60, vf0), F.sq(0x70, vf0), F.sq(0x80, vf0);
            F.sq(0xA0, F.lq(0x00));
            apply(v.toLocal);
            F.sq(0x90, F.lq(0xA0));
            f0 = F.lf(0x90), f1 = F.lf(0x94), f2 = F.lf(0x98);
            F.sf(0x40, f0), F.sf(0x44, f1), F.sf(0x48, f2);
            F.sq(0xA0, F.lq(0x10));
            apply(v.toLocal);
            F.sq(0x90, F.lq(0xA0));
            f0 = F.lf(0x90), f5 = F.lf(0x98), f6 = F.lf(0x40);
            f10 = fmul(f0, f0);
            f1 = F.lf(0x48);
            f9 = fmul(f5, f5);
            f7 = F.lf(0x94);
            f3 = fsub(f0, f6);
            f4 = F.lf(0x44);
            f2 = fsub(f5, f1);
            F.sf(0x50, f0);
            f8 = fmul(f6, f6);
            f4 = fsub(f7, f4);
            F.sf(0x60, f3);
            f0 = fmul(f1, f1);
            F.sf(0x68, f2), F.sf(0x70, f3);
            f6 = FPU_NEG_S(f6);
            F.sf(0x78, f2);
            f1 = FPU_NEG_S(f1);
            F.sf(0x54, f7);
            f8 = fadd(f8, f0);
            F.sf(0x58, f5);
            f6 = fmul(f6, f3);
            F.sf(0x74, f4);
            f1 = fmul(f1, f2);
            F.sw(0x64, 0u);
            f3 = fmul(f3, f3), f2 = fmul(f2, f2);
            f0 = v.r;
            f10 = fadd(f10, f9);
            f6 = fadd(f6, f1);
            f0 = fmul(f0, f0);
            const bool aOut = FPU_C_OLT_S(f0, f8);
            f3 = fadd(f3, f2);
            if (aOut && FPU_C_OLT_S(f0, f10)) // both ends outside the radius
            {
                if (FPU_C_OLT_S(f6, f24) || FPU_C_OLE_S(f3, f6))
                    continue;
            }
            f0 = F.lf(0x60);
            f20 = ps2FpuDivide(fcr, f6, f3);
            f1 = zero;
            {
                const bool x0 = FPU_C_EQ_S(f0, f1);
                f0 = F.lf(0x68);
                if (x0 && FPU_C_EQ_S(f0, f1))
                    F.sf(0x60, f22);
            }
            F.sq(0xA0, vf0);
            f21 = zero;
            f0 = thunk(0x70, 0x107988u);
            f3 = F.lf(0x70);
            if (FPU_C_OLT_S(f21, f0))
            {
                f2 = ps2FpuDivide(fcr, f22, f0);
                f4 = F.lf(0x74), f1 = F.lf(0x78), f0 = F.lf(0x7C);
                F.sf(0xAC, f0);
                f1 = fmul(f1, f2), f3 = fmul(f3, f2), f4 = fmul(f4, f2);
                F.sf(0xA8, f1), F.sf(0xA0, f3), F.sf(0xA4, f4);
            }
            F.sq(0x90, F.lq(0xA0));
            f8 = F.lf(0x94), f6 = F.lf(0x90), f7 = F.lf(0x98);
            f4 = fmul(f8, f20);
            f2 = F.lf(0x44);
            f3 = fmul(f6, f20), f5 = fmul(f7, f20);
            f0 = F.lf(0x40);
            f4 = fadd(f4, f2);
            f1 = F.lf(0x48);
            f3 = fadd(f3, f0);
            F.sf(0x70, f6);
            f5 = fadd(f5, f1);
            F.sf(0x74, f8);
            const bool below = FPU_C_OLT_S(f4, f21);
            F.sf(0x78, f7), F.sf(0x80, f3), F.sf(0x84, f4), F.sf(0x88, f5);
            if (below)
                continue;
            f0 = v.h;
            if (FPU_C_OLT_S(f0, f4))
                continue;
            F.sf(0x84, f21);
            f2 = fmul(f3, f3), f1 = fmul(f5, f5);
            f4 = v.r;
            f20 = fadd(f2, f1);
            f0 = fmul(f4, f4);
            if (FPU_C_OLE_S(f0, f20))
                continue;
            f0 = ps2FpuSqrt(fcr, f20);
            {
                const bool x0 = FPU_C_EQ_S(f3, f21);
                f20 = fsub(f4, f0);
                if (x0 && FPU_C_EQ_S(f5, f21))
                    continue;
            }
            F.sq(0xA0, vf0);
            f0 = thunk(0x80, 0x107A9Cu);
            f3 = F.lf(0x80);
            if (FPU_C_OLT_S(f21, f0))
            {
                f2 = ps2FpuDivide(fcr, f22, f0);
                f4 = F.lf(0x84), f1 = F.lf(0x88), f0 = F.lf(0x8C);
                F.sf(0xAC, f0);
                f1 = fmul(f1, f2), f3 = fmul(f3, f2), f4 = fmul(f4, f2);
                F.sf(0xA8, f1), F.sf(0xA0, f3), F.sf(0xA4, f4);
            }
            F.sq(0x90, F.lq(0xA0));
            f6 = F.lf(0x90), f7 = F.lf(0x94), f8 = F.lf(0x98);
            f6 = fmul(f6, f20), f7 = fmul(f7, f20);
            f3 = F.lf(0x40);
            f8 = fmul(f8, f20);
            f4 = F.lf(0x44), f5 = F.lf(0x48);
            f3 = fadd(f3, f6);
            f2 = F.lf(0x50);
            f4 = fadd(f4, f7);
            f1 = F.lf(0x54);
            f5 = fadd(f5, f8);
            f0 = F.lf(0x58);
            f2 = fadd(f2, f6), f1 = fadd(f1, f7);
            F.sf(0x40, f3);
            f0 = fadd(f0, f8);
            F.sf(0x44, f4), F.sf(0x48, f5), F.sf(0x50, f2), F.sf(0x54, f1), F.sf(0x58, f0);
            F.sf(0x80, f6), F.sf(0x84, f7), F.sf(0x88, f8);
            F.sq(0xA0, F.lq(0x40)); // lw v0, 0xB0(sp) (= sp + 0x40); lqc2 vf4, 0(v0)
            apply(v.toWorld);
            F.sq(0x90, F.lq(0xA0));
            F.sf(0x00, F.lf(0x90)), F.sf(0x04, F.lf(0x94)), F.sf(0x08, F.lf(0x98));
            F.sq(0xA0, F.lq(0x50));
            apply(v.toWorld);
            F.sq(0x90, F.lq(0xA0));
            F.sf(0x10, F.lf(0x90)), F.sf(0x14, F.lf(0x94)), F.sf(0x18, F.lf(0x98));
        }
        (void)f11, (void)f21;
    }

    // ---- func_00106218's callees, exact (the runtime's ops; their generated code's lanes) ------------------------------
    KM_NATIVE_INLINE __m128 yzx(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); }
    KM_NATIVE_INLINE __m128 zxy(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); }
    // sceVu0OuterProduct 0x30A328 (a0 = a1 x a2): vf6.xyz = vopmsub(vopmula(a.yzx b.zxy), b.yzx a.zxy), vf6.w -= vf6.w
    // (vf6 = the register as it came). Returns vf6 (the sqc2). PS2_VSUB(x, x) is +0 for every bit pattern (checked Dec
    // 1: all 512 sign / exponent pairs at four mantissas and 10M random words), so the result's w is +0 whatever vf6 was.
    KM_NATIVE_INLINE __m128 outerExact(__m128 a, __m128 b, __m128 vf6)
    {
        const __m128 acc = vmul(yzx(a), zxy(b));
        vf6 = lanes(vf6, vmsub(acc, yzx(b), zxy(a)), 7);
        return lanes(vf6, vsub(vf6, vf6), 8);
    }
    // capVu0LengthSq 0x1F7E28: f0 = (v.x^2 + v.y^2) + v.z^2 (vmul.xyz, vaddy.x, vaddz.x)
    KM_NATIVE_INLINE float lengthSqExact(__m128 v)
    {
        __m128 s = lanes(v, vmul(v, v), 7);
        s = lanes(s, vadd(s, bc<1>(s)), 1);
        s = lanes(s, vadd(s, bc<2>(s)), 1);
        return _mm_cvtss_f32(s);
    }
    // MtxInverse 0x147568 on a byte image: det from the words at w[0x00 .. 0x28] (a1's, the FPU), the rows from the
    // quadwords at q (a1 & ~0xF, the VU; q[0x30] row 3), the result's four quadwords into out (a0 & ~0xF). The words and
    // quadwords differ when a1 isn't 16-aligned (the cloth's records: a1 = 8 mod 16), as in the original.
    inline void mtxInverseExact(const uint8_t *w, const uint8_t *q, uint8_t *out, __m128 vf0)
    {
        auto W = [w](int o) {
            float f;
            std::memcpy(&f, w + o, 4);
            return f;
        };
        auto Q = [q](int o) {
            __m128 v;
            std::memcpy(&v, q + o, 16);
            return v;
        };
        float f8 = W(0x10), f10 = W(0x24), f5 = W(0x00), f4 = W(0x14);
        float f3 = fmul(f8, f10);
        float f1 = W(0x08);
        float f0 = fmul(f5, f4);
        const float f9 = W(0x28), f7 = W(0x20);
        f4 = fmul(f1, f4);
        float f2 = W(0x04);
        f3 = fmul(f3, f1);
        f0 = fmul(f0, f9);
        const float f6 = W(0x18);
        f1 = fmul(f7, f2);
        f4 = fmul(f4, f7);
        f0 = fadd(f0, f3);
        f1 = fmul(f1, f6);
        f2 = fmul(f2, f8);
        f5 = fmul(f5, f6);
        f0 = fadd(f0, f1);
        f2 = fmul(f2, f9);
        f5 = fmul(f5, f10);
        f0 = fsub(f0, f4);
        f0 = fsub(f0, f2);
        f0 = fsub(f0, f5);
        __m128 r[4];
        if (FPU_C_EQ_S(f0, bitsf(0u)))
        {
            // vmove vf4, vf0; vmr32 x3; sqc2 vf4 +0x30, vf5 +0x20, vf6 +0x10, vf7 +0x00
            const auto mr32 = [](__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 3, 2, 1)); };
            r[3] = vf0;
            r[2] = mr32(r[3]);
            r[1] = mr32(r[2]);
            r[0] = mr32(r[1]);
        }
        else
        {
            uint16_t status = 0;
            const float qd = ps2VuDivide(status, _mm_cvtss_f32(bc<3>(vf0)), f0);
            __m128 vf4 = Q(0x00), vf5 = Q(0x10), vf6 = Q(0x20), vf7 = _mm_setzero_ps(), vf8 = vf7, vf9 = vf7;
            vf7 = lanes(vf7, vmsub(vmul(yzx(vf5), zxy(vf6)), yzx(vf6), zxy(vf5)), 7);
            vf8 = lanes(vf8, vmsub(vmul(yzx(vf6), zxy(vf4)), yzx(vf4), zxy(vf6)), 7);
            vf9 = lanes(vf9, vmsub(vmul(yzx(vf4), zxy(vf5)), yzx(vf5), zxy(vf4)), 7);
            __m128 vf10 = Q(0x30);
            const __m128 qq = _mm_set1_ps(qd);
            vf4 = lanes(vf4, vmul(vf7, qq), 7);
            vf5 = lanes(vf5, vmul(vf8, qq), 7);
            vf6 = lanes(vf6, vmul(vf9, qq), 7);
            vf7 = lanes(vf7, vmul(vf4, vf10), 7);
            vf8 = lanes(vf8, vmul(vf5, vf10), 7);
            vf9 = lanes(vf9, vmul(vf6, vf10), 7);
            vf7 = lanes(vf7, vadd(vf7, bc<2>(vf7)), 1);
            vf8 = lanes(vf8, vadd(vf8, bc<2>(vf8)), 1);
            vf9 = lanes(vf9, vadd(vf9, bc<2>(vf9)), 1);
            vf10 = lanes(vf10, vsub(vf0, bc<3>(vf0)), 8);
            vf7 = lanes(vf7, vadd(vf7, bc<1>(vf7)), 1);
            vf8 = lanes(vf8, vadd(vf8, bc<1>(vf8)), 1);
            vf9 = lanes(vf9, vadd(vf9, bc<1>(vf9)), 1);
            vf4 = lanes(vf4, vsub(vf10, bc<0>(vf7)), 8);
            vf5 = lanes(vf5, vsub(vf10, bc<0>(vf8)), 8);
            vf6 = lanes(vf6, vsub(vf10, bc<0>(vf9)), 8);
            // qmfc2 + pextlw / pextuw / pcpyld / pcpyud: row k = (vf4[k], vf5[k], vf6[k], vf0[k])
            alignas(16) uint32_t a[4][4];
            std::memcpy(a[0], &vf4, 16), std::memcpy(a[1], &vf5, 16), std::memcpy(a[2], &vf6, 16), std::memcpy(a[3], &vf0, 16);
            for (int k = 0; k < 4; ++k)
            {
                const uint32_t row[4] = {a[0][k], a[1][k], a[2][k], a[3][k]};
                std::memcpy(&r[k], row, 16);
            }
        }
        for (int k = 0; k < 4; ++k)
            std::memcpy(out + 16 * k, &r[k], 16);
    }

    // ---- func_00106218 (self a0, desc a1, count a2; asm, frame 0x150) -> v0 0x461600 (the list) or 0 ------------------
    // One description entry (0x30 bytes) into its 0xC0-byte record (a byte image of it; recGuest its address), on the
    // frame image F, from 0x1062D0 (one loop turn). The inputs as the original reads them: bound = self +0x2B4 (lbu,
    // twice: sw to +0x60 each time), the two parts' matrices (obj +0x80, & ~0xF; obj 0 when the part byte >= bound), the
    // desc's quadwords at +0x10 / +0x20 (& ~0xF), scale = self +0x114 (a sphere's). Calls: 2 (the ApplyMatrix pair), 12
    // for a capsule (+ capVu0LengthSq, OuterProduct x2, the thunk x3 (two each), MtxInverse); sqrtf 0x3A2440 never runs
    // (c.eq.s f0, f0 on ps2FpuSqrt's result: always true, the compare keys of equal bits).
    struct VolDesc
    {
        uint16_t type;
        uint32_t bound;
        float t, r, scale;
        __m128 ends[2];
        __m128 ma[4], mb[4];
    };
    template <class Frame>
    inline void volumeEntry(Frame &F, uint8_t *rec, uint32_t recGuest, uint32_t spGuest, __m128 vf0, const VolDesc &d,
                            int &calls)
    {
        uint32_t fcr = 0;
        const float one = bitsf(0x3F800000u), zero = bitsf(0u);
        auto RS = [rec](int o, float f) { std::memcpy(rec + o, &f, 4); };
        auto RW = [rec](int o, uint32_t v) { std::memcpy(rec + o, &v, 4); };
        auto thunk = [&](int o, uint32_t ra) -> float {
            F.sd(-0x10, ra);
            calls += 2;
            return segLength(vf0, F.lq(o));
        };
        F.sw(0x60, d.bound);
        F.sw(0x60, d.bound);
        F.sq(0x80, d.ends[0]);
        F.sq(0x80, segApply(d.ma, F.lq(0x80)));
        F.sq(0x70, F.lq(0x80));
        F.sf(0x00, F.lf(0x70)), F.sf(0x04, F.lf(0x74)), F.sf(0x08, F.lf(0x78));
        F.sq(0x70, d.ends[1]);
        F.sq(0x70, segApply(d.mb, F.lq(0x70)));
        calls += 2;
        F.sq(0x60, F.lq(0x70));
        {
            const float f1 = F.lf(0x60), f3 = F.lf(0x64), f2 = F.lf(0x68);
            F.sf(0x10, f1), F.sf(0x18, f2), F.sf(0x14, f3);
        }
        if (d.type != 1u)
        {
            // a sphere (type 0, or any type but 1: the beql's fall-through) at the blend t of the two ends
            const float f20 = d.t, f6 = fsub(one, f20);
            float f3 = fmul(F.lf(0x10), f20), f2 = fmul(F.lf(0x00), f6), f4 = fmul(F.lf(0x14), f20), f0 = fmul(F.lf(0x04), f6),
                  f5 = fmul(F.lf(0x18), f20);
            RW(0x00, 0u);
            const float f1 = fmul(F.lf(0x08), f6);
            f3 = fadd(f3, f2), f4 = fadd(f4, f0), f5 = fadd(f5, f1);
            F.sf(0x20, f3), F.sf(0x24, f4), F.sf(0x28, f5);
            RS(0x90, f3), RS(0x94, f4), RS(0x98, f5);
            RS(0xB0, fmul(d.r, d.scale));
            return;
        }
        // a capsule from end A to end B, its frame (three axes) and that frame's inverse
        RW(0x00, 1u);
        RS(0xB0, d.r);
        RS(0x90, F.lf(0x00)), RS(0x94, F.lf(0x04)), RS(0x98, F.lf(0x08));
        RS(0xA0, F.lf(0x10)), RS(0xA4, F.lf(0x14)), RS(0xA8, F.lf(0x18));
        F.sq(0x70, vf0);
        {
            const __m128 a = F.lq(0x00), b = F.lq(0x10);
            F.sq(0x70, lanes(a, vsub(a, b), 7));
        }
        F.sq(0x60, F.lq(0x70));
        RS(0xB4, ps2FpuSqrt(fcr, lengthSqExact(F.lq(0x60)))); // capVu0LengthSq; mov.s f12, f0; sqrt.s f0, f12
        calls += 1;
        F.sq(0x70, vf0);
        {
            const __m128 b = F.lq(0x10), a = F.lq(0x00);
            F.sq(0x70, lanes(b, vsub(b, a), 7));
        }
        F.sq(0x60, F.lq(0x70));
        {
            float f0 = F.lf(0x60);
            const float f2 = F.lf(0x64);
            float f1 = F.lf(0x68);
            F.sf(0x44, f2), F.sf(0x40, f0), F.sf(0x48, f1);
            f0 = FPU_ABS_S(f0);
            F.sf(0x30, f0);
            f1 = FPU_ABS_S(f1);
            F.sf(0x38, f1);
            if (FPU_C_OLT_S(f0, f1))
                F.sf(0x50, one), F.sw(0x54, 0u), F.sw(0x58, 0u);
            else
                F.sw(0x50, 0u), F.sw(0x54, 0u), F.sf(0x58, one); // sw zero +0x50 / +0x54, swc1 1.0 at (+0x98's sp + 0x50) + 8
        }
        __m128 vf6 = d.mb[2]; // the second ApplyMatrix's row 2 (its w reaches OuterProduct's)
        vf6 = outerExact(F.lq(0x40), F.lq(0x50), vf6);
        F.sq(0x30, vf6);
        vf6 = outerExact(F.lq(0x30), F.lq(0x40), vf6);
        F.sq(0x50, vf6);
        calls += 2;
        const uint32_t ras[3] = {0x1065ACu, 0x10661Cu, 0x10668Cu};
        for (int k = 0; k < 3; ++k)
        {
            const int o = 0x30 + 0x10 * k;
            F.sq(0x70, vf0);
            const float f0 = thunk(o, ras[k]);
            if (FPU_C_OLT_S(zero, f0))
            {
                const float f2 = ps2FpuDivide(fcr, one, f0);
                F.sf(0x7C, F.lf(o + 0xC));
                const float f1 = fmul(F.lf(o + 8), f2), f3 = fmul(F.lf(o), f2), f4 = fmul(F.lf(o + 4), f2);
                F.sf(0x78, f1), F.sf(0x70, f3), F.sf(0x74, f4);
            }
            F.sq(0x60, F.lq(0x70));
            F.sf(o, F.lf(0x60)), F.sf(o + 4, F.lf(0x64)), F.sf(o + 8, F.lf(0x68));
        }
        RS(0x10, F.lf(0x30)), RS(0x14, F.lf(0x34)), RS(0x18, F.lf(0x38));
        RS(0x20, F.lf(0x40)), RS(0x24, F.lf(0x44)), RS(0x28, F.lf(0x48));
        RS(0x30, F.lf(0x50)), RS(0x34, F.lf(0x54)), RS(0x38, F.lf(0x58));
        RS(0x40, F.lf(0x00)), RS(0x44, F.lf(0x04)), RS(0x48, F.lf(0x08));
        // MtxInverse(rec + 0x50, rec + 0x10)
        const int qIn = static_cast<int>(((recGuest + 0x10u) & ~0xFu) - recGuest),
                  qOut = static_cast<int>(((recGuest + 0x50u) & ~0xFu) - recGuest);
        uint8_t inv[64];
        mtxInverseExact(rec + 0x10, rec + qIn, inv, vf0);
        std::memcpy(rec + qOut, inv, 64);
        calls += 1;
        (void)spGuest;
    }

    // ---- capVu0Atan2 0x1F8180 (y f12, x f13; asm, a leaf) and capVu0Acos 0x1F8140 (f12), exact -----------------------
    // |x| < 1e-5 (0x3727C5AC): |y| < 1e-5 -> 0, else y < 0 ? -pi/2 : pi/2. |y| < 1e-5: x < 0 ? (y < 0 ? -pi : pi) : 0.
    // Else on lane x: Q = (|y| - |x|) / (|y| + |x|) (vadd / vsub, vdiv), z = 0 + Q, a = c0 z + c1 z^3 + ... + c7 z^15 +
    // c8 vf0.w (vmulax, then vmul / vmadda in the asm's order, vmaddw); x < 0: y < 0 ? a - pi : pi - a; else y < 0 ? -a
    // : a. c = the table at 0x42C350 (c0..c7, pi/4). motion_core.h's atan2Body is the same with Exact's declines.
    inline float atan2Exact(float y, float x, const float c[9], __m128 vf0)
    {
        const float zero = bitsf(0u), eps = bitsf(0x3727C5ACu), pi = bitsf(0x40490FDBu);
        const float ax = FPU_ABS_S(x), ay = FPU_ABS_S(y);
        if (FPU_C_OLT_S(ax, eps))
        {
            if (FPU_C_OLT_S(ay, eps))
                return zero;
            return FPU_C_OLT_S(y, zero) ? bitsf(0xBFC90FDBu) : bitsf(0x3FC90FDBu);
        }
        if (FPU_C_OLT_S(ay, eps))
        {
            if (!FPU_C_OLT_S(x, zero))
                return zero;
            return FPU_C_OLT_S(y, zero) ? bitsf(0xC0490FDBu) : pi;
        }
        const __m128 v7a = _mm_set1_ps(ax), v8a = _mm_set1_ps(ay);
        const __m128 v9 = vadd(v7a, v8a), v8b = vsub(v8a, v7a);
        uint16_t status = 0;
        const float q = ps2VuDivide(status, _mm_cvtss_f32(v8b), _mm_cvtss_f32(v9));
        __m128 v7 = vadd(vf0, _mm_set1_ps(q));
        const __m128 v8 = vmul(v7, v7);
        __m128 acc = vmul(v7, _mm_set1_ps(c[0]));
        for (int k = 1; k < 8; ++k)
        {
            v7 = vmul(v7, v8);
            acc = vmadd(acc, v7, _mm_set1_ps(c[k]));
        }
        float a = _mm_cvtss_f32(vmadd(acc, _mm_set1_ps(c[8]), bc<3>(vf0)));
        if (FPU_C_OLT_S(x, zero))
            return FPU_C_OLT_S(y, zero) ? fsub(a, pi) : fsub(pi, a);
        if (FPU_C_OLT_S(y, zero))
            a = FPU_NEG_S(a);
        return a;
    }
    // capVu0Acos: x = f12; f12 = sqrt.s(1 - x x); atan2(f12, x)
    inline float acosExact(float v, const float c[9], __m128 vf0)
    {
        uint32_t fcr = 0;
        const float s = ps2FpuSqrt(fcr, fsub(bitsf(0x3F800000u), fmul(v, v)));
        return atan2Exact(s, v, c, vf0);
    }
}
