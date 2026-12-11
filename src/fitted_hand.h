#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// Controller-fitted hand skeleton.
//
// Valve ships the reference hand poses of the real Index controller with
// SteamVR itself: {indexcontroller}/anims/vr_glove_right_poses.glb. Each frame
// of that file is one captured pose of the 31-bone OpenVR hand skeleton,
// placed relative to the controller (open hand, gripping the handle, thumb on
// A / B / system / trackpad / thumbstick, trigger pulled, ...).
//
// We LOAD that file at runtime from the user's own SteamVR install (nothing of
// Valve's is copied into this driver) and blend its frames with our finger
// curls, so the hand in SteamVR's controller view wraps the real Knuckles
// model exactly like real hardware. It is only used for the "with controller"
// motion range, and (optionally) VRChat's "without controller" range when no
// gesture is active. Explicit gestures keep the procedural shapes VRChat
// already recognises. If the file cannot be loaded everything falls back to
// the procedural hand.
//
// Frame conventions (verified against the Knuckles render model):
//  * The file's root frame is the controller frame rotated 180 deg about Y.
//  * The file holds the RIGHT hand; the left hand is its exact mirror using
//    the same left/right bone conventions as BuildHandPose. Everything is
//    computed in right-hand space and mirrored last.
//
// Two motion ranges (SteamVR skeletal input):
//  * WithController (0): SteamVR's own controller view. Fingers stop on the
//    handle.
//  * WithoutController (1): what VRChat animates avatar hands from (VRChat
//    uses only this range, rotations only). Same fitted poses, but a full
//    curl closes to Valve's free-air fist (indexcontroller_anim_closesqueeze),
//    exactly like real Index hardware, so Fist still reads as Fist.
//
// Header-only on purpose, so no build-system changes are needed.
// ─────────────────────────────────────────────────────────────────────────────
#include <openvr_driver.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <utility>
#include <cstdio>
#include <cstdlib>

namespace fitted {

// Which surface the thumb is on (decides the thumb pose).
enum ThumbTarget : int {
    TT_None = 0,   // no surface: follow the thumb curl value
    TT_Rest,       // resting on the face buttons (gesture "thumb down")
    TT_A, TT_B, TT_System, TT_Thumbstick, TT_Trackpad
};

// Everything the hand needs for one frame.
struct HandInput {
    float thumb = .5f, index = .5f, middle = .5f, ring = .5f, pinky = .5f; // 0..1 curls
    float rest = .5f;          // rest curl: this value = relaxed grip on the handle
    ThumbTarget target = TT_None;
    float sx = 0, sy = 0;      // live thumbstick / trackpad position (-1..1)
    bool  click = false;       // stick / trackpad clicked (thumb pushes in)
    bool  freeHand = false;    // true: VRChat range -- a full curl closes to a
                               // free-air fist (like real Index) instead of
                               // stopping on the handle
};

struct Bone { float p[3]; float q[4]; }; // position xyz, rotation (x,y,z,w)

// ── Minimal JSON reader (only what glTF needs) ──────────────────────────────
struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
    double n = 0; bool b = false; std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;
    const Json* get(const char* k) const {
        for (auto& kv : o) if (kv.first == k) return &kv.second;
        return nullptr;
    }
    double num(const char* k, double d = 0) const { auto* v = get(k); return (v && v->t == Num) ? v->n : d; }
};

struct JsonParser {
    const char* p; const char* e; bool ok = true;
    void ws() { while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p; }
    bool str(std::string& out) {
        if (p >= e || *p != '"') return false;
        ++p;
        while (p < e && *p != '"') {
            if (*p == '\\' && p + 1 < e) {
                ++p;
                char c = *p;
                if (c == 'u') { p += 4; out += '?'; }   // names here are ASCII
                else out += (c == 'n' ? '\n' : c == 't' ? '\t' : c);
            } else out += *p;
            ++p;
        }
        if (p >= e) return false;
        ++p; return true;
    }
    // Locale-independent number parse (SteamVR's locale must not matter).
    bool number(double& out) {
        double sign = 1, v = 0; int exp = 0;
        if (p < e && (*p == '-' || *p == '+')) { if (*p == '-') sign = -1; ++p; }
        bool any = false;
        while (p < e && *p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); ++p; any = true; }
        if (p < e && *p == '.') {
            ++p;
            while (p < e && *p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); --exp; ++p; any = true; }
        }
        if (!any) return false;
        if (p < e && (*p == 'e' || *p == 'E')) {
            ++p; int es = 1, ev = 0;
            if (p < e && (*p == '-' || *p == '+')) { if (*p == '-') es = -1; ++p; }
            while (p < e && *p >= '0' && *p <= '9') { ev = ev * 10 + (*p - '0'); ++p; }
            exp += es * ev;
        }
        out = sign * v * std::pow(10.0, exp);
        return true;
    }
    bool value(Json& j, int depth = 0) {
        if (depth > 64) return false;
        ws(); if (p >= e) return false;
        char c = *p;
        if (c == '{') {
            j.t = Json::Obj; ++p; ws();
            if (p < e && *p == '}') { ++p; return true; }
            for (;;) {
                ws(); std::string k; if (!str(k)) return false;
                ws(); if (p >= e || *p != ':') return false; ++p;
                j.o.emplace_back(k, Json());
                if (!value(j.o.back().second, depth + 1)) return false;
                ws(); if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == '}') { ++p; return true; }
                return false;
            }
        }
        if (c == '[') {
            j.t = Json::Arr; ++p; ws();
            if (p < e && *p == ']') { ++p; return true; }
            for (;;) {
                j.a.emplace_back();
                if (!value(j.a.back(), depth + 1)) return false;
                ws(); if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == ']') { ++p; return true; }
                return false;
            }
        }
        if (c == '"') { j.t = Json::Str; return str(j.s); }
        if (c == 't' && e - p >= 4 && !std::strncmp(p, "true", 4))  { j.t = Json::Bool; j.b = true;  p += 4; return true; }
        if (c == 'f' && e - p >= 5 && !std::strncmp(p, "false", 5)) { j.t = Json::Bool; j.b = false; p += 5; return true; }
        if (c == 'n' && e - p >= 4 && !std::strncmp(p, "null", 4))  { j.t = Json::Null; p += 4; return true; }
        j.t = Json::Num; return number(j.n);
    }
};

// ── Quaternion helpers (x,y,z,w) ────────────────────────────────────────────
inline void QMulXYZW(const float a[4], const float b[4], float o[4]) {
    const float x = a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1];
    const float y = a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0];
    const float z = a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3];
    const float w = a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2];
    o[0] = x; o[1] = y; o[2] = z; o[3] = w;
}
inline void Slerp(const float a[4], const float b[4], float t, float o[4]) {
    float bb[4] = { b[0], b[1], b[2], b[3] };
    float d = a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
    if (d < 0) { d = -d; for (float& v : bb) v = -v; }
    float s0 = 1 - t, s1 = t;
    if (d < 0.9995f) {
        const float th = std::acos(d), sn = std::sin(th);
        s0 = std::sin((1 - t) * th) / sn; s1 = std::sin(t * th) / sn;
    }
    float n = 0;
    for (int i = 0; i < 4; ++i) { o[i] = s0 * a[i] + s1 * bb[i]; n += o[i] * o[i]; }
    n = std::sqrt(n); if (n > 1e-9f) for (int i = 0; i < 4; ++i) o[i] /= n;
}
inline void BlendBone(const Bone& a, const Bone& b, float t, Bone& o) {
    for (int i = 0; i < 3; ++i) o.p[i] = a.p[i] + (b.p[i] - a.p[i]) * t;
    Slerp(a.q, b.q, t, o.q);
}

// ── Loaded pose library ─────────────────────────────────────────────────────
struct Library {
    bool loaded = false, tried = false, fistLoaded = false;
    int frames = 0;
    std::vector<Bone> right;   // frames*31 bones, right hand, controller frame
    Bone fist[31];             // last frame of the close-squeeze (free-air fist)
    const Bone* frame(int f) const { return &right[(size_t)f * 31]; }
};
inline Library& Lib() { static Library l; return l; }

// OpenVR bone order -> node names in Valve's file (right hand).
inline const char* BoneNodeName(int i) {
    static const char* k[31] = {
        "Root", "wrist_r",
        "finger_thumb_0_r", "finger_thumb_1_r", "finger_thumb_2_r", "finger_thumb_r_end",
        "finger_index_meta_r", "finger_index_0_r", "finger_index_1_r", "finger_index_2_r", "finger_index_r_end",
        "finger_middle_meta_r", "finger_middle_0_r", "finger_middle_1_r", "finger_middle_2_r", "finger_middle_r_end",
        "finger_ring_meta_r", "finger_ring_0_r", "finger_ring_1_r", "finger_ring_2_r", "finger_ring_r_end",
        "finger_pinky_meta_r", "finger_pinky_0_r", "finger_pinky_1_r", "finger_pinky_2_r", "finger_pinky_r_end",
        "finger_thumb_r_aux", "finger_index_r_aux", "finger_middle_r_aux", "finger_ring_r_aux", "finger_pinky_r_aux" };
    return k[i];
}
inline bool IsRootChild(int i) { return i == 1 || i >= 26; }                 // wrist + aux
inline bool IsMetacarpal(int i) { return i == 2 || i == 6 || i == 11 || i == 16 || i == 21; }
inline bool IsAfterMetacarpal(int i) { return i == 3 || i == 7 || i == 12 || i == 17 || i == 22; }

// Right-hand bone (controller frame) -> left-hand bone. Exact geometric
// mirror; same metacarpal/wrist conventions as BuildHandPose.
inline Bone MirrorToLeft(int i, const Bone& r) {
    Bone l = r;
    if (IsAfterMetacarpal(i)) { l.p[0] = -r.p[0]; l.p[1] = -r.p[1]; l.p[2] = -r.p[2]; }
    else l.p[0] = -r.p[0];
    const float x = r.q[0], y = r.q[1], z = r.q[2], w = r.q[3];
    if (IsRootChild(i))       { l.q[0] = x;  l.q[1] = -y; l.q[2] = -z; l.q[3] = w; }
    else if (IsMetacarpal(i)) { l.q[0] = -w; l.q[1] = z;  l.q[2] = -y; l.q[3] = x; }
    return l;
}

// Parse a GLB into right-hand frames (controller frame). false on mismatch.
inline bool ParseGlb(const std::vector<char>& data, std::vector<Bone>& right, int& F) {
    auto u32 = [&](size_t off) -> uint32_t {
        uint32_t v; std::memcpy(&v, data.data() + off, 4); return v;
    };
    if (data.size() < 28 || u32(0) != 0x46546C67u /*glTF*/) return false;
    const uint32_t jsonLen = u32(12);
    if (u32(16) != 0x4E4F534Au /*JSON*/ || 20ull + jsonLen + 8 > data.size()) return false;
    const size_t binHdr = 20 + jsonLen;
    const uint32_t binLen = u32(binHdr);
    if (u32(binHdr + 4) != 0x004E4942u /*BIN*/ || binHdr + 8 + binLen > data.size()) return false;
    const char* bin = data.data() + binHdr + 8;

    Json root; JsonParser jp{ data.data() + 20, data.data() + 20 + jsonLen };
    if (!jp.value(root) || root.t != Json::Obj) return false;
    const Json* nodes = root.get("nodes"); const Json* accs = root.get("accessors");
    const Json* views = root.get("bufferViews"); const Json* anims = root.get("animations");
    if (!nodes || !accs || !views || !anims || anims->a.empty()) return false;

    std::vector<std::string> names;
    for (auto& n : nodes->a) {
        const Json* nm = n.get("name"); std::string s = nm ? nm->s : "";
        if (s.rfind("REF:", 0) == 0) s = s.substr(4);
        names.push_back(s);
    }
    int nodeOf[31];
    for (int i = 0; i < 31; ++i) {
        nodeOf[i] = -1;
        for (size_t n = 0; n < names.size(); ++n) if (names[n] == BoneNodeName(i)) nodeOf[i] = (int)n;
        if (nodeOf[i] < 0) return false;
    }
    auto readAcc = [&](int idx, std::vector<float>& out, int& comps) -> bool {
        if (idx < 0 || (size_t)idx >= accs->a.size()) return false;
        const Json& A = accs->a[idx];
        if ((int)A.num("componentType") != 5126) return false;   // float
        const Json* ty = A.get("type"); if (!ty) return false;
        comps = ty->s == "SCALAR" ? 1 : ty->s == "VEC3" ? 3 : ty->s == "VEC4" ? 4 : 0;
        if (!comps) return false;
        const int bvIdx = (int)A.num("bufferView", -1);
        if (bvIdx < 0 || (size_t)bvIdx >= views->a.size()) return false;
        const Json& V = views->a[bvIdx];
        if (V.num("byteStride", 0) != 0 && (int)V.num("byteStride") != comps * 4) return false;
        const size_t off = (size_t)V.num("byteOffset") + (size_t)A.num("byteOffset");
        const size_t cnt = (size_t)A.num("count");
        if (off + cnt * comps * 4 > binLen) return false;
        out.resize(cnt * comps);
        std::memcpy(out.data(), bin + off, cnt * comps * 4);
        return true;
    };
    const Json& anim = anims->a[0];
    const Json* samplers = anim.get("samplers"); const Json* channels = anim.get("channels");
    if (!samplers || !channels || samplers->a.empty()) return false;
    std::vector<float> times; int tc = 0;
    if (!readAcc((int)samplers->a[0].num("input", -1), times, tc) || tc != 1 || times.empty()) return false;
    F = (int)times.size();

    right.assign((size_t)F * 31, Bone{});
    for (int i = 0; i < 31; ++i) {
        const Json& n = nodes->a[nodeOf[i]];
        Bone b{ {0, 0, 0}, {0, 0, 0, 1} };
        if (const Json* t = n.get("translation")) if (t->a.size() == 3) for (int k = 0; k < 3; ++k) b.p[k] = (float)t->a[k].n;
        if (const Json* r = n.get("rotation"))    if (r->a.size() == 4) for (int k = 0; k < 4; ++k) b.q[k] = (float)r->a[k].n;
        for (int f = 0; f < F; ++f) right[(size_t)f * 31 + i] = b;
    }
    for (auto& ch : channels->a) {
        const Json* tgt = ch.get("target"); if (!tgt) continue;
        const int node = (int)tgt->num("node", -1);
        const Json* path = tgt->get("path"); if (!path) continue;
        int bone = -1;
        for (int i = 0; i < 31; ++i) if (nodeOf[i] == node) bone = i;
        if (bone < 0) continue;
        const int si = (int)ch.num("sampler", -1);
        if (si < 0 || (size_t)si >= samplers->a.size()) return false;
        std::vector<float> v; int comps = 0;
        if (!readAcc((int)samplers->a[si].num("output", -1), v, comps)) return false;
        const int keys = (int)(v.size() / comps);
        if (keys < 1) continue;
        for (int f = 0; f < F; ++f) {
            const float* src = &v[(size_t)(f < keys ? f : keys - 1) * comps];
            Bone& b = right[(size_t)f * 31 + bone];
            if (path->s == "translation" && comps == 3) for (int k = 0; k < 3; ++k) b.p[k] = src[k];
            if (path->s == "rotation"    && comps == 4) for (int k = 0; k < 4; ++k) b.q[k] = src[k];
        }
    }
    // Controller frame: root = identity; wrist/aux get the 180-deg-about-Y change.
    for (int f = 0; f < F; ++f) {
        Bone* fr = &right[(size_t)f * 31];
        fr[0] = Bone{ {0, 0, 0}, {0, 0, 0, 1} };
        for (int i = 1; i < 31; ++i) if (IsRootChild(i)) {
            Bone& b = fr[i];
            b.p[0] = -b.p[0]; b.p[2] = -b.p[2];
            const float x = b.q[0], y = b.q[1], z = b.q[2], w = b.q[3];
            b.q[0] = z; b.q[1] = w; b.q[2] = -x; b.q[3] = -y;   // (0,1,0,0) * q
        }
    }
    return true;
}

// Frames of vr_glove_right_poses.glb (identified by measuring the thumb tip
// against the Knuckles render model).
enum : int {
    F_Open = 0, F_Grip = 1, F_Squeeze = 2,
    F_ATouch = 4, F_APress = 5, F_BTouch = 6, F_BPress = 7,
    F_PadTop = 12, F_PadLeft = 14, F_PadCentre = 15, F_PadBottom = 16, F_System = 17,
    F_StickCentre = 23, F_StickLeft = 24, F_StickRight = 25,
    F_TriggerPull = 30, F_Required = 31
};

// Fill the library from raw GLB bytes (poses + optional close-squeeze).
inline bool LoadFromBytes(const std::vector<char>& poses, const std::vector<char>& squeeze) {
    Library& lib = Lib();
    int F = 0;
    lib.loaded = ParseGlb(poses, lib.right, F) && F >= F_Required;
    lib.frames = lib.loaded ? F : 0;
    lib.fistLoaded = false;
    std::vector<Bone> sq; int SF = 0;
    if (lib.loaded && !squeeze.empty() && ParseGlb(squeeze, sq, SF) && SF > 0) {
        for (int i = 0; i < 31; ++i) lib.fist[i] = sq[(size_t)(SF - 1) * 31 + i];
        lib.fistLoaded = true;
    }
    return lib.loaded;
}

inline bool ReadFile(const std::string& path, std::vector<char>& out) {
    FILE* f = nullptr;
#ifdef _MSC_VER
    if (fopen_s(&f, path.c_str(), "rb") != 0) f = nullptr;
#else
    f = std::fopen(path.c_str(), "rb");
#endif
    if (!f) return false;
    std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (64l << 20)) { std::fclose(f); return false; }
    out.resize((size_t)n);
    const bool ok = std::fread(out.data(), 1, (size_t)n, f) == (size_t)n;
    std::fclose(f);
    if (!ok) out.clear();
    return ok;
}

// SteamVR runtime folder from %LOCALAPPDATA%\openvr\openvrpaths.vrpath
// (fallback if the resource API cannot resolve {indexcontroller}).
inline std::string SteamVrRuntimeDir() {
    std::string base;
#ifdef _MSC_VER
    char* v = nullptr; size_t n = 0;
    if (_dupenv_s(&v, &n, "LOCALAPPDATA") == 0 && v) { base = v; free(v); }
#else
    if (const char* v = std::getenv("LOCALAPPDATA")) base = v;
#endif
    if (base.empty()) return "";
    std::vector<char> txt;
    if (!ReadFile(base + "\\openvr\\openvrpaths.vrpath", txt)) return "";
    Json j; JsonParser jp{ txt.data(), txt.data() + txt.size() };
    if (!jp.value(j)) return "";
    const Json* rt = j.get("runtime");
    if (!rt || rt->t != Json::Arr || rt->a.empty() || rt->a[0].t != Json::Str) return "";
    return rt->a[0].s;
}

inline bool LoadResource(const char* file, std::vector<char>& out) {
    const std::string res = std::string("{indexcontroller}/anims/") + file;
    if (auto* r = vr::VRResources()) {
        const uint32_t need = r->LoadSharedResource(res.c_str(), nullptr, 0);
        if (need > 0 && need < (64u << 20)) {
            out.resize(need);
            if (r->LoadSharedResource(res.c_str(), out.data(), need) == need) return true;
        }
        char path[1024] = {};
        if (r->GetResourceFullPath(res.c_str(), "", path, sizeof(path)) > 0 && path[0] && ReadFile(path, out))
            return true;
    }
    const std::string rt = SteamVrRuntimeDir();
    return !rt.empty() && ReadFile(rt + "\\drivers\\indexcontroller\\resources\\anims\\" + file, out);
}

// Load once from the SteamVR install. Safe to call repeatedly.
inline bool Load() {
    Library& lib = Lib();
    if (lib.tried) return lib.loaded;
    lib.tried = true;
    std::vector<char> poses, squeeze;
    if (LoadResource("vr_glove_right_poses.glb", poses))
        LoadResource("indexcontroller_anim_closesqueeze.glb", squeeze);
    LoadFromBytes(poses, squeeze);
    if (auto* log = vr::VRDriverLog())
        log->Log(lib.loaded ? (lib.fistLoaded
                     ? "Baton VR: controller-fitted hand poses loaded from SteamVR"
                     : "Baton VR: controller-fitted hand poses loaded (no close-squeeze; free-hand fist uses squeeze pose)")
                 : "Baton VR: Index hand poses not found; using procedural hand");
    return lib.loaded;
}
inline bool Available() { return Lib().loaded; }

// ── Small vector helpers ────────────────────────────────────────────────────
struct V3 { float x, y, z; };
inline V3 Add(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 Sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 Mul(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float Len(V3 a) { return std::sqrt(Dot(a, a)); }
inline V3 Norm(V3 a) { float l = Len(a); return l > 1e-9f ? Mul(a, 1.f / l) : V3{ 0, 0, 0 }; }
inline V3 Rot(const float q[4], V3 v) {
    const V3 u{ q[0], q[1], q[2] }; const float w = q[3];
    return Add(Add(Mul(u, 2 * Dot(u, v)), Mul(v, w * w - Dot(u, u))), Mul(Cross(u, v), 2 * w));
}
inline void AxisAngle(V3 axis, float ang, float q[4]) {
    axis = Norm(axis); const float s = std::sin(ang * .5f);
    q[0] = axis.x * s; q[1] = axis.y * s; q[2] = axis.z * s; q[3] = std::cos(ang * .5f);
}
inline void Conj(const float q[4], float o[4]) { o[0] = -q[0]; o[1] = -q[1]; o[2] = -q[2]; o[3] = q[3]; }

// World transform of the thumb chain (root -> wrist -> 2 -> 3 -> 4 -> 5).
inline void ThumbWorld(const Bone* b, V3 pos[6], float rot[6][4]) {
    static const int chain[6] = { 0, 1, 2, 3, 4, 5 };
    V3 p{ 0, 0, 0 }; float q[4] = { 0, 0, 0, 1 };
    for (int k = 0; k < 6; ++k) {
        const Bone& bn = b[chain[k]];
        p = Add(p, Rot(q, V3{ bn.p[0], bn.p[1], bn.p[2] }));
        float nq[4]; QMulXYZW(q, bn.q, nq);
        for (int i = 0; i < 4; ++i) q[i] = nq[i];
        pos[k] = p; for (int i = 0; i < 4; ++i) rot[k][i] = q[i];
    }
}

// CCD inverse kinematics: bend the thumb joints (bones 2,3,4) so the thumb
// tip (bone 5) reaches `target`. Starts from a captured pose, so only a small
// natural correction is applied.
inline void ThumbIK(Bone* b, V3 target) {
    for (int iter = 0; iter < 16; ++iter) {
        for (int j = 4; j >= 2; --j) {
            V3 pos[6]; float rot[6][4]; ThumbWorld(b, pos, rot);
            const V3 tip = pos[5];
            if (Len(Sub(tip, target)) < 2e-4f) return;
            const V3 e = Norm(Sub(tip, pos[j])), t = Norm(Sub(target, pos[j]));
            float c = Dot(e, t); if (c > 1) c = 1; if (c < -1) c = -1;
            float ang = std::acos(c);
            if (ang < 1e-5f) continue;
            const float maxStep = (j == 4 ? 0.10f : 0.20f);          // keep the tip joint calm
            if (ang > maxStep) ang = maxStep;
            float d[4]; AxisAngle(Cross(e, t), ang, d);
            // local' = parentWorld^-1 * d * parentWorld * local
            const float* pw = rot[j - 1]; float pwi[4]; Conj(pw, pwi);
            float t1[4], t2[4], t3[4];
            QMulXYZW(pwi, d, t1); QMulXYZW(t1, pw, t2); QMulXYZW(t2, b[j].q, t3);
            float n = std::sqrt(t3[0]*t3[0] + t3[1]*t3[1] + t3[2]*t3[2] + t3[3]*t3[3]);
            for (int i = 0; i < 4; ++i) b[j].q[i] = t3[i] / n;
        }
    }
}

// Knuckles 1.0 RIGHT controller surface geometry (render model), used for
// live thumb following. The left controller is its mirror.
inline V3 SurfaceUp()      { return Norm(V3{ 0.f, 0.927f, -0.375f }); }  // button press axis, outward
inline V3 SurfaceRight()   { return V3{ 1.f, 0.f, 0.f }; }
inline V3 SurfaceForward() { return Norm(Cross(SurfaceUp(), SurfaceRight())); } // toward the top of the face
inline V3 StickPivot()     { return V3{ 0.013748f, -0.010003f, 0.048546f }; }
static const float kStickTiltMax = 18.f * 3.14159265f / 180.f;            // joystick_rotation_x/y
// Trackpad: plane fitted to the model's trackpad mesh (flat within 0.8 mm,
// turned ~12 deg from the button row). Half extents 8.3 x 14.8 mm.
inline V3 PadRight()   { return Norm(V3{ 0.979f, -0.103f, -0.174f }); }
inline V3 PadForward() { return Norm(V3{ -0.201f, -0.391f, -0.898f }); }   // toward the top of the pad
inline V3 PadUp()      { return Norm(V3{ 0.025f, 0.915f, -0.404f }); }
static const float kPadHalfX = 0.0083f, kPadHalfY = 0.0148f;

// Smooth thumb reach for small moves (stick tilt, trackpad slide), with two
// natural degrees of freedom instead of a free IK: the thumb curls a little
// (middle and tip joint by the same angle, in the thumb's own bending plane)
// to match the distance to the target, then swings from its base with the
// smallest rotation that points it at the target (no twist). This keeps
// Valve's captured shape, so the thumb only moves as much as the stick does.
inline void RotateBoneWorld(Bone* b, int j, const float d[4]) {
    V3 pos[6]; float rot[6][4]; ThumbWorld(b, pos, rot);
    const float* pw = rot[j - 1]; float pwi[4]; Conj(pw, pwi);
    float t1[4], t2[4], t3[4];
    QMulXYZW(pwi, d, t1); QMulXYZW(t1, pw, t2); QMulXYZW(t2, b[j].q, t3);
    float n = std::sqrt(t3[0]*t3[0] + t3[1]*t3[1] + t3[2]*t3[2] + t3[3]*t3[3]);
    for (int i = 0; i < 4; ++i) b[j].q[i] = t3[i] / n;
}
inline void ThumbReach(Bone* b, V3 target) {
    V3 pos[6]; float rot[6][4]; ThumbWorld(b, pos, rot);
    const V3 base = pos[2];
    const float want = Len(Sub(target, base));
    V3 axis = Cross(Sub(pos[4], pos[3]), Sub(pos[5], pos[4]));
    if (Len(axis) < 1e-8f) axis = Cross(Sub(pos[3], pos[2]), Sub(pos[5], pos[3]));
    axis = Norm(axis);
    Bone start[6]; for (int i = 0; i < 6; ++i) start[i] = b[i];
    auto curl = [&](float th) {                        // returns base-to-tip distance
        for (int i = 0; i < 6; ++i) b[i] = start[i];
        float d[4]; AxisAngle(axis, th, d);
        RotateBoneWorld(b, 3, d); RotateBoneWorld(b, 4, d);
        V3 p[6]; float r[6][4]; ThumbWorld(b, p, r);
        return Len(Sub(p[5], base));
    };
    // Distance is monotonic in the curl angle, so |distance - wanted| has one
    // minimum: find it by ternary search (continuous even when the target is
    // slightly out of reach, so the thumb never jumps).
    float lo = -0.3f, hi = 0.5f;
    for (int it = 0; it < 40; ++it) {
        const float m1 = lo + (hi - lo) / 3.f, m2 = hi - (hi - lo) / 3.f;
        if (std::fabs(curl(m1) - want) <= std::fabs(curl(m2) - want)) hi = m2; else lo = m1;
    }
    const float th = 0.5f * (lo + hi);
    curl(th);
    // Swing the whole thumb from its base onto the target.
    ThumbWorld(b, pos, rot);
    const V3 e = Norm(Sub(pos[5], pos[2])), t = Norm(Sub(target, pos[2]));
    float c = Dot(e, t); if (c > 1) c = 1; if (c < -1) c = -1;
    const float ang = std::acos(c);
    if (ang > 1e-6f) { float d[4]; AxisAngle(Cross(e, t), ang, d); RotateBoneWorld(b, 2, d); }
}

// Build the fitted hand. Returns false if the poses are not loaded.
inline bool Build(vr::VRBoneTransform_t out[31], bool isLeft, const HandInput& in) {
    const Library& L = Lib();
    if (!L.loaded) return false;
    Bone b[31];
    const Bone* grip = L.frame(F_Grip);
    for (int i = 0; i < 31; ++i) b[i] = grip[i];         // root + wrist from the gripping frame

    static const int kThumb[]  = { 2, 3, 4, 5, 26 };
    static const int kIndex[]  = { 6, 7, 8, 9, 10, 27 };
    static const int kMiddle[] = { 11, 12, 13, 14, 15, 28 };
    static const int kRing[]   = { 16, 17, 18, 19, 20, 29 };
    static const int kPinky[]  = { 21, 22, 23, 24, 25, 30 };
    auto clamp01 = [](float v) { return v < 0 ? 0.f : (v > 1 ? 1.f : v); };
    float rest = in.rest; if (rest < .05f) rest = .05f; if (rest > .95f) rest = .95f;

    // Curl curve per finger: 0 = open, rest = relaxed grip on the handle,
    // 1 = end pose (trigger pulled / squeeze, or the free-air fist).
    auto curve = [&](const int* bones, int n, const Bone* endPose, float c) {
        c = clamp01(c);
        const Bone* open = L.frame(F_Open);
        for (int k = 0; k < n; ++k) {
            const int i = bones[k];
            if (c <= rest) BlendBone(open[i], grip[i], c / rest, b[i]);
            else           BlendBone(grip[i], endPose[i], (c - rest) / (1.f - rest), b[i]);
        }
    };
    const Bone* fist = L.fistLoaded ? L.fist : L.frame(F_Squeeze);
    curve(kIndex,  6, in.freeHand ? fist : L.frame(F_TriggerPull), in.index);
    curve(kMiddle, 6, in.freeHand ? fist : L.frame(F_Squeeze), in.middle);
    curve(kRing,   6, in.freeHand ? fist : L.frame(F_Squeeze), in.ring);
    curve(kPinky,  6, in.freeHand ? fist : L.frame(F_Squeeze), in.pinky);

    // Thumb.
    auto setThumb = [&](int f) { const Bone* fr = L.frame(f); for (int i : kThumb) b[i] = fr[i]; };
    auto towardThumb = [&](int f, float t) {
        if (t <= 0) return; const Bone* fr = L.frame(f);
        for (int i : kThumb) { Bone r; BlendBone(b[i], fr[i], clamp01(t), r); b[i] = r; }
    };
    // Work in right-hand space: the left controller is the mirror image, so
    // a push to the right on the left stick is -x here.
    const float hx = isLeft ? -in.sx : in.sx;
    const float hy = in.sy;
    const V3 up = SurfaceUp(), right = SurfaceRight(), fwd = SurfaceForward();
    V3 pos[6]; float rot[6][4];
    switch (in.target) {
    case TT_A:      setThumb(F_APress); break;
    case TT_B:      setThumb(F_BPress); break;
    case TT_Rest:   setThumb(F_ATouch); break;
    case TT_System: {
        // Place the thumb on System the same way the captured press sits on A.
        setThumb(F_System);
        const Bone* ap = L.frame(F_APress);
        Bone tmp[31]; for (int i = 0; i < 31; ++i) tmp[i] = b[i];
        for (int i : kThumb) tmp[i] = ap[i];
        ThumbWorld(tmp, pos, rot);
        const V3 aOrigin{ -0.017625f, 0.01275f, 0.058137f }, sysOrigin{ -0.00856f, 0.012283f, 0.066286f };
        ThumbIK(b, Add(sysOrigin, Sub(pos[5], aOrigin)));
        break;
    }
    case TT_Thumbstick: {
        // Start from the captured on-stick pose, then ride the stick cap as it
        // tilts (up to 18 deg about the joystick pivot), every frame.
        setThumb(F_StickCentre);
        ThumbWorld(b, pos, rot);
        const V3 tip0 = pos[5];
        towardThumb(hx < 0 ? F_StickLeft : F_StickRight, std::fabs(hx) * 0.5f);   // natural base
        const float mag = clamp01(std::sqrt(hx * hx + hy * hy));
        V3 target = tip0;
        if (mag > 1e-4f) {
            const V3 dir = Add(Mul(right, hx), Mul(fwd, hy));
            float q[4]; AxisAngle(Cross(up, dir), kStickTiltMax * mag, q);
            target = Add(StickPivot(), Rot(q, Sub(tip0, StickPivot())));
        }
        if (in.click) target = Sub(target, Mul(up, 0.001f));                       // stick press travel
        ThumbReach(b, target);
        break;
    }
    case TT_Trackpad: {
        // Captured centre touch, then follow the touch point over the pad.
        setThumb(F_PadCentre);
        ThumbWorld(b, pos, rot);
        const V3 tip0 = pos[5];
        towardThumb(hy >= 0 ? F_PadTop : F_PadBottom, std::fabs(hy) * 0.5f);      // natural base
        if (hx < 0) towardThumb(F_PadLeft, -hx * 0.5f);
        // Stay on the pad plane: move only along the pad's own axes.
        V3 target = Add(tip0, Add(Mul(PadRight(), clamp01(std::fabs(hx)) * (hx < 0 ? -1.f : 1.f) * kPadHalfX),
                                  Mul(PadForward(), clamp01(std::fabs(hy)) * (hy < 0 ? -1.f : 1.f) * kPadHalfY)));
        if (in.click) target = Sub(target, Mul(PadUp(), 0.001f));
        ThumbReach(b, target);
        break;
    }
    default: {
        // No surface: open -> hovering over the buttons (rest) -> resting on A.
        const Bone* open = L.frame(F_Open); const Bone* at = L.frame(F_ATouch);
        const float c = clamp01(in.thumb);
        for (int i : kThumb) {
            if (c <= rest) BlendBone(open[i], grip[i], c / rest, b[i]);
            else           BlendBone(grip[i], at[i], (c - rest) / (1.f - rest), b[i]);
        }
        break;
    }
    }

    for (int i = 0; i < 31; ++i) {
        const Bone o = isLeft ? MirrorToLeft(i, b[i]) : b[i];
        out[i].position    = { o.p[0], o.p[1], o.p[2], 1.f };
        out[i].orientation = { o.q[3], o.q[0], o.q[1], o.q[2] }; // (w,x,y,z)
    }
    return true;
}

// UI switches: fitted hand in SteamVR's controller view, and in VRChat.
inline bool& Enabled()    { static bool e = true; return e; }
inline bool& UseInVrc()   { static bool e = true; return e; }

} // namespace fitted
