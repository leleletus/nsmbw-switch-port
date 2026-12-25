#include "runtime/nwii_env.h"
#include "runtime/gx/tev_shader_gen.h"
#include <sstream>
#include <cstdlib>
#include <cstdio>
#include <string>

namespace nwii::runtime::gx {

// Lighting functions of the vertex shader (both vertex shaders use the same
// text, so the colour channels compile the same way).
static const char *const kVsLighting = R"(
// One light's attenuation x diffuse term (Dolphin LightingShaderGen).
float light_term(int i, int attnfunc, int diffusefunc, vec3 pos, vec3 _normal) {
    vec3 ldir; float attn;
    if (attnfunc == 3) { // spot
        ldir = uLightPos[i].xyz - pos;
        float dist2 = dot(ldir, ldir);
        float dist = sqrt(dist2);
        ldir = ldir / dist;
        attn = max(0.0, dot(ldir, uLightDir[i].xyz));
        attn = max(0.0, uLightCosAtt[i].x + uLightCosAtt[i].y * attn +
                        uLightCosAtt[i].z * attn * attn) /
               dot(uLightDistAtt[i].xyz, vec3(1.0, dist, dist2));
    } else if (attnfunc == 1) { // specular
        ldir = normalize(uLightPos[i].xyz - pos);
        attn = (dot(_normal, ldir) >= 0.0)
                   ? max(0.0, dot(_normal, uLightDir[i].xyz)) : 0.0;
        vec3 cosAttn = uLightCosAtt[i].xyz;
        vec3 distAttn = (diffusefunc == 0) ? uLightDistAtt[i].xyz
                                           : normalize(uLightDistAtt[i].xyz);
        attn = max(0.0, dot(cosAttn, vec3(1.0, attn, attn * attn))) /
               dot(distAttn, vec3(1.0, attn, attn * attn));
    } else { // none / directional
        ldir = uLightPos[i].xyz - pos;
        ldir = (length(ldir) == 0.0) ? _normal : normalize(ldir);
        attn = 1.0;
    }
    if (diffusefunc == 0) return attn;
    float d = dot(ldir, _normal);
    return attn * ((diffusefunc == 1) ? d : max(0.0, d));
}

// GX colour channel in Dolphin's integer form: material (register or
// vertex) times the clamped light accumulator (ambient + lights). The colour
// and the alpha channel each use their own control word: lit flag, sources,
// light mask, attenuation and diffuse functions.
vec4 dolphin_chan(int chan, vec3 pos, vec3 nrm, vec4 vcol) {
    int ctrl = uChanCtrl[chan];
    int actrl = uChanCtrl[chan + 2];
    ivec4 vc = ivec4(round(vcol * 255.0));
    ivec4 matreg = ivec4(round(uMatColor[chan] * 255.0));
    ivec4 ambreg = ivec4(round(uAmbColor[chan] * 255.0));
    bool lit = (ctrl & 2) != 0, alit = (actrl & 2) != 0;
    ivec4 mat = ivec4(((ctrl & 1) != 0) ? vc.rgb : matreg.rgb,
                      ((actrl & 1) != 0) ? vc.a : matreg.a);
    ivec4 lacc = ivec4(lit ? (((ctrl & 0x40) != 0) ? vc.rgb : ambreg.rgb) : ivec3(255),
                       alit ? (((actrl & 0x40) != 0) ? vc.a : ambreg.a) : 255);
    if (lit || alit) {
        vec3 _normal = normalize(nrm);
        if (lit) {
            int mask = ((ctrl >> 2) & 0xF) | (((ctrl >> 11) & 0xF) << 4);
            int df = (ctrl >> 7) & 3, af = (ctrl >> 9) & 3;
            for (int i = 0; i < 8; ++i)
                if ((mask & (1 << i)) != 0)
                    lacc.rgb += ivec3(round(light_term(i, af, df, pos, _normal) *
                                            (uLightCol[i].rgb * 255.0)));
        }
        if (alit) {
            int mask = ((actrl >> 2) & 0xF) | (((actrl >> 11) & 0xF) << 4);
            int df = (actrl >> 7) & 3, af = (actrl >> 9) & 3;
            for (int i = 0; i < 8; ++i)
                if ((mask & (1 << i)) != 0)
                    lacc.a += int(round(light_term(i, af, df, pos, _normal) *
                                        (uLightCol[i].a * 255.0)));
        }
    }
    lacc = clamp(lacc, 0, 255);
    return vec4((mat * (lacc + (lacc >> 7))) >> 8) / 255.0;
}
)";

// ---- R11 GPU XF (NWII_GPU_XF): vertex shader that transforms on the GPU ------
// The vertex data is pulled from a buffer texture (renderer_gl.cpp, xf::):
// gl_VertexID = (draw slot << 16) | vertex of the draw; the draw's entry gives
// where its vertices are, their layout, its position/normal matrix and its
// texgen record. A "CPU" draw carries the r9 BatchVertex (already transformed,
// texcoords already generated) and is passed through; any other draw carries
// raw attributes and is transformed here with exactly the CPU arithmetic of
// EmitVertexFast/EmitPos4/TexGen4: the same IEEE single operations in the same
// order, no fused multiply-add (`precise`; variant 1 also hides each product
// behind an integer op so no compiler can fuse it), and a correctly rounded
// division and square root (div_rn/sqrt_rn), so the values are the same bits.
// Everything after (projection, colour channels, varyings) is the text of the
// classic vertex shader.
static const char *const kXfPull = R"(
uniform usamplerBuffer uXW;
uniform usamplerBuffer uXQ;
uniform int uXDraw;
uniform uint uXZero;
float xw(int i) { return uintBitsToFloat(texelFetch(uXW, i).x); }
vec4 xq(int i) { return uintBitsToFloat(texelFetch(uXQ, i)); }
#if XF_OPAQUE
float xo(float x) { return uintBitsToFloat(floatBitsToUint(x) ^ uXZero); }
#define XM(a, b) xo((a) * (b))
#else
#define XM(a, b) ((a) * (b))
#endif
// Neighbours of a finite nonzero float (toward +inf / -inf).
float xup(float x) { uint u = floatBitsToUint(x); return uintBitsToFloat(x > 0.0 ? u + 1u : u - 1u); }
float xdn(float x) { uint u = floatBitsToUint(x); return uintBitsToFloat(x > 0.0 ? u - 1u : u + 1u); }
// a / b rounded to nearest even, as the CPU divides. Done on mantissas in
// [0.5, 1) (frexp/ldexp only move the exponent: exact for any normal
// quotient), so no remainder below can underflow into the GPU's flushed
// subnormals. A faithful quotient q (one fma correction of the hardware's)
// brackets a/b in (lo, hi) = (q, next) or (previous, q); a/b lies above
// their midpoint iff a - b*lo (exact for a faithful lo) is beyond
// b*(hi-lo)/2 (exact: a power-of-two scaling). a/b is never exactly a
// midpoint (it would need more than 24 significant bits).
float div_core(float a, float b) {
    precise float q = a / b;
    precise float r = fma(-q, b, a);
    q = fma(r, 1.0 / b, q);
    r = fma(-q, b, a);
    if (r == 0.0) return q;
    bool above = (r > 0.0) == (b > 0.0);
    precise float lo = above ? q : xdn(q);
    precise float hi = above ? xup(q) : q;
    precise float rl = fma(-lo, b, a);
    precise float h = (b * (hi - lo)) * 0.5;
    return ((b > 0.0) ? (rl > h) : (rl < h)) ? hi : lo;
}
float div_rn(float a, float b) {
    precise float q = a / b;
    if (a == 0.0 || b == 0.0 || isinf(a) || isinf(b) || isinf(q) || isnan(q)) return q;
    int ea, eb;
    float ma = frexp(a, ea);
    float mb = frexp(b, eb);
    return ldexp(div_core(ma, mb), ea - eb);
}
// sqrt(x) rounded to nearest even, on a mantissa in [0.5, 2) (even exponent
// moved out, exact). Faithful y brackets sqrt(x) in (lo, hi); it lies above
// the midpoint m iff x > m*m = lo*hi + (hi-lo)^2/4, and since x - lo*hi is a
// multiple of ulp(lo)^2 (or zero), that is iff x - lo*hi > 0 (sign exact
// through the fma).
float sqrt_core(float x) {
    precise float y = sqrt(x);
    precise float r = fma(-y, y, x);
    y = fma(r, 0.5 * inversesqrt(x), y);
    r = fma(-y, y, x);
    if (r == 0.0) return y;
    precise float lo = r > 0.0 ? y : xdn(y);
    precise float hi = r > 0.0 ? xup(y) : y;
    precise float t = fma(-lo, hi, x);
    return t > 0.0 ? hi : lo;
}
float sqrt_rn(float x) {
    if (!(x > 0.0) || isinf(x)) return sqrt(x);
    int e;
    float m = frexp(x, e);
    if ((e & 1) != 0) {
        m *= 2.0;
        e -= 1;
    }
    return ldexp(sqrt_core(m), e / 2);
}
// One texgen (TexGenFast): cf = coord flags (row 0-4, stq 5, abc1 6, matrix 7,
// post 8, post-normalise 9, has post matrix 11), hasM: this vertex's texture
// matrix exists (else identity), tm/pm the palette rows of its texture and
// post matrix, rp/rn the raw position/normal, tb/tmask the raw texcoords.
vec2 xtexgen(uint cf, bool hasM, int tm, int pm, vec3 rp, vec3 rn, int tb, uint tmask) {
    precise vec4 inp = vec4(0.0, 0.0, 1.0, 1.0);
    int row = int(cf & 31u);
    if (row == 0) {
        inp.xyz = rp;
    } else if (row == 1) {
        inp.xyz = rn;
    } else if (row >= 5 && row <= 12) {
        int k = row - 5;
        if (((tmask >> uint(k)) & 1u) != 0u) {
            int o = tb + 2 * bitCount(tmask & ((1u << uint(k)) - 1u));
            inp.x = xw(o);
            inp.y = xw(o + 1);
        }
    }
    if ((cf & 64u) == 0u) inp.z = 1.0;
    bool stq = (cf & 32u) != 0u;
    precise float s = inp.x;
    precise float t = inp.y;
    precise float q = 1.0;
    if ((cf & 128u) != 0u) {
        if (hasM) {
            vec4 m0 = xq(tm), m1 = xq(tm + 1);
            s = ((XM(m0.x, inp.x) + XM(m0.y, inp.y)) + XM(m0.z, inp.z)) + XM(m0.w, inp.w);
            t = ((XM(m1.x, inp.x) + XM(m1.y, inp.y)) + XM(m1.z, inp.z)) + XM(m1.w, inp.w);
            if (stq) {
                vec4 m2 = xq(tm + 2);
                q = ((XM(m2.x, inp.x) + XM(m2.y, inp.y)) + XM(m2.z, inp.z)) + XM(m2.w, inp.w);
            }
        } else if (stq) {
            q = inp.z;
        }
        if ((cf & 256u) != 0u) {
            precise float v0 = s;
            precise float v1 = t;
            precise float v2 = q;
            if ((cf & 512u) != 0u) {
                precise float l = sqrt_rn((XM(v0, v0) + XM(v1, v1)) + XM(v2, v2));
                if (l > 0.0) {
                    v0 = div_rn(v0, l);
                    v1 = div_rn(v1, l);
                    v2 = div_rn(v2, l);
                }
            }
            if ((cf & 2048u) != 0u) {
                vec4 p0 = xq(pm), p1 = xq(pm + 1);
                s = ((XM(p0.x, v0) + XM(p0.y, v1)) + XM(p0.z, v2)) + p0.w;
                t = ((XM(p1.x, v0) + XM(p1.y, v1)) + XM(p1.z, v2)) + p1.w;
                q = 1.0;
                if (stq) {
                    vec4 p2 = xq(pm + 2);
                    q = ((XM(p2.x, v0) + XM(p2.y, v1)) + XM(p2.z, v2)) + p2.w;
                }
            } else {
                s = v0;
                t = v1;
                q = stq ? v2 : 1.0;
            }
        }
    }
    if (stq && q != 0.0) {
        s = div_rn(s, q);
        t = div_rn(t, q);
    }
    return vec2(s, t);
}
)";

static const char *const kXfMain = R"(void main() {
    uint vid = uint(gl_VertexID);
    uvec4 de = texelFetch(uXQ, XF_DRAWBASE + int(vid >> 16u));
    uint fl = de.y;
    int vb = int(de.x) + int(vid & 0xFFFFu) * int(fl & 31u);
    precise vec3 P;
    precise vec3 N;
    vec4 C;
    vec2 T0, T1, T2, T3;
    if ((fl & 128u) != 0u) {
        // CPU draw: an r9 BatchVertex (x y z r g b a u v nx ny nz u1 v1 u2 v2 u3 v3).
        P = vec3(xw(vb), xw(vb + 1), xw(vb + 2));
        C = vec4(xw(vb + 3), xw(vb + 4), xw(vb + 5), xw(vb + 6));
        T0 = vec2(xw(vb + 7), xw(vb + 8));
        N = vec3(xw(vb + 9), xw(vb + 10), xw(vb + 11));
        T1 = vec2(xw(vb + 12), xw(vb + 13));
        T2 = vec2(xw(vb + 14), xw(vb + 15));
        T3 = vec2(xw(vb + 16), xw(vb + 17));
    } else {
        // Raw: position, [normal], [colour RGBA8], [texcoords of tmask],
        // [matrix ranks].
        precise vec3 rp = vec3(xw(vb), xw(vb + 1), xw(vb + 2));
        int o = vb + 3;
        bool hn = (fl & 32u) != 0u;
        precise vec3 rn = vec3(0.0, 0.0, 1.0);
        if (hn) {
            rn = vec3(xw(o), xw(o + 1), xw(o + 2));
            o += 3;
        }
        C = vec4(1.0);
        if ((fl & 64u) != 0u) {
            uint c = texelFetch(uXW, o).x;
            C = vec4(float(c & 255u), float((c >> 8u) & 255u), float((c >> 16u) & 255u),
                     float(c >> 24u)) / 255.0;
            o += 1;
        }
        // Matrix ranks of this vertex (when its draw has more than one matrix
        // index): bits 0-3 position, 4 + 4t texgen t; entries of the draw's
        // position/normal block are 3 or 6 units, texture matrix entries 3.
        uint rk = 0u;
        if ((fl & 1024u) != 0u) rk = texelFetch(uXW, vb + int(fl & 31u) - 1).x;
        int pm = int(de.z) + int(rk & 15u) * ((fl & 512u) != 0u ? 6 : 3);
        if ((fl & 256u) != 0u) {
            vec4 m0 = xq(pm), m1 = xq(pm + 1), m2 = xq(pm + 2);
            P = vec3(((XM(rp.x, m0.x) + XM(rp.y, m0.y)) + XM(rp.z, m0.z)) + m0.w,
                     ((XM(rp.x, m1.x) + XM(rp.y, m1.y)) + XM(rp.z, m1.z)) + m1.w,
                     ((XM(rp.x, m2.x) + XM(rp.y, m2.y)) + XM(rp.z, m2.z)) + m2.w);
        } else {
            P = rp;
        }
        if (!hn) {
            N = vec3(0.0);
        } else if ((fl & 512u) != 0u) {
            vec4 n0 = xq(pm + 3), n1 = xq(pm + 4), n2 = xq(pm + 5);
            N = vec3((XM(rn.x, n0.x) + XM(rn.y, n0.y)) + XM(rn.z, n0.z),
                     (XM(rn.x, n1.x) + XM(rn.y, n1.y)) + XM(rn.z, n1.z),
                     (XM(rn.x, n2.x) + XM(rn.y, n2.y)) + XM(rn.z, n2.z));
        } else {
            N = rn;
        }
        int tr = int(de.w);
        uvec4 th = texelFetch(uXQ, tr);
        uvec4 hm = texelFetch(uXQ, tr + 3);
        uint tmask = (fl >> 16u) & 255u;
        int ntg = min(int(th.x), 4);
        // One texgen body for the 4 coordinates (a loop the compiler cannot
        // unroll: a quarter of the code to build on the Switch).
        vec2 T[4] = vec2[4](vec2(0.0), vec2(0.0), vec2(0.0), vec2(0.0));
        for (int t = 0; t < ntg; ++t) {
            uvec4 ti = texelFetch(uXQ, tr + 1 + (t >> 1));
            uint cf = (((t >> 1) == 0 ? th.y : th.z) >> uint(16 * (t & 1))) & 0xFFFFu;
            uint rt = (rk >> uint(4 + 4 * t)) & 15u;
            int tm = int((t & 1) == 0 ? ti.x : ti.z) + int(rt) * 3;
            int pmt = int((t & 1) == 0 ? ti.y : ti.w);
            T[t] = xtexgen(cf, ((hm[t] >> rt) & 1u) != 0u, tm, pmt, rp, rn, o, tmask);
        }
        T0 = T[0];
        T1 = T[1];
        T2 = T[2];
        T3 = T[3];
    }
#if XF_CHECK
    xP = P;
    xN = N;
    xT01 = vec4(T0, T1);
    xT23 = vec4(T2, T3);
    xC = C;
#endif
    gl_Position = mvp * vec4(P, 1.0);
    vColor0 = dolphin_chan(0, P, N, C);
    vColor1 = dolphin_chan(1, P, N, C);
    vTex0 = T0;
    vTex1 = T1;
    vTex2 = T2;
    vTex3 = T3;
    vTex4 = T0;
    vTex5 = T0;
    vTex6 = T0;
    vTex7 = T0;
}
)";

std::string GenerateVertexShaderXF(int variant, bool check, int base_mode) {
    std::stringstream vs;
    vs << "#version 330 core\n";
    vs << "#extension GL_ARB_gpu_shader5 : require\n";
    // R14 R5: the batch's first draw entry comes with the draw call (its base
    // instance) instead of a uniform: a uniform change made Mesa re-upload the
    // whole vertex-stage constant buffer (~800 bytes) for every GL draw.
    // base_mode 1: gl_BaseInstanceARB; 2: an instanced attribute (divisor 1)
    // read from an "iota" buffer at the base instance (the hardware's start
    // instance, no shader draw parameters needed).
    if (base_mode == 1) {
        vs << "#extension GL_ARB_shader_draw_parameters : require\n";
        vs << "#define XF_DRAWBASE gl_BaseInstanceARB\n";
    } else if (base_mode == 2) {
        vs << "#define XF_DRAWBASE int(aXDraw)\n";
    } else if (base_mode == 3) {
        // r39r2 NWII_R2_XDUBO: the batch's first entry in a 16-byte uniform
        // block bound per draw (glBindBufferRange): the default uniforms
        // (~800 bytes) stay put instead of being uploaded again for every draw.
        vs << "layout(std140) uniform R2XDraw { ivec4 uR2XDraw; };\n";
        vs << "#define XF_DRAWBASE uR2XDraw.x\n";
    } else {
        vs << "#define XF_DRAWBASE uXDraw\n";
    }
    vs << "#define XF_OPAQUE " << (variant == 1 ? 1 : 0) << "\n";
    vs << "#define XF_CHECK " << (check ? 1 : 0) << "\n";
    vs << "out vec4 vColor0;\n";
    vs << "out vec4 vColor1;\n";
    for (int i = 0; i < 8; ++i)
        vs << "out vec2 vTex" << i << ";\n";
    if (check)
        vs << "out vec3 xP;\nout vec3 xN;\nout vec4 xT01;\nout vec4 xT23;\nout vec4 xC;\n";
    if (base_mode == 2) vs << "layout(location = 0) in uint aXDraw;\n";
    vs << "uniform mat4 mvp;\n";
    vs << "uniform vec4 uMatColor[2];\n";
    vs << "uniform vec4 uAmbColor[2];\n";
    vs << "uniform int uChanCtrl[4];\n";
    vs << "uniform vec4 uLightCol[8];\n";
    vs << "uniform vec4 uLightPos[8];\n";
    vs << "uniform vec4 uLightDir[8];\n";
    vs << "uniform vec4 uLightCosAtt[8];\n";
    vs << "uniform vec4 uLightDistAtt[8];\n";
    vs << kVsLighting;
    vs << kXfPull;
    vs << kXfMain;
    return vs.str();
}

// Self-test vertex shader (renderer_gl.cpp xf::SelfTest): per case i, words
// 12i.. of uXW hold a, b (div), x (sqrt), px py pz and m0..m3 (transform
// row); outputs the three results' bits for transform feedback. Case i is
// gl_VertexID + uXBase; with uXGen = 1 the sqrt input is the float of bits
// (uXBase + gl_VertexID) instead (exhaustive sweep).
std::string GenerateXfSelfTestShader(int variant) {
    std::stringstream vs;
    vs << "#version 330 core\n";
    vs << "#extension GL_ARB_gpu_shader5 : require\n";
    vs << "#define XF_OPAQUE " << (variant == 1 ? 1 : 0) << "\n";
    vs << "uniform int uXBase;\nuniform int uXGen;\n";
    vs << "flat out uint oDiv;\nflat out uint oSqrt;\nflat out uint oXf;\n";
    vs << kXfPull;
    vs << R"(void main() {
    if (uXGen != 0) {
        oSqrt = floatBitsToUint(sqrt_rn(uintBitsToFloat(uint(uXBase) + uint(gl_VertexID))));
        oDiv = 0u;
        oXf = 0u;
        return;
    }
    int b = (uXBase + gl_VertexID) * 12;
    oDiv = floatBitsToUint(div_rn(xw(b), xw(b + 1)));
    oSqrt = floatBitsToUint(sqrt_rn(xw(b + 2)));
    precise float px = xw(b + 3);
    precise float py = xw(b + 4);
    precise float pz = xw(b + 5);
    precise float t = ((XM(px, xw(b + 6)) + XM(py, xw(b + 7))) + XM(pz, xw(b + 8))) + xw(b + 9);
    oXf = floatBitsToUint(t);
}
)";
    return vs.str();
}

GeneratedShader GenerateTEVShader(const GXState& state, uint8_t prim_type) {
    GeneratedShader shader;

    

    

    
    std::stringstream vs;
    vs << "#version 330 core\n";

    
    
    vs << "layout(location = 0) in vec3 vertexPosition;\n";
    vs << "layout(location = 1) in vec4 vertexColor;\n";
    vs << "layout(location = 2) in vec2 vertexTexCoord;\n";
    vs << "layout(location = 3) in vec3 vertexNormal;\n";
    vs << "layout(location = 4) in vec2 vertexTexCoord1;\n";
    vs << "layout(location = 5) in vec2 vertexTexCoord2;\n";
    vs << "layout(location = 6) in vec2 vertexTexCoord3;\n";

    vs << "out vec4 vColor0;\n";
    vs << "out vec4 vColor1;\n";
    for (int i = 0; i < 8; ++i)
        vs << "out vec2 vTex" << i << ";\n";

    vs << "uniform mat4 uTexMtx[8];\n";
    vs << "uniform mat4 mvp;\n";
    // XF colour-channel state (0x100a-0x1011) and the 8 lights (0x600).
    vs << "uniform vec4 uMatColor[2];\n";
    vs << "uniform vec4 uAmbColor[2];\n";
    vs << "uniform int uChanCtrl[4];\n"; // 0,1 = colour chans; 2,3 = alpha chans
    vs << "uniform vec4 uLightCol[8];\n";
    vs << "uniform vec4 uLightPos[8];\n";
    vs << "uniform vec4 uLightDir[8];\n";
    vs << "uniform vec4 uLightCosAtt[8];\n";
    vs << "uniform vec4 uLightDistAtt[8];\n";

    // GX colour channel: the rasterised colour is NOT the vertex colour —
    // it is material (register or vertex) modulated by ambient + lights,
    // per XF channel control. Games animate the material register (fades,
    // the WARNING "press" blink); ignoring it makes those effects vanish.
    vs << kVsLighting;

    vs << "void main() {\n";
    vs << "    gl_Position = mvp * vec4(vertexPosition, 1.0);\n";
    vs << "    vColor0 = dolphin_chan(0, vertexPosition, vertexNormal, vertexColor);\n";
    vs << "    vColor1 = dolphin_chan(1, vertexPosition, vertexNormal, vertexColor);\n";
    // Coordinates are generated on the CPU (renderer TexGen); 4-7 fall back
    // to coord 0.
    vs << "    vTex0 = vertexTexCoord;\n";
    vs << "    vTex1 = vertexTexCoord1;\n";
    vs << "    vTex2 = vertexTexCoord2;\n";
    vs << "    vTex3 = vertexTexCoord3;\n";
    for (int i = 4; i < 8; ++i)
        vs << "    vTex" << i << " = vertexTexCoord;\n";
    vs << "}\n";
    shader.vertex_source = vs.str();

    std::stringstream fs;
    fs << "#version 330 core\n";
    fs << "in vec4 vColor0;\n";
    fs << "in vec4 vColor1;\n";
    fs << "in vec2 vTex0;\n";
    fs << "in vec2 vTex1;\n";
    fs << "in vec2 vTex2;\n";
    fs << "in vec2 vTex3;\n";
    fs << "in vec2 vTex4;\n";
    fs << "in vec2 vTex5;\n";
    fs << "in vec2 vTex6;\n";
    fs << "in vec2 vTex7;\n";
    // Destination alpha (BP 0x42) in an RGBA6 EFB with alpha updates on: the
    // EFB alpha gets the constant, the TEV alpha goes out as the second
    // (dual-source) colour for the blend factors.
    const bool dst_alpha = (state.bp[0x42] & 0x100) && ((state.bp[0x41] >> 4) & 1) &&
                           (state.bp[0x43] & 7) == 1;
    if (dst_alpha) {
        fs << "layout(location = 0, index = 0) out vec4 FragColor;\n";
        fs << "layout(location = 0, index = 1) out vec4 FragColor1;\n";
    } else {
        fs << "out vec4 FragColor;\n";
    }
    
    for (int i = 0; i < 8; ++i) {
        fs << "uniform sampler2D uTex" << i << ";\n";
    }
    fs << "uniform vec4 uTevColor[4];\n";
    fs << "uniform vec4 uTevKColor[4];\n";

    // Indirect texturing (Dolphin PixelShaderGen). A shader with any active
    // indirect stage computes every stage's coordinate in GX fixed point
    // (texel units * 128) so offsets, wraps and add-prev chain exactly.
    const int nind = (state.bp[0x00] >> 16) & 7;
    bool fixed = false;
    {
        uint8_t nts = state.numTevStages ? state.numTevStages : 1;
        for (int i = 0; i < nts && i < 16; ++i) {
            const uint32_t ind = state.bp[0x10 + i];
            if (((ind >> 7) & 3) || ((ind >> 9) & 0xF)) fixed = true;
        }
    }
    if (fixed) {
        fs << "uniform vec2 uTexSize[8];\n";
        fs << "uniform vec2 uCoordScale[8];\n";
        fs << "uniform ivec4 uIndMtx[6];\n";
        fs << "uniform ivec4 uIndScale[2];\n";
    }
    fs << "int  iround(float x) { return int(round(x)); }\n"
          "ivec3 iround(vec3 x) { return ivec3(round(x)); }\n"
          "ivec4 iround(vec4 x) { return ivec4(round(x)); }\n"
          "int idot(ivec3 a, ivec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }\n";

    // TEV in GX integer arithmetic, as Dolphin's PixelShaderGen does it:
    // 8-bit inputs a/b/c, signed 11-bit d and registers, the hardware lerp
    // ((a<<8) + (b-a)*(c+(c>>7)) + rounding) >> 8 with the scale folded in,
    // clamping to 0..255 or -1024..1023, and the result wrapped to 8 bits.
    fs << "void main() {\n";
    fs << "    ivec4 prev = iround(uTevColor[0] * 255.0);\n";
    fs << "    ivec4 c0 = iround(uTevColor[1] * 255.0);\n";
    fs << "    ivec4 c1 = iround(uTevColor[2] * 255.0);\n";
    fs << "    ivec4 c2 = iround(uTevColor[3] * 255.0);\n";
    fs << "    ivec4 k0 = iround(uTevKColor[0] * 255.0);\n";
    fs << "    ivec4 k1 = iround(uTevKColor[1] * 255.0);\n";
    fs << "    ivec4 k2 = iround(uTevKColor[2] * 255.0);\n";
    fs << "    ivec4 k3 = iround(uTevKColor[3] * 255.0);\n";
    fs << "    ivec4 rastemp = ivec4(0), textemp = ivec4(0), konsttemp = ivec4(0);\n";
    fs << "    ivec4 tevin_a, tevin_b, tevin_c, tevin_d;\n";
    fs << "    const ivec3 comp16 = ivec3(1, 256, 0), comp24 = ivec3(1, 256, 65536);\n";

    uint8_t numTevs = state.numTevStages;
    if (numTevs == 0) numTevs = 1;
    const int ntg = state.numTexGens;
    fs << "    int alphabump = 0;\n";
    if (fixed) {
        for (int i = 0; i < 8; ++i)
            fs << "    ivec2 fixpoint_uv" << i << " = ivec2(vTex" << i
               << " * uCoordScale[" << i << "] * 128.0);\n";
        fs << "    ivec2 tevcoord = ivec2(0);\n";
        fs << "    ivec2 wrappedcoord;\n";
        for (int k = 0; k < 4; ++k)
            fs << "    ivec3 iindtex" << k << " = ivec3(0);\n";
        for (int k = 0; k < nind && k < 4; ++k) {
            int coord = (state.bp[0x27] >> (6 * k + 3)) & 7;
            const int map = (state.bp[0x27] >> (6 * k)) & 7;
            // A coordinate past the texgen count reads coordinate 0
            // (Dolphin; Luigi's Mansion portrait quirk).
            if (coord >= (ntg ? ntg : 1)) coord = 0;
            fs << "    {\n";
            fs << "      ivec2 tempcoord = fixpoint_uv" << coord << " >> uIndScale["
               << k / 2 << "]." << ((k & 1) ? "zw" : "xy") << ";\n";
            fs << "      ivec4 it = ivec4(round(texture(uTex" << map
               << ", vec2(tempcoord) / (128.0 * uTexSize[" << map
               << "])) * 255.0));\n";
            fs << "      iindtex" << k << " = it.abg;\n";
            fs << "    }\n";
        }
    }

    static const char* kc_const[8] = {"255", "223", "191", "159", "128", "96", "64", "32"};
    static const char* comps = "rgba";
    auto konst_color = [&](int kc) -> std::string {
        if (kc <= 0x07) {
            const std::string v = kc_const[kc];
            return "ivec3(" + v + ", " + v + ", " + v + ")";
        }
        if (kc >= 0x0C && kc <= 0x0F)
            return "k" + std::to_string(kc - 0x0C) + ".rgb";
        if (kc >= 0x10) {
            const char c = comps[(kc - 0x10) / 4];
            return "k" + std::to_string((kc - 0x10) % 4) + "." + c + c + c;
        }
        return "ivec3(0)";
    };
    auto konst_alpha = [&](int ka) -> std::string {
        if (ka <= 0x07) return kc_const[ka];
        if (ka >= 0x10)
            return "k" + std::to_string((ka - 0x10) % 4) + "." + comps[(ka - 0x10) / 4];
        return "0";
    };
    static const char* c_in[16] = {
        "prev.rgb", "prev.aaa", "c0.rgb", "c0.aaa", "c1.rgb", "c1.aaa",
        "c2.rgb", "c2.aaa", "textemp.rgb", "textemp.aaa", "rastemp.rgb",
        "rastemp.aaa", "ivec3(255)", "ivec3(128)", "konsttemp.rgb", "ivec3(0)"};
    static const char* a_in[8] = {"prev.a", "c0.a", "c1.a", "c2.a",
                                  "textemp.a", "rastemp.a", "konsttemp.a", "0"};
    static const char* c_out[4] = {"prev.rgb", "c0.rgb", "c1.rgb", "c2.rgb"};
    static const char* a_out[4] = {"prev.a", "c0.a", "c1.a", "c2.a"};

    // Regular stage: (d + bias) * scale (op) lerp(a, b, c) * scale.
    auto tev_regular = [&](const char* cm, int bias, int op, int scale) {
        static const char* sl[4] = {"", " << 1", " << 2", ""};
        static const char* sr[4] = {"", "", "", " >> 1"};
        static const char* bt[4] = {"", " + 128", " - 128", ""};
        const char* lb = scale != 3 ? (op ? " + 127" : " + 128") : "";
        // Same shape as Dolphin's WriteTevRegular:
        // (((d + bias) << sl) op (((((a << 8) + (b - a) * (c + (c >> 7))) << sl) + lb) >> 8)) >> sr
        std::string s = "(((tevin_d."; s += cm; s += bt[bias]; s += ")"; s += sl[scale]; s += ")";
        s += op ? " - " : " + ";
        s += "(((((tevin_a."; s += cm; s += " << 8) + (tevin_b."; s += cm;
        s += " - tevin_a."; s += cm; s += ") * (tevin_c."; s += cm; s += " + (tevin_c.";
        s += cm; s += " >> 7)))"; s += sl[scale]; s += ")"; s += lb; s += ") >> 8)";
        s += ")"; s += sr[scale];
        return s;
    };

    for (int i = 0; i < numTevs; ++i) {
        const auto& stage = state.tevStages[i];
        fs << "    // TEV Stage " << i << "\n";
        fs << "    {\n";
        // A texcoord past the texgen count reads coordinate 0 (Dolphin).
        const int tc = (stage.texCoord < ntg) ? (stage.texCoord & 7) : 0;

        // Indirect stage (BP 0x10 + stage): bump alpha and coordinate offset.
        const uint32_t ind = state.bp[0x10 + i];
        const int ibt = ind & 3, ifmt = (ind >> 2) & 3, ibias = (ind >> 4) & 7,
                  ibs = (ind >> 7) & 3, imid = (ind >> 9) & 0xF,
                  isw = (ind >> 13) & 7, itw = (ind >> 16) & 7,
                  iaddprev = (ind >> 20) & 1;
        const bool ind_active = ibs || imid;
        if (fixed) {
            static const char* fmt_mask[4] = {"255", "31", "15", "7"};
            static const char* fmt_bias[4] = {"-128", "1", "1", "1"};
            static const char* alpha_mask[4] = {"248", "224", "240", "248"};
            static const char* alpha_sel[4] = {"", "x", "y", "z"};
            if (ind_active) {
                const std::string it = (ibt < nind) ? "iindtex" + std::to_string(ibt)
                                                    : std::string("ivec3(0)");
                if (ibs)
                    fs << "    alphabump = " << it << "." << alpha_sel[ibs] << " & "
                       << alpha_mask[ifmt] << ";\n";
                fs << "    ivec2 indtevtrans = ivec2(0);\n";
                if (imid) {
                    fs << "    ivec3 crd = " << it << " & " << fmt_mask[ifmt] << ";\n";
                    if (ibias & 1) fs << "    crd.x += " << fmt_bias[ifmt] << ";\n";
                    if (ibias & 2) fs << "    crd.y += " << fmt_bias[ifmt] << ";\n";
                    if (ibias & 4) fs << "    crd.z += " << fmt_bias[ifmt] << ";\n";
                    int m = -1;
                    if (imid >= 1 && imid <= 3) {
                        m = 2 * (imid - 1);
                        fs << "    indtevtrans = ivec2(uIndMtx[" << m << "].x * crd.x + uIndMtx["
                           << m << "].y * crd.y + uIndMtx[" << m << "].z * crd.z, uIndMtx["
                           << m + 1 << "].x * crd.x + uIndMtx[" << m + 1
                           << "].y * crd.y + uIndMtx[" << m + 1 << "].z * crd.z) >> 3;\n";
                    } else if (imid >= 5 && imid <= 7) {
                        m = 2 * (imid - 5);
                        fs << "    indtevtrans = (fixpoint_uv" << tc << " * crd.xx) >> 8;\n";
                    } else if (imid >= 9 && imid <= 11) {
                        m = 2 * (imid - 9);
                        fs << "    indtevtrans = (fixpoint_uv" << tc << " * crd.yy) >> 8;\n";
                    }
                    if (m >= 0) {
                        fs << "    if (uIndMtx[" << m << "].w >= 0) indtevtrans >>= uIndMtx["
                           << m << "].w; else indtevtrans <<= -uIndMtx[" << m << "].w;\n";
                    }
                }
                auto wrap = [&](int w, const char* c) {
                    if (w == 0)
                        fs << "    wrappedcoord." << c << " = fixpoint_uv" << tc << "." << c << ";\n";
                    else if (w >= 6)
                        fs << "    wrappedcoord." << c << " = 0;\n";
                    else
                        fs << "    wrappedcoord." << c << " = fixpoint_uv" << tc << "." << c
                           << " & (" << ((256 >> (w - 1)) << 7) << " - 1);\n";
                };
                wrap(isw, "x");
                wrap(itw, "y");
                if (iaddprev)
                    fs << "    tevcoord += wrappedcoord + indtevtrans;\n";
                else
                    fs << "    tevcoord = wrappedcoord + indtevtrans;\n";
                fs << "    tevcoord = (tevcoord << 8) >> 8;\n";
            } else if (stage.texMap != 0xFF) {
                fs << "    tevcoord = fixpoint_uv" << tc << ";\n";
            }
        }

        // Swap tables (BP 0xF6-0xFD): the stage picks one for ras and one for
        // tex in TEV_ALPHA_ENV bits 0-1 / 2-3; each table maps RGBA to source
        // channels.
        const uint32_t aenv = state.bp[0xC1 + i * 2];
        auto swizzle = [&](int table) -> std::string {
            const uint32_t lo = state.bp[0xF6 + table * 2];
            const uint32_t hi = state.bp[0xF7 + table * 2];
            std::string sw;
            sw += comps[lo & 3]; sw += comps[(lo >> 2) & 3];
            sw += comps[hi & 3]; sw += comps[(hi >> 2) & 3];
            return sw;
        };
        const std::string rs = swizzle(aenv & 3), ts = swizzle((aenv >> 2) & 3);

        std::string ras;
        if (stage.colorChan == 0) ras = "iround(vColor0 * 255.0)";
        else if (stage.colorChan == 1) ras = "iround(vColor1 * 255.0)";
        else if (stage.colorChan == 5) ras = "ivec4(alphabump)";
        else if (stage.colorChan == 6) ras = "ivec4(alphabump | (alphabump >> 5))";
        else ras = "ivec4(0)";  // RasColorChan::Zero
        fs << "    rastemp = (" << ras << ")." << rs << ";\n";

        if (stage.texMap != 0xFF && ntg > 0) {
            if (fixed)
                fs << "    textemp = iround(texture(uTex" << (int)stage.texMap
                   << ", vec2(tevcoord) / (128.0 * uTexSize[" << (int)stage.texMap
                   << "])) * 255.0)." << ts << ";\n";
            else
                fs << "    textemp = iround(texture(uTex" << (int)stage.texMap << ", vTex"
                   << tc << ") * 255.0)." << ts << ";\n";
        } else if (ntg == 0) {
            // No texgens: texture reads are black (Dolphin).
            fs << "    textemp = ivec4(0);\n";
        } else {
            fs << "    textemp = ivec4(255);\n";
        }

        const uint32_t ksel_reg = state.bp[0xF6 + (i / 2)];
        const int kcsel = (i & 1) ? (ksel_reg >> 14) & 0x1F : (ksel_reg >> 4) & 0x1F;
        const int kasel = (i & 1) ? (ksel_reg >> 19) & 0x1F : (ksel_reg >> 9) & 0x1F;
        fs << "    konsttemp = ivec4(" << konst_color(kcsel) << ", " << konst_alpha(kasel)
           << ");\n";

        fs << "    tevin_a = ivec4(" << c_in[stage.colorInA & 15] << ", "
           << a_in[stage.alphaInA & 7] << ") & 255;\n";
        fs << "    tevin_b = ivec4(" << c_in[stage.colorInB & 15] << ", "
           << a_in[stage.alphaInB & 7] << ") & 255;\n";
        fs << "    tevin_c = ivec4(" << c_in[stage.colorInC & 15] << ", "
           << a_in[stage.alphaInC & 7] << ") & 255;\n";
        fs << "    tevin_d = ivec4(" << c_in[stage.colorInD & 15] << ", "
           << a_in[stage.alphaInD & 7] << ");\n";

        // Colour combine.
        fs << "    " << c_out[stage.colorRegId & 3] << " = clamp(";
        if (stage.colorBias != 3) {
            fs << tev_regular("rgb", stage.colorBias, stage.colorOp, stage.colorScale);
        } else {
            static const char* gt[4] = {
                "((tevin_a.r > tevin_b.r) ? tevin_c.rgb : ivec3(0))",
                "((idot(tevin_a.rgb, comp16) > idot(tevin_b.rgb, comp16)) ? tevin_c.rgb : ivec3(0))",
                "((idot(tevin_a.rgb, comp24) > idot(tevin_b.rgb, comp24)) ? tevin_c.rgb : ivec3(0))",
                "(max(sign(tevin_a.rgb - tevin_b.rgb), ivec3(0)) * tevin_c.rgb)"};
            static const char* eq[4] = {
                "((tevin_a.r == tevin_b.r) ? tevin_c.rgb : ivec3(0))",
                "((idot(tevin_a.rgb, comp16) == idot(tevin_b.rgb, comp16)) ? tevin_c.rgb : ivec3(0))",
                "((idot(tevin_a.rgb, comp24) == idot(tevin_b.rgb, comp24)) ? tevin_c.rgb : ivec3(0))",
                "((ivec3(1) - sign(abs(tevin_a.rgb - tevin_b.rgb))) * tevin_c.rgb)"};
            fs << "tevin_d.rgb + " << (stage.colorOp ? eq : gt)[stage.colorScale & 3];
        }
        fs << (stage.colorClamp ? ", ivec3(0), ivec3(255));\n"
                                : ", ivec3(-1024), ivec3(1023));\n");

        // Alpha combine.
        fs << "    " << a_out[stage.alphaRegId & 3] << " = clamp(";
        if (stage.alphaBias != 3) {
            fs << tev_regular("a", stage.alphaBias, stage.alphaOp, stage.alphaScale);
        } else {
            static const char* gt[4] = {
                "((tevin_a.r > tevin_b.r) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, comp16) > idot(tevin_b.rgb, comp16)) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, comp24) > idot(tevin_b.rgb, comp24)) ? tevin_c.a : 0)",
                "((tevin_a.a > tevin_b.a) ? tevin_c.a : 0)"};
            static const char* eq[4] = {
                "((tevin_a.r == tevin_b.r) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, comp16) == idot(tevin_b.rgb, comp16)) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, comp24) == idot(tevin_b.rgb, comp24)) ? tevin_c.a : 0)",
                "((tevin_a.a == tevin_b.a) ? tevin_c.a : 0)"};
            fs << "tevin_d.a + " << (stage.alphaOp ? eq : gt)[stage.alphaScale & 3];
        }
        fs << (stage.alphaClamp ? ", 0, 255);\n" : ", -1024, 1023);\n");
        fs << "    }\n";
    }

    // The pixel is whatever the last stage wrote, regardless of which register
    // it named as destination (Dolphin PixelShaderGen does the same).
    {
        const auto& last = state.tevStages[numTevs - 1];
        if ((last.colorRegId & 3) != 0)
            fs << "    prev.rgb = " << c_out[last.colorRegId & 3] << ";\n";
        if ((last.alphaRegId & 3) != 0)
            fs << "    prev.a = " << a_out[last.alphaRegId & 3] << ";\n";
    }
    fs << "    prev = prev & 255;\n";

    // Alpha test on the 8-bit TEV alpha (Dolphin WriteAlphaTest).
    {
        const auto& at = state.alphaTest;
        auto cmp = [&](uint8_t comp, uint8_t ref) -> std::string {
            const std::string r = std::to_string((int)ref);
            switch (comp) {
                case 0: return "false";
                case 1: return "prev.a < " + r;
                case 2: return "prev.a == " + r;
                case 3: return "prev.a <= " + r;
                case 4: return "prev.a > " + r;
                case 5: return "prev.a != " + r;
                case 6: return "prev.a >= " + r;
                default: return "true";
            }
        };
        bool disabled = (at.comp0 == 7 && at.comp1 == 7 && at.logic == 0) ||
                        NWII_ENV("NWII_NOALPHATEST") != nullptr;
        if (!disabled) {
            std::string a = cmp(at.comp0, at.ref0);
            std::string b = cmp(at.comp1, at.ref1);
            std::string test;
            switch (at.logic) {
                case 0: test = "(" + a + ") && (" + b + ")"; break;
                case 1: test = "(" + a + ") || (" + b + ")"; break;
                case 2: test = "((" + a + ") != (" + b + "))"; break;
                default: test = "((" + a + ") == (" + b + "))"; break;
            }
            fs << "    if (!(" << test << ")) discard;\n";
        }
    }
    fs << "    FragColor = vec4(prev) / 255.0;\n";

    if (NWII_ENV("NWII_FLATCOLOR"))
        fs << "    FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n";

    if (dst_alpha) {
        fs << "    FragColor1 = vec4(0.0, 0.0, 0.0, FragColor.a);\n";
        fs << "    FragColor.a = " << (state.bp[0x42] & 0xFF) << ".0 / 255.0;\n";
    }
    fs << "}\n";
    shader.fragment_source = fs.str();
    
    return shader;
}

} 
