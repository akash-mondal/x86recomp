#pragma once
// Auto HDR (RECOMP_HDR=1, macOS): the finished 8-bit frame, which the game
// tone-mapped for SDR, shown through an EDR layer (RGBA16Float, extended
// linear Display P3: the primaries the untagged SDR layer is shown with)
// with its highlights expanded into the display's headroom. Below a knee
// the colour is the SDR one exactly (1.0 = SDR white); above it the colour
// is scaled as a whole (its hue kept), driven by luminance and its largest
// channel (saturated lights lift too), with a smooth start (Pumbo's
// AdvancedAutoHDR curve). With TAA or an upscaler the HUD is left at SDR:
// the pixels that changed after the scene's composite (a copy taken then)
// are not lifted, and a frame without a 3D scene (menus, loading) not at
// all; without them (off, SMAA) the whole frame is. The peak is the
// screen's headroom at the time if that is lower (it follows the
// brightness).
//   RECOMP_HDR_PEAK=<x>       the highlights' peak, in SDR whites (default 4);
//   RECOMP_HDR_KNEE=<0..1>    the linear level the lift starts at (default 0.5);
//   RECOMP_HDR_SATURATION=<x> the highlights' saturation (default 0.95).
//
// Native HDR (RECOMP_HDR=native): Fusion Fix's HDR output, the back
// buffer and the targets copied into it 16-bit float, so the game's
// post-processing keeps what it writes above 1.0 (the sun, sky glints,
// bloom: measured, half a percent of a sunny street's pixels, at most some
// 2.4 SDR whites), with the game's bright range expanded into the
// headroom as Auto HDR does it (its lamps, signs and windows are textures
// at or below white: native alone leaves them at SDR brightness). On the
// way to the EDR layer (native_hdr) 1.0 is paper white; from the knee
// (RECOMP_HDR_KNEE, default 0.5) up the colour is scaled as a whole so
// that SDR white reaches RECOMP_HDR_BOOST SDR whites (default 2.5; 1: the
// game's highlights only), what lies above white scaled alike, all of it
// rolled off from 80% of the peak toward it (the screen's headroom at the
// time unless RECOMP_HDR_PEAK is lower, default 8). The HUD, told apart
// as Auto HDR does it, is not expanded.
//   RECOMP_HDR_WHITE=<x>      paper white in SDR whites (default 1).

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace recomp::gfx {

struct AutoHdr {
  bool on = false;
  float peak = 4.0f;
  float knee = 0.5f;
  float saturation = 0.95f;
  bool native = false;  // RECOMP_HDR=native
  float white = 1.0f;   // native: paper white
  float boost = 2.5f;   // native: SDR white's brightness
};

inline AutoHdr ParseAutoHdr() {
  AutoHdr h;
  const char* on = std::getenv("RECOMP_HDR");
  h.native = on && std::strcmp(on, "native") == 0;
  h.on = on && (*on == '1' || h.native);
  if (h.native) h.peak = 8.0f;
  const auto num = [](const char* name, float def, float lo, float hi) {
    const char* s = std::getenv(name);
    if (!s || !*s) return def;
    char* end = nullptr;
    const float v = std::strtof(s, &end);
    return end != s ? std::clamp(v, lo, hi) : def;
  };
  h.peak = num("RECOMP_HDR_PEAK", h.peak, 1.0f, 16.0f);
  h.knee = num("RECOMP_HDR_KNEE", h.knee, 0.2f, 0.9f);
  h.saturation = num("RECOMP_HDR_SATURATION", h.saturation, 0.5f, 1.5f);
  h.white = num("RECOMP_HDR_WHITE", h.white, 0.25f, 4.0f);
  h.boost = num("RECOMP_HDR_BOOST", h.boost, 1.0f, 16.0f);
  return h;
}

// auto_hdr(perceptual colour 0..1, p, world): extended linear colour. p.x
// the peak in SDR whites (within the headroom), p.z the knee, p.w the
// highlights' saturation; world 0..1 how much of the lift applies (0: HUD).
inline constexpr const char kAutoHdrMsl[] = R"(
inline float3 srgb_to_linear(float3 c) {
  c = saturate(c);
  return select(pow((c + 0.055) / 1.055, 2.4), c / 12.92, c <= 0.04045);
}
inline float3 auto_hdr(float3 c, float4 p, float world) {
  const float3 lin = srgb_to_linear(c);
  const float y = dot(lin, float3(0.2126, 0.7152, 0.0722));
  const float m = max(lin.r, max(lin.g, lin.b));
  const float d = mix(m, y, 0.667);
  const float t = saturate((d - p.z) / (1.0 - p.z));
  const float w = t * t * world;  // zero slope at the knee
  float r = (d + (p.x - 1.0) * w) / max(d, 1.0e-5);
  r = min(r, p.x / max(m, 1.0e-5));  // no channel past the peak: no hue shift
  const float3 o = lin * r;
  return max(mix(float3(y * r), o, mix(1.0, p.w, w)), 0.0);
}
// Native HDR. native_hdr(gamma-encoded colour, unclipped, p, q, world):
// extended linear colour; p.x the peak in SDR whites (within the
// headroom), p.y paper white, p.z the roll-off's start (a share of the
// peak), p.w the expanded highlights' saturation; q.x SDR white's
// brightness, q.y the knee; world 0..1 how much is expanded (0: the HUD).
// Below 1.0 the colour decodes as SDR does (the HUD's overlays alike),
// above it as the game's 2.2 gamma.
inline float hdr_roll_off(float v, float start, float peak) {
  if (v <= start) return v;
  const float range = max(peak - start, 1.0e-4);
  return start + range * (1.0 - exp(-(v - start) / range));
}
inline float3 native_hdr(float3 c, float4 p, float4 q, float world) {
  c = max(c, 0.0);
  const float3 lin = select(pow(c, 2.2), srgb_to_linear(c), c <= 1.0);
  const float y = dot(lin, float3(0.2126, 0.7152, 0.0722));
  const float m = max(lin.r, max(lin.g, lin.b));
  // Auto HDR's lift of the SDR part (its driver luminance and largest
  // channel, zero slope at the knee), reaching q.x at white; above white
  // the same scale.
  const float d = min(mix(m, y, 0.667), 1.0);
  const float t = saturate((d - q.y) / (1.0 - q.y));
  const float w = t * t * world;
  const float r = (d + (q.x - 1.0) * w) / max(d, 1.0e-5);
  float3 o = max(mix(float3(y * r), lin * r, mix(1.0, p.w, w)), 0.0);
  const float peak = max(p.x, 1.0), top = max(o.r, max(o.g, o.b));
  const float start = min(peak * p.z, max(q.x * world, 1.0));
  if (top > start) o *= hdr_roll_off(top, start, peak) / top;
  return o * p.y;
}
)";

}  // namespace recomp::gfx
