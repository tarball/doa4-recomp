// tools/tnmodel.py's model reader, writer and converter in C++ (tnmodel.h). The Python is the reference: each function
// here has its namesake there, computing in the same order, and the two must give the same bytes (a change to one is
// a change to both, and kVersion's bump). The thumbnails at the end are tools/swimthumb.py's render, a picture, which only
// has to look the same.
#include "swimsuit/tnmodel.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>

// Only +, -, *, / and sqrt, each rounded as Python rounds it: never contracted into a fused multiply-add.
#pragma clang fp contract(off)

namespace tnmodel
{
    namespace
    {
        struct Failure : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        [[noreturn]] void Fail(const std::string& why)
        {
            throw Failure(why);
        }

        using Bytes = std::vector<uint8_t>;
        using Vec3 = std::array<double, 3>;
        using Matrix = std::array<double, 16>;

        // The farthest a model's place may be from its origin, in metres (tnmodel.py's FARTHEST). A character is about two
        // metres tall, so a place beyond it, or one that isn't a number, is a damaged model's: refused as it's read, as
        // it's converted and before it's put in a map by cells, where a triangle with such a corner would take billions.
        constexpr double kFarthest = 100.0;

        bool Plausible(const Vec3& p)
        {
            return std::fabs(p[0]) <= kFarthest && std::fabs(p[1]) <= kFarthest && std::fabs(p[2]) <= kFarthest; // not NaN
        }

        void CheckPlace(const Vec3& p)
        {
            if (!Plausible(p))
                Fail("a place beyond 100 m, or not a number: a damaged model");
        }

        constexpr uint32_t kFloat4 = 0x001A23A6, kFloat3 = 0x002A23B9, kFloat2 = 0x002C23A5;
        constexpr uint32_t kPosition = 0, kBlendWeight = 1, kNormal = 3, kTexCoord = 5, kTangent = 6;
        constexpr uint32_t kMaterialUntextured = 7, kMaterialEyes = 1, kMaterialSkin = 52, kMaterialPattern = 59, kMaterialMap = 60;

        size_t Align(size_t v, size_t a)
        {
            return (v + a - 1) & ~(a - 1);
        }

        // How far apart WriteTpr packs a twin's moving part's buffers and its alias's index buffer (tnmodel.py's PACK).
        constexpr size_t kPack = 0x100;

        // Big-endian reads, each checked against the blob's end.
        struct In
        {
            const Bytes& b;
            void Need(size_t o, size_t n) const
            {
                if (o > b.size() || n > b.size() - o)
                    Fail("a model or catalog ends early");
            }
            uint8_t U8(size_t o) const
            {
                Need(o, 1);
                return b[o];
            }
            uint16_t U16(size_t o) const
            {
                Need(o, 2);
                return uint16_t(b[o] << 8 | b[o + 1]);
            }
            uint32_t U32(size_t o) const
            {
                Need(o, 4);
                return uint32_t(b[o]) << 24 | uint32_t(b[o + 1]) << 16 | uint32_t(b[o + 2]) << 8 | b[o + 3];
            }
            double F32(size_t o) const
            {
                const uint32_t v = U32(o);
                float f;
                memcpy(&f, &v, 4);
                return f;
            }
            Bytes Slice(size_t o, size_t end) const
            {
                if (end < o)
                    Fail("a model's chunk has its parts out of order");
                Need(o, end - o);
                return Bytes(b.begin() + ptrdiff_t(o), b.begin() + ptrdiff_t(end));
            }
        };

        void PutU16(Bytes& out, uint32_t v)
        {
            out.push_back(uint8_t(v >> 8));
            out.push_back(uint8_t(v));
        }
        void PutU32(Bytes& out, uint32_t v)
        {
            for (int s = 24; s >= 0; s -= 8)
                out.push_back(uint8_t(v >> s));
        }
        // As struct.pack(">f"): rounded to nearest, and a finite value too large for a float refused.
        void PutF32(Bytes& out, double v)
        {
            const float f = float(v);
            if (std::isfinite(v) && !std::isfinite(f))
                Fail("a value too large for a float");
            uint32_t u;
            memcpy(&u, &f, 4);
            PutU32(out, u);
        }
        // A big-endian word written in place, inside the bytes: a damaged model's short record is refused, not written past
        // (struct.pack_into's error in tnmodel.py).
        void SetU32(Bytes& b, size_t o, uint32_t v)
        {
            if (o > b.size() || b.size() - o < 4)
                Fail("a write past the end of a record: a damaged model");
            for (int k = 0; k < 4; ++k)
                b[o + size_t(k)] = uint8_t(v >> (24 - 8 * k));
        }
        uint32_t GetU32(const Bytes& b, size_t o)
        {
            return In{ b }.U32(o);
        }
        void Append(Bytes& out, const Bytes& more)
        {
            out.insert(out.end(), more.begin(), more.end());
        }
        // bytes.ljust: zeros up to `size`.
        void PadTo(Bytes& b, size_t size)
        {
            if (b.size() < size)
                b.resize(size, 0);
        }

        double Half(uint32_t h)
        {
            const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
            const double v = e == 0 ? m / 1024.0 * std::ldexp(1.0, -14) : e == 31 ? INFINITY : (1 + m / 1024.0) * std::ldexp(1.0, int(e) - 15);
            return s ? -v : v;
        }

        double SignedNorm(uint32_t x, int bits)
        {
            int64_t v = x;
            if (x & (1u << (bits - 1)))
                v -= int64_t(1) << bits;
            return double(v) / double((int64_t(1) << (bits - 1)) - 1);
        }

        // A vertex element's value as floats, by its GPU format (the D3DDECLTYPE's low 6 bits).
        std::vector<double> Decode(uint32_t format, const In& raw, size_t off)
        {
            switch (format & 0x3F)
            {
            case 57:
                return { raw.F32(off), raw.F32(off + 4), raw.F32(off + 8) };
            case 37:
                return { raw.F32(off), raw.F32(off + 4) };
            case 38:
                return { raw.F32(off), raw.F32(off + 4), raw.F32(off + 8), raw.F32(off + 12) };
            case 36:
                return { raw.F32(off) };
            case 31:
                return { Half(raw.U16(off)), Half(raw.U16(off + 2)) };
            case 32:
                return { Half(raw.U16(off)), Half(raw.U16(off + 2)), Half(raw.U16(off + 4)), Half(raw.U16(off + 6)) };
            case 6:
                return { double(raw.U8(off)), double(raw.U8(off + 1)), double(raw.U8(off + 2)), double(raw.U8(off + 3)) };
            case 16: // 11:11:10, x in the low bits
            {
                const uint32_t v = raw.U32(off);
                return { SignedNorm(v & 0x7FF, 11), SignedNorm((v >> 11) & 0x7FF, 11), SignedNorm(v >> 22, 10) };
            }
            }
            Fail("vertex format " + std::to_string(format & 0x3F) + " not handled");
        }

        uint32_t FormatSize(uint32_t format)
        {
            switch (format & 0x3F)
            {
            case 6: case 7: case 16: case 17: case 25: case 31: case 33: case 36:
                return 4;
            case 26: case 32: case 34: case 37:
                return 8;
            case 57:
                return 12;
            case 35: case 38:
                return 16;
            }
            return 0;
        }

        struct Element
        {
            uint32_t stream, offset, type, usage, index;
        };

        uint32_t Stride(const std::vector<Element>& elements, uint32_t stream = 0)
        {
            uint32_t result = 0;
            for (const Element& e : elements)
                if (e.stream == stream)
                    result = std::max(result, e.offset + FormatSize(e.type));
            return result;
        }

        struct Chunk
        {
            size_t at = 0, size = 0, tab = 0;
            std::array<uint32_t, 3> x{};
            std::vector<uint32_t> offs;
        };

        // A chunk's header: its size, child count and child offsets (relative to the chunk), and its extra fields.
        Chunk ReadChunk(const In& in, size_t o)
        {
            Chunk c;
            c.at = o;
            c.size = in.U32(o + 16);
            const uint32_t n = in.U32(o + 20);
            c.tab = in.U32(o + 32);
            c.x = { in.U32(o + 36), in.U32(o + 40), in.U32(o + 44) };
            if (c.tab)
            {
                in.Need(o + c.tab, size_t(n) * 4);
                for (uint32_t k = 0; k < n; ++k)
                    c.offs.push_back(in.U32(o + c.tab + 4 * k));
            }
            return c;
        }

        struct DeclInfo
        {
            std::array<uint32_t, 12> words{};
            std::vector<Element> elements;
            std::vector<std::array<uint32_t, 2>> streams;
            uint32_t vertices = 0;
            bool cpu = false;
        };

        struct ObjectInfo
        {
            Bytes flags, infoHead, infoPalette;
            std::vector<DeclInfo> decls;
            std::vector<Bytes> meshes, info;
            std::vector<uint32_t> palette;
        };

        struct Node
        {
            Matrix m{};
            uint32_t a = 0;
            int32_t parent = -1;
            std::vector<uint32_t> children;
        };

        struct Resource
        {
            std::string kind;
            size_t offset = 0, size = 0;
        };

        uint32_t MeshWord(const Bytes& rec, size_t k)
        {
            return GetU32(rec, 4 * k);
        }

        // A mesh record's texture stages (offset in the record, texture index); word 7 is the stages' offset.
        std::vector<std::pair<size_t, uint32_t>> MeshTextures(const Bytes& rec)
        {
            std::vector<std::pair<size_t, uint32_t>> out;
            for (size_t s = MeshWord(rec, 7); rec.size() >= 63 && s < rec.size() - 63; s += 64)
                out.push_back({ s, GetU32(rec, s + 8) });
            return out;
        }

        // A .tpr: its resources, nodes and objects (each with its decls and mesh records).
        class Model
        {
        public:
            explicit Model(const Bytes& blob) : b(blob), in{ blob }
            {
                if (blob.size() < 16 || memcmp(blob.data(), "XPR2", 4) != 0)
                    Fail("not an XPR2 package");
                dataBase = 12 + size_t(in.U32(4));
                const uint32_t count = in.U32(12);
                in.Need(16, size_t(count) * 16);
                std::vector<Resource> users;
                for (uint32_t k = 0; k < count; ++k)
                {
                    Resource r{ std::string(reinterpret_cast<const char*>(&blob[16 + k * 16]), 4), 12 + size_t(in.U32(16 + k * 16 + 4)),
                        in.U32(16 + k * 16 + 8) };
                    if (r.kind == "USER")
                        users.push_back(r);
                    else if (r.kind == "TX2D")
                        tex.push_back(r);
                    else if (r.kind == "VBUF")
                        vbs.push_back(r);
                    else if (r.kind == "IBUF")
                        ibs.push_back(r);
                }
                if (users.size() < 4)
                    Fail("a model without its four USER resources");
                const size_t geoAt = users[1].offset, infoAt = users[2].offset;
                hieAt = users[3].offset;
                hieSize = users[3].size;
                for (const uint32_t off : ReadChunk(in, hieAt).offs)
                {
                    const size_t e = hieAt + off;
                    Node node;
                    for (size_t k = 0; k < 16; ++k)
                        node.m[k] = in.F32(e + 4 * k);
                    node.a = in.U16(e + 64);
                    node.parent = int16_t(in.U16(e + 66));
                    const uint32_t n = in.U16(e + 68);
                    for (uint32_t c = 0; c < n; ++c)
                        node.children.push_back(in.U16(e + 70 + 2 * c));
                    hie.push_back(std::move(node));
                }
                const Chunk g = ReadChunk(in, geoAt), info = ReadChunk(in, infoAt);
                if (info.offs.size() < g.offs.size())
                    Fail("a model's MdlInfo has fewer objects than its MdlGeo");
                for (size_t k = 0; k < g.offs.size(); ++k)
                {
                    const Chunk og = ReadChunk(in, geoAt + g.offs[k]);
                    const Chunk gd = ReadChunk(in, og.at + og.x[1]);
                    ObjectInfo object;
                    for (const uint32_t d : gd.offs)
                    {
                        const size_t rec = gd.at + d;
                        DeclInfo decl;
                        for (size_t w = 0; w < 12; ++w)
                            decl.words[w] = in.U32(rec + 4 * w);
                        if (decl.words[4] > 64 || decl.words[1] > 16)
                            Fail("a geometry record with too many elements or streams");
                        for (uint32_t e = 0; e < decl.words[4]; ++e)
                        {
                            const size_t at = rec + 0x30 + e * 12;
                            const uint32_t s = in.U16(at);
                            if (s == 0xFF)
                                break;
                            decl.elements.push_back({ s, in.U16(at + 2), in.U32(at + 4), in.U8(at + 9), in.U8(at + 10) });
                        }
                        for (uint32_t s = 0; s < decl.words[1]; ++s)
                            decl.streams.push_back({ in.U32(rec + decl.words[0] + 16 * s), in.U32(rec + decl.words[0] + 16 * s + 4) });
                        decl.vertices = decl.words[5];
                        decl.cpu = decl.words[8] != 0;
                        object.decls.push_back(std::move(decl));
                    }
                    for (size_t m = 0; m < og.offs.size(); ++m)
                        object.meshes.push_back(in.Slice(og.at + og.offs[m], og.at + (m + 1 < og.offs.size() ? og.offs[m + 1] : og.size)));
                    const Chunk oc = ReadChunk(in, infoAt + info.offs[k]);
                    const uint32_t npal = in.U32(oc.at + 0x3C);
                    in.Need(oc.at + 0x90, size_t(npal) * 2);
                    for (uint32_t p = 0; p < npal; ++p)
                        object.palette.push_back(in.U16(oc.at + 0x90 + 2 * p));
                    object.flags = in.Slice(og.at + 0x30, og.at + 0x40);
                    object.infoHead = in.Slice(oc.at + 0x30, oc.at + 0x90);
                    object.infoPalette = in.Slice(oc.at + 0x90, oc.at + oc.tab);
                    for (size_t r = 0; r < oc.offs.size(); ++r)
                        object.info.push_back(in.Slice(oc.at + oc.offs[r], oc.at + (r + 1 < oc.offs.size() ? oc.offs[r + 1] : oc.size)));
                    objects.push_back(std::move(object));
                }
            }

            std::vector<uint32_t> Fetch(const Resource& r) const
            {
                std::vector<uint32_t> out;
                const size_t words = r.kind == "TX2D" ? 6 : 2;
                if (r.size < words * 4)
                    Fail("a resource header too short for its fetch constant");
                for (size_t k = 0; k < words; ++k)
                    out.push_back(in.U32(r.offset + r.size - words * 4 + 4 * k));
                return out;
            }

            Bytes Vb(size_t i) const
            {
                if (i >= vbs.size())
                    Fail("a geometry names a vertex buffer the model doesn't have");
                const std::vector<uint32_t> f = Fetch(vbs[i]);
                const size_t start = dataBase + (f[0] & ~3u);
                return in.Slice(start, start + size_t((f[1] >> 2) & 0xFFFFFF) * 4);
            }

            Bytes Ib(size_t i) const
            {
                if (i >= ibs.size())
                    Fail("a geometry names an index buffer the model doesn't have");
                const Resource& r = ibs[i];
                const size_t start = dataBase + in.U32(r.offset + r.size - 8);
                return in.Slice(start, start + in.U32(r.offset + r.size - 4));
            }

            // A decl's vertex buffers: each stream's, and three of stream 0's when the CPU writes it. Stream 0 holds each
            // vertex: a damaged model's count is refused here, before the loops over its vertices that read nothing.
            std::vector<Bytes> DeclVbs(const DeclInfo& d) const
            {
                std::vector<Bytes> out;
                if (d.streams.empty())
                    Fail("a geometry without streams");
                if (d.cpu)
                    for (uint32_t c = 0; c < 3; ++c)
                        out.push_back(Vb(size_t(d.streams[0][0]) + c));
                else
                    for (const auto& s : d.streams)
                        out.push_back(Vb(s[0]));
                if (uint64_t(d.vertices) * Stride(d.elements, 0) > out[0].size())
                    Fail("a geometry with more vertices than its buffer holds: a damaged model");
                return out;
            }

            uint32_t FirstVb() const
            {
                if (vbs.empty())
                    Fail("a model without vertex buffers");
                uint32_t first = UINT32_MAX;
                for (const Resource& r : vbs)
                    first = std::min(first, Fetch(r)[0] & ~3u);
                return first;
            }

            // Each node's bind-pose world matrix (row vectors).
            std::vector<Matrix> World() const
            {
                std::vector<Matrix> out(hie.size());
                std::vector<int> state(hie.size(), 0); // 0 not yet, 1 being made, 2 made
                const auto calc = [&](auto&& self, size_t i) -> const Matrix& {
                    if (state[i] == 1)
                        Fail("a model's nodes form a cycle");
                    if (state[i] == 0)
                    {
                        state[i] = 1;
                        const Node& node = hie[i];
                        if (node.parent < 0)
                            out[i] = node.m;
                        else
                        {
                            if (size_t(node.parent) >= hie.size())
                                Fail("a node's parent isn't in the model");
                            const Matrix& q = self(self, size_t(node.parent));
                            for (size_t r = 0; r < 4; ++r)
                                for (size_t c = 0; c < 4; ++c)
                                {
                                    double s = 0;
                                    for (size_t k = 0; k < 4; ++k)
                                        s += node.m[r * 4 + k] * q[k * 4 + c];
                                    out[i][r * 4 + c] = s;
                                }
                        }
                        state[i] = 2;
                    }
                    return out[i];
                };
                for (size_t i = 0; i < hie.size(); ++i)
                    calc(calc, i);
                return out;
            }

            size_t Root(size_t i) const
            {
                for (size_t steps = 0; hie.at(i).parent >= 0; ++steps)
                {
                    if (steps > hie.size())
                        Fail("a model's nodes form a cycle");
                    i = size_t(hie[i].parent);
                }
                return i;
            }

            const Bytes& b;
            In in;
            size_t dataBase = 0, hieAt = 0, hieSize = 0;
            std::vector<Resource> tex, vbs, ibs;
            std::vector<Node> hie;
            std::vector<ObjectInfo> objects;
        };

        // --- writing ------------------------------------------------------------------------------------------------

        Bytes ChunkHeader(const char* name, size_t size, size_t n, size_t tab, size_t x2 = 0)
        {
            Bytes out(8, 0);
            memcpy(out.data(), name, strlen(name));
            for (const size_t w : { size_t(0xFF000100), size_t(0x30), size, n, n, size_t(0), tab, size_t(0), x2, size_t(0) })
                PutU32(out, uint32_t(w));
            return out;
        }

        Bytes ParentChunk(const char* name, const std::vector<Bytes>& children)
        {
            const size_t tab = Align(0x30 + 4 * children.size(), 16);
            Bytes offs, body;
            for (const Bytes& c : children)
            {
                PutU32(offs, uint32_t(tab + body.size()));
                Append(body, c);
            }
            Bytes out = ChunkHeader(name, tab + body.size(), children.size(), 0x30);
            PadTo(offs, tab - 0x30);
            Append(out, offs);
            Append(out, body);
            return out;
        }

        // The Hie chunk of nodes, each record but the last padded to 16 bytes.
        Bytes HieChunk(const std::vector<Node>& nodes)
        {
            std::vector<Bytes> records;
            for (size_t k = 0; k < nodes.size(); ++k)
            {
                const Node& n = nodes[k];
                Bytes r;
                for (const double v : n.m)
                    PutF32(r, v);
                PutU16(r, n.a);
                PutU16(r, uint16_t(int16_t(n.parent)));
                PutU16(r, uint32_t(n.children.size()));
                for (const uint32_t c : n.children)
                    PutU16(r, c);
                if (k + 1 < nodes.size())
                    PadTo(r, Align(r.size(), 16));
                records.push_back(std::move(r));
            }
            return ParentChunk("Hie", records);
        }

        // A geometry as DOA4 writes it: one stream (three copies of it when the CPU writes it). An alias (aliasObject's
        // geometry aliasDecl) has no vertex buffers of its own: its stream names that geometry's, at their stride, which is
        // how the breast motion's morph writes geometries of other objects (tnmodel.py's Decl).
        struct Decl
        {
            std::array<uint32_t, 12> words{};
            std::vector<Element> elements;
            std::vector<Bytes> vbs;
            Bytes ib;
            std::vector<uint16_t> sourceIndices, indices;
            int64_t aliasObject = -1;
            uint32_t aliasDecl = 0, aliasStride = 0;
            bool packed = false; // its buffers kPack bytes apart rather than on pages of their own (WriteTpr)

            Bytes Record(uint32_t index, uint32_t firstVb) const
            {
                std::array<uint32_t, 12> w = words;
                w[1] = 1;
                w[2] = index;
                Bytes body;
                const auto element = [&](uint32_t s, uint32_t o, uint32_t t, uint32_t u, uint32_t i) {
                    PutU16(body, s);
                    PutU16(body, o);
                    PutU32(body, t);
                    for (const uint32_t v : { 0u, u, i, 0u })
                        body.push_back(uint8_t(v));
                };
                for (const Element& e : elements)
                    element(e.stream, e.offset, e.type, e.usage, e.index);
                element(0xFF, 0, 0xFFFFFFFF, 0, 0);
                const size_t size = Align(0x30 + body.size(), 16);
                w[0] = uint32_t(size);
                w[4] = uint32_t(elements.size() + 1);
                Bytes out;
                for (const uint32_t v : w)
                    PutU32(out, v);
                Append(out, body);
                PadTo(out, size);
                for (const uint32_t v : { firstVb, aliasObject >= 0 ? aliasStride : Stride(elements), 0u, 0u })
                    PutU32(out, v);
                return out;
            }
        };

        struct Obj
        {
            // An object after the model's: no geometry, mesh or palette yet; its ObjGeo's flag word 2 and own index, its
            // ObjInfo's own index (tin03's chain objects'). Its centre, lists and pre-pass come from the meshes it's
            // given (tnmodel.py's Obj(None, k)).
            explicit Obj(size_t k)
            {
                flags.assign(16, 0);
                flags[1] = 2;
                for (size_t b = 0; b < 4; ++b)
                    flags[4 + b] = uint8_t(k >> (24 - 8 * b));
                infoHead.assign(96, 0);
                const uint32_t words[5] = { 0x10001, uint32_t(k), 0, 0, 1 };
                for (size_t w = 0; w < 5; ++w)
                    for (size_t b = 0; b < 4; ++b)
                        infoHead[4 * w + b] = uint8_t(words[w] >> (24 - 8 * b));
                // Float 7 (word 19), 1.0.
                infoHead[76] = 0x3F;
                infoHead[77] = 0x80;
            }

            Obj(const Model& m, size_t k)
            {
                const ObjectInfo& o = m.objects[k];
                flags = o.flags;
                meshes = o.meshes;
                infoHead = o.infoHead;
                infoPalette = o.infoPalette;
                info = o.info;
                palette = o.palette;
                for (const DeclInfo& d : o.decls)
                {
                    if (d.streams.size() != 1)
                        Fail("a DOA4 model has one stream per geometry");
                    decls.push_back({ d.words, d.elements, m.DeclVbs(d), m.Ib(d.words[2]), {}, {} });
                }
            }

            Bytes flags, infoHead, infoPalette;
            std::vector<Bytes> meshes, info;
            std::vector<uint32_t> palette;
            std::vector<Decl> decls;
            bool changed = false;
        };

        // An XPR2 .tpr from objects, the Hie chunk's bytes, texture headers and the texture data placed before them.
        Bytes WriteTpr(const std::vector<Obj>& objs, const Bytes& hie, const std::vector<Bytes>& texHeaders, const Bytes& texData)
        {
            // Each geometry's first vertex buffer, in the order they're written; an alias names the one of the geometry it
            // aliases, which may come after it, and adds none.
            std::map<std::pair<uint64_t, uint64_t>, uint32_t> first;
            uint32_t vbCount = 0;
            for (size_t k = 0; k < objs.size(); ++k)
                for (size_t li = 0; li < objs[k].decls.size(); ++li)
                    if (objs[k].decls[li].aliasObject < 0)
                    {
                        first[{ k, li }] = vbCount;
                        vbCount += uint32_t(objs[k].decls[li].vbs.size());
                    }
            uint32_t declIndex = 0;
            std::vector<std::pair<const Bytes*, bool>> vbsAll, ibsAll;
            std::vector<Bytes> geo, info;
            for (size_t k = 0; k < objs.size(); ++k)
            {
                const Obj& o = objs[k];
                std::vector<Bytes> records;
                for (size_t li = 0; li < o.decls.size(); ++li)
                {
                    const Decl& d = o.decls[li];
                    const auto at = first.find(d.aliasObject >= 0 ? std::pair<uint64_t, uint64_t>{ uint64_t(d.aliasObject), d.aliasDecl }
                                                                   : std::pair<uint64_t, uint64_t>{ k, li });
                    if (at == first.end())
                        Fail("an alias of object " + std::to_string(d.aliasObject) + "'s geometry " + std::to_string(d.aliasDecl) +
                            ", which isn't one of its own");
                    records.push_back(d.Record(declIndex, at->second));
                    ++declIndex;
                    if (d.aliasObject < 0)
                        for (const Bytes& vb : d.vbs)
                            vbsAll.push_back({ &vb, d.packed });
                    ibsAll.push_back({ &d.ib, d.packed });
                }
                const size_t dtab = Align(0x30 + 4 * records.size(), 16);
                Bytes offs, body;
                for (const Bytes& r : records)
                {
                    PutU32(offs, uint32_t(dtab + body.size()));
                    Append(body, r);
                }
                Bytes geodecl = ChunkHeader("GeoDecl", dtab + body.size(), records.size(), 0x30);
                PadTo(offs, dtab - 0x30);
                Append(geodecl, offs);
                Append(geodecl, body);
                const size_t gdAt = Align(0x40 + 4 * o.meshes.size(), 16);
                Bytes moffs, mbody;
                for (const Bytes& r : o.meshes)
                {
                    PutU32(moffs, uint32_t(gdAt + geodecl.size() + mbody.size()));
                    Append(mbody, r);
                }
                Bytes g = ChunkHeader("ObjGeo", gdAt + geodecl.size() + mbody.size(), o.meshes.size(), 0x40, gdAt);
                Append(g, o.flags);
                PadTo(moffs, gdAt - 0x40);
                Append(g, moffs);
                Append(g, geodecl);
                Append(g, mbody);
                geo.push_back(std::move(g));
                const size_t tab = 0x90 + o.infoPalette.size();
                const size_t it = Align(tab + 4 * o.info.size(), 16);
                Bytes ioffs, ibody;
                for (const Bytes& r : o.info)
                {
                    PutU32(ioffs, uint32_t(it + ibody.size()));
                    Append(ibody, r);
                }
                Bytes i = ChunkHeader("ObjInfo", it + ibody.size(), o.info.size(), tab);
                Append(i, o.infoHead);
                Append(i, o.infoPalette);
                PadTo(ioffs, it - tab);
                Append(i, ioffs);
                Append(i, ibody);
                info.push_back(std::move(i));
            }
            // Each buffer on a page of its own, as DOA4's own models put them, vertex buffers first; then the packed ones (a
            // twin's moving part's three copies and index buffer, an alias's index buffer), kPack bytes apart from a page of
            // their own (tnmodel.py's write_tpr).
            Bytes data = texData;
            std::vector<size_t> vbAt(vbsAll.size()), ibAt(ibsAll.size());
            bool packing = false;
            const auto place = [&](const Bytes& b, bool packed) {
                const size_t at = Align(data.size(), packed && packing ? kPack : 0x1000);
                packing = packing || packed;
                PadTo(data, at);
                Append(data, b);
                return at;
            };
            for (const bool packed : { false, true })
            {
                for (size_t i = 0; i < vbsAll.size(); ++i)
                    if (vbsAll[i].second == packed)
                        vbAt[i] = place(*vbsAll[i].first, packed);
                for (size_t i = 0; i < ibsAll.size(); ++i)
                    if (ibsAll[i].second == packed)
                        ibAt[i] = place(*ibsAll[i].first, packed);
            }
            std::vector<Bytes> vbHeaders, ibHeaders;
            for (size_t i = 0; i < vbsAll.size(); ++i)
            {
                Bytes h;
                for (const uint32_t v : { 0x00010001u, 0u, 0xFFFF0000u, uint32_t(vbAt[i]) | 3, uint32_t(((vbsAll[i].first->size() / 4) << 2) | 2) })
                    PutU32(h, v);
                vbHeaders.push_back(std::move(h));
            }
            for (size_t i = 0; i < ibsAll.size(); ++i)
            {
                Bytes h;
                for (const uint32_t v : { 0x00020001u, 0u, 0xFFFF0000u, uint32_t(ibAt[i]), uint32_t(ibsAll[i].first->size()) })
                    PutU32(h, v);
                ibHeaders.push_back(std::move(h));
            }
            PadTo(data, Align(data.size(), 0x800));
            const uint32_t ntex = uint32_t(texHeaders.size()), nvb = uint32_t(vbHeaders.size()), nib = uint32_t(ibHeaders.size());
            Bytes user0;
            for (const uint32_t v : { 7u, 4u, ntex, 4u, nvb, 4 + ntex, nib, 4 + ntex + nvb, 1u, 2u, 3u, 16u })
                PutU32(user0, v);
            std::vector<std::pair<const char*, Bytes>> pieces;
            pieces.push_back({ "USER", user0 });
            pieces.push_back({ "USER", ParentChunk("MdlGeo", geo) });
            pieces.push_back({ "USER", ParentChunk("MdlInfo", info) });
            pieces.push_back({ "USER", hie });
            for (const Bytes& h : texHeaders)
                pieces.push_back({ "TX2D", h });
            for (const Bytes& h : vbHeaders)
                pieces.push_back({ "VBUF", h });
            for (const Bytes& h : ibHeaders)
                pieces.push_back({ "IBUF", h });
            const size_t tableEnd = 16 + pieces.size() * 16;
            size_t at = tableEnd;
            Bytes entries, blob;
            for (const auto& [kind, piece] : pieces)
            {
                if (strcmp(kind, "USER") == 0)
                {
                    PadTo(blob, blob.size() + (Align(at, 16) - at));
                    at = Align(at, 16);
                }
                entries.insert(entries.end(), kind, kind + 4);
                PutU32(entries, uint32_t(at - 12));
                PutU32(entries, uint32_t(piece.size()));
                PutU32(entries, uint32_t(tableEnd - 12));
                Append(blob, piece);
                at += piece.size();
            }
            const size_t headerEnd = Align(at, 0x1000);
            Bytes out = { 'X', 'P', 'R', '2' };
            PutU32(out, uint32_t(headerEnd - 12));
            PutU32(out, uint32_t(data.size()));
            PutU32(out, uint32_t(pieces.size()));
            Append(out, entries);
            Append(out, blob);
            PadTo(out, headerEnd);
            Append(out, data);
            return out;
        }

        // --- conversion ---------------------------------------------------------------------------------------------

        // DOAX2's body rig (tnmodel.py's RIG): the 37 nodes of a body's skeleton and of each of a swimsuit's fits, in
        // the order of their node indices. Side A is +x.
        enum Role : int
        {
            kPelvis,
            kChest,
            kHead,
            kSideA, // the 16 roles of _rig_side, in its order
            kNeck = kSideA + 16,
            kSideB,
            kSpine2 = kSideB + 16,
            kRoles,
        };
        enum SideRole : int
        {
            kAnkleSkin,
            kShoulderTwin,
            kClavicle,
            kElbowSkin,
            kEye,
            kFoot,
            kForearm,
            kHand,
            kToeSkin,
            kThigh,
            kKneeSkin,
            kHipSkin,
            kShin,
            kUpperArm,
            kToe,
            kWristSkin,
            kSideRoles,
        };
        constexpr const char* kSideNames[kSideRoles] = { "ankle skin", "shoulder twin", "clavicle", "elbow skin", "eye", "foot",
            "forearm", "hand", "toe skin", "thigh", "knee skin", "hip skin", "shin", "upper arm", "toe", "wrist skin" };
        // Each side role's parent: a side role, or (-1 - a main role) for the chest and the head.
        constexpr int kSideParents[kSideRoles] = { kFoot, kUpperArm, -1 - kChest, kForearm, -1 - kHead, kShin, kUpperArm, kForearm,
            kToe, -1 - kPelvis, kShin, kThigh, kThigh, kClavicle, kFoot, kHand };

        int Side(int side, int role)
        {
            return (side ? kSideB : kSideA) + role;
        }

        // A role's side (0 for A, 1 for B) and its side role, or -1 for the main roles.
        int SideOf(int r)
        {
            return r >= kSideA && r < kNeck ? 0 : r >= kSideB && r < kSpine2 ? 1 : -1;
        }
        int SideRoleOf(int r)
        {
            return r - Side(SideOf(r), 0);
        }

        std::string RoleName(int r)
        {
            switch (r)
            {
            case kPelvis:
                return "pelvis";
            case kChest:
                return "chest";
            case kHead:
                return "head";
            case kNeck:
                return "neck";
            case kSpine2:
                return "spine2";
            }
            return std::string(kSideNames[SideRoleOf(r)]) + (SideOf(r) ? " B" : " A");
        }

        int RoleParent(int r)
        {
            switch (r)
            {
            case kPelvis:
                return -1;
            case kChest:
                return kSpine2;
            case kHead:
                return kNeck;
            case kNeck:
                return kChest;
            case kSpine2:
                return kPelvis;
            }
            const int side = SideOf(r), p = kSideParents[SideRoleOf(r)];
            return p >= 0 ? Side(side, p) : -1 - p;
        }

        // DOA4's joints, the draw program's joint IDs (tnmodel.py's CHEST, HEAD, PELVIS, LIMB_JOINTS, EYE_JOINTS and
        // TWIST_SKIN): the chest, the head at the neck's base, the pelvis, each side's limbs, the eyes, and the forearms
        // skinned between themselves and their twist.
        constexpr int kJointChest = 0, kJointHead = 1, kJointPelvis = 2;
        constexpr int kLimbJoints[2][kSideRoles] = {
            { 0, 0, 0, 0, 0, 3, 4, 5, 0, 6, 0, 0, 7, 8, 0, 0 },
            { 0, 0, 0, 0, 0, 9, 10, 11, 0, 12, 0, 0, 13, 14, 0, 0 },
        };
        constexpr int kEyeJoints[] = { 17, 21 };
        int TwistSkin(int joint)
        {
            return joint == 4 ? 32 : joint == 10 ? 33 : -1;
        }
        // A skinned joint's second matrix, by its parent's joint (tnmodel.py's PARENT); -1 for none.
        int Parent(int j)
        {
            constexpr int parents[15] = { 2, 0, -1, 7, 8, 4, 2, 6, 0, 13, 14, 10, 2, 12, 0 };
            return j >= 0 && j < 15 ? parents[j] : -1;
        }
        constexpr uint32_t kMaterialHand = 32;
        constexpr uint32_t kFormat8888 = 6;

        // A role's DOA4 joints (joint, its share of the role's weight) and where its retargeting offset comes from
        // (tnmodel.py's ROLE_MAP).
        struct RoleMap
        {
            std::vector<std::pair<int, double>> joints;
            enum class Offset
            {
                kJoint,
                kAs,
                kMean,
            } offset = Offset::kJoint;
            int a = 0, b = 0;
        };

        std::array<RoleMap, kRoles> MakeRoleMap()
        {
            using O = RoleMap::Offset;
            std::array<RoleMap, kRoles> out;
            const int thighs[2] = { Side(0, kThigh), Side(1, kThigh) }, arms[2] = { Side(0, kUpperArm), Side(1, kUpperArm) };
            out[kPelvis] = { { { kJointPelvis, 1.0 } }, O::kMean, thighs[0], thighs[1] };
            out[kChest] = { { { kJointChest, 1.0 } }, O::kMean, arms[0], arms[1] };
            out[kSpine2] = { { { kJointChest, 0.5 }, { kJointPelvis, 0.5 } }, O::kMean, kChest, kPelvis };
            out[kNeck] = { { { kJointHead, 1.0 } }, O::kJoint, 0, 0 };
            out[kHead] = { { { kJointHead, 1.0 } }, O::kAs, kNeck, 0 };
            for (int s = 0; s < 2; ++s)
            {
                for (const int limb : { kFoot, kForearm, kHand, kThigh, kShin, kUpperArm })
                    out[Side(s, limb)] = { { { kLimbJoints[s][limb], 1.0 } }, O::kJoint, 0, 0 };
                const std::pair<int, int> twins[] = { { kAnkleSkin, kFoot }, { kToe, kFoot }, { kToeSkin, kFoot }, { kKneeSkin, kShin },
                    { kHipSkin, kThigh }, { kShoulderTwin, kUpperArm }, { kElbowSkin, kForearm }, { kWristSkin, kHand } };
                for (const auto& [twin, limb] : twins)
                    out[Side(s, twin)] = { { { kLimbJoints[s][limb], 1.0 } }, O::kAs, Side(s, limb), 0 };
                out[Side(s, kClavicle)] = { { { kJointChest, 1.0 } }, O::kAs, kChest, 0 };
                out[Side(s, kEye)] = { { { kJointHead, 1.0 } }, O::kAs, kNeck, 0 };
            }
            return out;
        }

        const std::array<RoleMap, kRoles>& Roles()
        {
            static const std::array<RoleMap, kRoles> map = MakeRoleMap();
            return map;
        }

        // DOAX2's forearms, skinned by twist (tnmodel.py's TWIST and TWIST_SLOTS).
        bool IsTwist(int role)
        {
            return role == Side(0, kForearm) || role == Side(1, kForearm);
        }
        bool IsHand(int role)
        {
            return role == Side(0, kHand) || role == Side(1, kHand);
        }

        // A draw command (tnmodel.py's draw_program): its segment, op, joint and object.
        struct Command
        {
            int segment;
            uint32_t op, joint, object;
        };

        // A DOA4 catalog's draw program, its section 2: its commands that draw, walked by length.
        std::vector<Command> DrawProgram(const Bytes& cat)
        {
            const In in{ cat };
            if (cat.size() < 8 || memcmp(cat.data(), "CAT\0", 4) != 0)
                Fail("not a catalog");
            size_t k = in.U32(4), off = 0;
            for (;; k += 8)
            {
                if (in.U8(k) == 0)
                    Fail("the catalog has no draw program");
                if (in.U8(k + 2) == 2)
                {
                    off = in.U32(k + 4);
                    break;
                }
            }
            std::vector<Command> out;
            int segment = 0;
            for (; off < cat.size() && cat[off]; off += size_t(cat[off] >> 6) + 1)
            {
                const uint32_t op = cat[off];
                if (op <= 4)
                    segment = int(op);
                else if ((op == 0x90 || op == 0x91) && off + 3 <= cat.size())
                    out.push_back({ segment, op, cat[off + 1], cat[off + 2] });
            }
            return out;
        }

        bool IsRotated(const Matrix& w)
        {
            double worst = 0;
            for (const size_t k : { 0, 1, 2, 4, 5, 6, 8, 9, 10 })
                worst = std::max(worst, std::fabs(w[k] - ((k == 0 || k == 5 || k == 10) ? 1.0 : 0.0)));
            return worst > 1e-4;
        }

        double Dist3(const double* p, const double* q)
        {
            const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }

        // A DOAX2 body's or fit's nodes in the rig's order (the root and its descendants, by index), checked against it.
        std::vector<size_t> RigNodes(const Model& m, size_t root)
        {
            std::vector<size_t> nodes;
            for (size_t i = 0; i < m.hie.size(); ++i)
                if (m.Root(i) == root)
                    nodes.push_back(i);
            if (nodes.size() != kRoles)
                Fail("root " + std::to_string(root) + " has " + std::to_string(nodes.size()) + " nodes, not DOAX2's body rig's 37");
            std::map<size_t, int> role;
            for (size_t k = 0; k < nodes.size(); ++k)
                role[nodes[k]] = int(k);
            for (size_t k = 0; k < nodes.size(); ++k)
            {
                const int32_t p = m.hie[nodes[k]].parent;
                const auto it = p >= 0 ? role.find(size_t(p)) : role.end();
                const int parentRole = it == role.end() ? -1 : it->second;
                if (parentRole != RoleParent(int(k)))
                    Fail("node " + std::to_string(nodes[k]) + " isn't DOAX2's body rig's " + RoleName(int(k)) + ": its parent differs");
            }
            const std::vector<Matrix> w = m.World();
            for (const size_t n : nodes)
                if (IsRotated(w[n]))
                    Fail("not DOAX2's body rig: a rotated node, or side A not at +x");
            if (w[nodes[Side(0, kFoot)]][12] <= 0)
                Fail("not DOAX2's body rig: a rotated node, or side A not at +x");
            return nodes;
        }

        // A swimsuit fit of more nodes than DOAX2's body rig matched to the body's rig by structure (tnmodel.py's
        // struct_rig, which says how): its rig's nodes in the rig's order and its extra nodes in their order, or false.
        bool StructRig(const Model& m, size_t root, const Model& body, std::vector<size_t>& rig, std::vector<size_t>& extras)
        {
            const std::vector<Matrix> wb = body.World(), w = m.World();
            const std::vector<size_t> brig = RigNodes(body, body.Root(0));
            std::vector<size_t> nodes;
            for (size_t i = 0; i < m.hie.size(); ++i)
                if (m.Root(i) == root)
                    nodes.push_back(i);
            std::array<int64_t, kRoles> assigned;
            assigned.fill(-1);
            std::set<size_t> used;
            std::vector<int> pending;
            for (int r = 0; r < kRoles; ++r)
                pending.push_back(r);
            for (bool progress = true; !pending.empty() && progress;)
            {
                progress = false;
                for (const int role : std::vector<int>(pending))
                {
                    const int pr = RoleParent(role);
                    if (pr >= 0 && assigned[size_t(pr)] < 0)
                        continue;
                    const int64_t wantParent = pr >= 0 ? assigned[size_t(pr)] : -1;
                    std::vector<size_t> cands;
                    for (const size_t n : nodes)
                        if (!used.count(n) && m.hie[n].parent == wantParent && Dist3(&w[n][12], &wb[brig[size_t(role)]][12]) < 0.001)
                            cands.push_back(n);
                    if (cands.empty())
                        return false;
                    // A joint and its twins sharing a place: taken in the rig's order.
                    std::vector<int> same;
                    for (int r = 0; r < kRoles; ++r)
                        if (RoleParent(r) == pr && Dist3(&wb[brig[size_t(r)]][12], &wb[brig[size_t(role)]][12]) < 0.001)
                            same.push_back(r);
                    const size_t k = size_t(std::find(same.begin(), same.end(), role) - same.begin());
                    const size_t n = cands.size() <= k ? cands.back() : cands.size() == same.size() ? cands[k] : cands[0];
                    assigned[size_t(role)] = int64_t(n);
                    used.insert(n);
                    pending.erase(std::find(pending.begin(), pending.end(), role));
                    progress = true;
                }
            }
            if (!pending.empty())
                return false;
            for (const int64_t n : assigned)
                if (IsRotated(w[size_t(n)]))
                    return false;
            rig.assign(assigned.begin(), assigned.end());
            extras.clear();
            for (const size_t n : nodes)
                if (!used.count(n))
                    extras.push_back(n);
            return true;
        }

        // A swimsuit fit's rig nodes in the rig's order and its extra nodes: RigNodes' and none for a fit of DOAX2's 37
        // nodes, StructRig's for one of more (tnmodel.py's fit_rig).
        void FitRig(const Model& m, size_t root, const Model& body, std::vector<size_t>& rig, std::vector<size_t>& extras)
        {
            size_t count = 0;
            for (size_t i = 0; i < m.hie.size(); ++i)
                count += m.Root(i) == root;
            extras.clear();
            if (count == kRoles)
                rig = RigNodes(m, root);
            else if (!StructRig(m, root, body, rig, extras))
                Fail("root " + std::to_string(root) + " doesn't match the body's rig by structure");
        }

        // The role an extra node of a fit rides: its nearest ancestor's among the rig's nodes (tnmodel.py's extra_role).
        int ExtraRole(const Model& m, size_t n, const std::vector<size_t>& rig)
        {
            std::map<size_t, int> roleOf;
            for (size_t k = 0; k < rig.size(); ++k)
                roleOf[rig[k]] = int(k);
            int64_t a = int64_t(n);
            for (size_t steps = 0; !roleOf.count(size_t(a)); ++steps)
            {
                a = m.hie.at(size_t(a)).parent;
                if (a < 0 || steps > m.hie.size())
                    Fail("extra node " + std::to_string(n) + " outside the rig");
            }
            return roleOf[size_t(a)];
        }

        // The swimsuit's fit for the body: the root whose rig's joints are each within 1 mm of the body's; or else the
        // first root of more nodes that matches the body's rig by structure (StructRig).
        size_t FittingRoot(const Model& body, const Model& suit)
        {
            const std::vector<Matrix> wb = body.World(), ws = suit.World();
            std::vector<const double*> joints;
            for (const size_t i : RigNodes(body, body.Root(0)))
                joints.push_back(&wb[i][12]);
            for (size_t r = 0; r < suit.hie.size(); ++r)
            {
                if (suit.hie[r].parent != -1)
                    continue;
                std::vector<const double*> fit;
                for (size_t i = 0; i < suit.hie.size(); ++i)
                    if (suit.Root(i) == r)
                        fit.push_back(&ws[i][12]);
                if (fit.size() != kRoles)
                    continue;
                bool all = true;
                for (const double* p : joints)
                {
                    double nearest = INFINITY;
                    for (const double* q : fit)
                        nearest = std::min(nearest, Dist3(p, q));
                    if (!(nearest < 0.001))
                    {
                        all = false;
                        break;
                    }
                }
                if (all)
                    return r;
            }
            for (size_t r = 0; r < suit.hie.size(); ++r)
            {
                if (suit.hie[r].parent != -1)
                    continue;
                size_t count = 0;
                for (size_t i = 0; i < suit.hie.size(); ++i)
                    count += suit.Root(i) == r;
                std::vector<size_t> rig, extras;
                if (count > kRoles && StructRig(suit, r, body, rig, extras))
                    return r;
            }
            Fail("none of the swimsuit's fits is the body's");
        }

        // Each role's retargeting offset: where DOA4's joint is minus where DOAX2's is.
        std::array<Vec3, kRoles> RigOffsets(const std::vector<Matrix>& wx, const std::vector<size_t>& nodes, const std::map<int, Vec3>& jointAt)
        {
            std::array<Vec3, kRoles> off{};
            std::array<bool, kRoles> done{};
            const auto get = [&](auto&& self, int r) -> const Vec3& {
                if (!done[size_t(r)])
                {
                    const RoleMap& map = Roles()[size_t(r)];
                    Vec3 v{};
                    switch (map.offset)
                    {
                    case RoleMap::Offset::kJoint:
                    {
                        const Vec3& j = jointAt.at(map.joints[0].first);
                        for (size_t k = 0; k < 3; ++k)
                            v[k] = j[k] - wx[nodes[size_t(r)]][12 + k];
                        break;
                    }
                    case RoleMap::Offset::kAs:
                        v = self(self, map.a);
                        break;
                    case RoleMap::Offset::kMean:
                    {
                        const Vec3 a = self(self, map.a), b = self(self, map.b);
                        for (size_t k = 0; k < 3; ++k)
                            v[k] = (a[k] + b[k]) / 2;
                        break;
                    }
                    }
                    off[size_t(r)] = v;
                    done[size_t(r)] = true;
                }
                return off[size_t(r)];
            };
            for (int r = 0; r < kRoles; ++r)
                get(get, r);
            return off;
        }

        // How many blend weights an object's draw reads: the most among its geometries' formats.
        uint32_t WeightCount(const ObjectInfo& obj)
        {
            uint32_t n = 0;
            for (const DeclInfo& d : obj.decls)
                for (const Element& e : d.elements)
                    if (e.usage == kBlendWeight && e.index == 0)
                    {
                        const uint32_t f = e.type & 0x3F;
                        n = std::max(n, f == 37 || f == 31 ? 2u : f == 57 ? 3u : f == 38 || f == 32 ? 4u : 0u);
                    }
            return n;
        }

        struct Volume
        {
            Vec3 c, e;
            double r;
        };

        Volume VolumeOf(const std::vector<Vec3>& points)
        {
            if (points.empty())
                Fail("a mesh without vertices");
            Vec3 lo = points[0], hi = points[0];
            for (const Vec3& p : points)
                for (size_t k = 0; k < 3; ++k)
                {
                    if (p[k] < lo[k])
                        lo[k] = p[k];
                    if (p[k] > hi[k])
                        hi[k] = p[k];
                }
            Volume v{};
            for (size_t k = 0; k < 3; ++k)
            {
                v.c[k] = (lo[k] + hi[k]) / 2;
                v.e[k] = (hi[k] - lo[k]) / 2;
            }
            v.r = Dist3(points[0].data(), v.c.data());
            for (const Vec3& p : points)
                v.r = std::max(v.r, Dist3(p.data(), v.c.data()));
            return v;
        }

        void PutVolume(Bytes& out, const Volume& v)
        {
            for (const double x : { v.c[0], v.c[1], v.c[2], v.r, v.c[0], v.c[1], v.c[2], 1.0, v.e[0], v.e[1], v.e[2], 0.0 })
                PutF32(out, x);
        }

        // A mesh's info record: its index, its volume, and the list DOA4 draws it in (the third word; the object's info
        // word 7 must name that list too, see Assemble). 8 for a mesh drawn blended (its record's word 20 is 1): the late
        // list, after every opaque draw, as DOA4's own blended meshes are (1,522 of its 1,552), so that the skin behind
        // it is drawn first. 2 otherwise: the inline list, in its object's place in the fighter's order, where a blended
        // mesh writes its depth over skin drawn later and shows what was drawn before through it. A mesh drawn late is also
        // drawn before the late list with its depth writes off (the fifth word, +16, and the object's info word 8: list
        // +96) where `pre` says so, as DOAX2's own record for it does (Assemble): so that a far sheer layer shows through a
        // near one.
        Bytes InfoRecord(uint32_t index, const std::vector<Vec3>& points, const Bytes& rec, bool pre = false)
        {
            Bytes out;
            const uint32_t when = MeshWord(rec, 20) == 1 ? 8u : 2u;
            for (const uint32_t v : { index, 1u, when, 0u, pre && when == 8 ? 1u : 0u, 0u, 0u, 0u })
                PutU32(out, v);
            PutVolume(out, VolumeOf(points));
            return out;
        }

        using Strips = std::vector<std::vector<uint16_t>>;

        // Strips as one strip joined by degenerate triangles, each strip starting at an even place so that its triangles
        // keep their winding; one of fewer than three vertices draws nothing and goes (tnmodel.py's join_strips).
        std::vector<uint16_t> JoinStrips(const Strips& strips)
        {
            std::vector<uint16_t> out;
            for (const auto& s : strips)
            {
                if (s.size() < 3)
                    continue;
                if (!out.empty())
                {
                    out.push_back(out.back());
                    out.push_back(s[0]);
                    if (out.size() % 2)
                        out.push_back(s[0]);
                }
                out.insert(out.end(), s.begin(), s.end());
            }
            return out;
        }

        // Strips separated by primitive restarts as one strip joined by degenerate triangles (JoinStrips).
        std::vector<uint16_t> Stitch(const uint16_t* indices, size_t count)
        {
            Strips strips(1);
            for (size_t k = 0; k < count; ++k)
            {
                if (indices[k] == 0xFFFF)
                    strips.emplace_back();
                else
                    strips.back().push_back(indices[k]);
            }
            return JoinStrips(strips);
        }

        // A palette entry's weight going to a slot of the target's joint set, with its share.
        using Slots = std::vector<std::vector<std::pair<size_t, double>>>;

        // The elements of a DOAX2 geometry ConvertDecl keeps: stream 0's position, normal, tangent and UV0-2, in DOA4's
        // order (tnmodel.py's _kept_elements).
        std::vector<Element> KeptElements(const DeclInfo& d)
        {
            std::vector<Element> keep;
            for (const Element& e : d.elements)
                if (e.stream == 0 && e.index == 0 && (e.usage == kPosition || e.usage == kNormal || e.usage == kTangent))
                    keep.push_back(e);
            for (const Element& e : d.elements)
                if (e.stream == 0 && e.usage == kTexCoord && e.index <= 2)
                    keep.push_back(e);
            const auto order = [](const Element& e) {
                return std::pair<int, uint32_t>(e.usage == kPosition ? 0 : e.usage == kNormal ? 1 : e.usage == kTexCoord ? 2 : 3, e.index);
            };
            std::stable_sort(keep.begin(), keep.end(), [&](const Element& a, const Element& b) { return order(a) < order(b); });
            return keep;
        }

        // A skinned vertex's weights are divided by their sum where it's off 1 by more than this (tnmodel.py's WEIGHT_SUM).
        constexpr double kWeightSum = 1e-4;

        // A DOAX2 geometry as a DOA4 one (tnmodel.py's convert_decl): stream 0's positions, normals, UV0-2 and tangents
        // as floats, and `count` blend weights, each palette entry's going to its slots; each entry's retargeting
        // offset in `offs`; each vertex then moved by its `shift`, if any (NeckFit). A skinned vertex's weights are first
        // divided by their sum where it's off 1 by more than kWeightSum: DOAX2's sometimes aren't 1, which both games'
        // shaders cancel (the projection's divide), but the displacement scaled with them (cracks, slivers metres long;
        // analysis/doax2_swimsuits.md, Milestones 18 and 19). The sum is added in order, as tnmodel.py adds it. With `uv1`
        // (an element of the geometry's stream 0: material 59's UV set 3, PatternMap), its values go in UV set 1's place.
        Decl ConvertDecl(const Model& m, const DeclInfo& d, const Matrix& at, const Vec3& origin, const std::vector<Vec3>& offs,
            const Slots& slots, uint32_t count, std::vector<Vec3>& points, const std::vector<Vec3>* shift = nullptr, const Element* uv1 = nullptr)
        {
            if (shift && shift->size() != d.vertices)
                Fail("a shift for each vertex but the geometry's");
            const std::vector<Element> keep = KeptElements(d);
            std::vector<Element> blend;
            for (const Element& e : d.elements)
                if (e.stream == 0 && e.usage == kBlendWeight && e.index == 0)
                    blend.push_back(e);
            if (offs.size() > 1 && blend.size() != 1)
                Fail("a skinned geometry without blend weights");
            Decl nd;
            uint32_t size = 0;
            for (const Element& e : keep)
            {
                const uint32_t n = e.usage == kTexCoord ? 2 : 3;
                nd.elements.push_back({ 0, size, n == 2 ? kFloat2 : kFloat3, e.usage, e.index });
                size += 4 * n;
            }
            if (count)
            {
                nd.elements.push_back({ 0, size, count == 2 ? kFloat2 : count == 3 ? kFloat3 : kFloat4, kBlendWeight, 0 });
                size += 4 * count;
            }
            const Bytes srcBytes = m.DeclVbs(d)[0];
            const In src{ srcBytes };
            const uint32_t st = Stride(d.elements, 0);
            Bytes out;
            for (uint32_t v = 0; v < d.vertices; ++v)
            {
                std::vector<double> w = offs.size() > 1 ? Decode(blend[0].type, src, size_t(v) * st + blend[0].offset) : std::vector<double>{ 1.0 };
                if (w.size() != offs.size())
                    Fail(std::to_string(w.size()) + " blend weights for a palette of " + std::to_string(offs.size()));
                if (offs.size() > 1)
                {
                    double total = 0.0;
                    for (const double x : w)
                        total += x;
                    if (total > 1e-6 && std::fabs(total - 1.0) > kWeightSum)
                        for (double& x : w)
                            x = x / total;
                }
                double disp[3] = { 0.0, 0.0, 0.0 };
                for (size_t j = 0; j < offs.size(); ++j)
                    for (size_t k = 0; k < 3; ++k)
                        disp[k] += w[j] * offs[j][k];
                for (const Element& e : keep)
                {
                    const Element& from = uv1 && e.usage == kTexCoord && e.index == 1 ? *uv1 : e;
                    std::vector<double> val = Decode(from.type, src, size_t(v) * st + from.offset);
                    const size_t n = e.usage == kTexCoord ? 2 : 3;
                    if (val.size() < n)
                        Fail("vertex format " + std::to_string(from.type & 0x3F) + " for usage " + std::to_string(e.usage));
                    val.resize(n);
                    if (e.usage == kPosition)
                    {
                        for (size_t k = 0; k < 3; ++k)
                        {
                            val[k] = val[k] + at[12 + k] + disp[k] - origin[k];
                            if (shift)
                                val[k] = val[k] + (*shift)[v][k];
                        }
                        CheckPlace({ val[0], val[1], val[2] });
                    }
                    for (const double x : val)
                        PutF32(out, x);
                }
                if (count)
                {
                    std::vector<double> nw(count, 0.0);
                    for (size_t j = 0; j < offs.size(); ++j)
                        for (const auto& [slot, share] : slots[j])
                            nw[slot] += w[j] * share;
                    for (const double x : nw)
                        PutF32(out, x);
                }
            }
            uint32_t uvs = 0;
            for (const Element& e : nd.elements)
                uvs += e.usage == kTexCoord;
            nd.words = { 0, 1, 0, 0, 0, d.vertices, uvs, 0, 0, 0, 0, 0 };
            points.clear();
            for (uint32_t v = 0; v < d.vertices; ++v)
            {
                const In o{ out };
                points.push_back({ o.F32(size_t(v) * size), o.F32(size_t(v) * size + 4), o.F32(size_t(v) * size + 8) });
            }
            PadTo(out, Align(out.size(), 32));
            nd.vbs.push_back(std::move(out));
            const Bytes ib = m.Ib(d.words[2]);
            for (size_t k = 0; k + 1 < ib.size(); k += 2)
                nd.sourceIndices.push_back(uint16_t(ib[k] << 8 | ib[k + 1]));
            return nd;
        }

        // A DOA4 costume as the frame a swimsuit is converted into (tnmodel.py's Frame): its program's joints, each
        // joint's first object drawn rigid and first drawn skinned in the first segment, and each joint's place.
        struct Frame
        {
            Frame(const Model& base, const Bytes& cat) : program(DrawProgram(cat))
            {
                for (const Command& c : program)
                    if (c.segment == 0)
                        (c.op == 0x90 ? rigid : skinned).emplace(int(c.joint), c.object);
                for (const Command& c : program)
                    twist = twist || (c.op == 0x90 && (c.joint == 24 || c.joint == 25)) || (c.op == 0x91 && (c.joint == 32 || c.joint == 33));
                const std::vector<Matrix> w = base.World();
                for (size_t i = 0; i < base.hie.size(); ++i)
                    objNode.emplace(base.hie[i].a, i);
                for (const std::map<int, uint32_t>* table : { &rigid, &skinned })
                    for (const auto& [j, o] : *table)
                    {
                        const auto node = objNode.find(o);
                        if (node == objNode.end() || o >= base.objects.size())
                            Fail("the costume's program draws object " + std::to_string(o) + ", which no node carries");
                        if (IsRotated(w[node->second]))
                            Fail("the costume's object " + std::to_string(o) + " (joint " + std::to_string(j) + ") is rotated");
                        at.emplace(j == 32 ? 4 : j == 33 ? 10 : j, Vec3{ w[node->second][12], w[node->second][13], w[node->second][14] });
                    }
                for (int j = 0; j < 15; ++j)
                {
                    if (!at.count(j))
                        Fail("the costume's program draws nothing on joint " + std::to_string(j));
                    if (j != kJointHead && !rigid.count(j) && !skinned.count(TwistSkin(j)))
                        Fail("the costume's program draws nothing rigid on joint " + std::to_string(j));
                }
            }

            // The object and joint for a part whose vertices move with the joints `need` (sorted); false if none.
            bool Target(const std::vector<int>& need, uint32_t& object, int& joint) const
            {
                if (need.size() == 1)
                {
                    for (const std::map<int, uint32_t>* table : { &rigid, &skinned })
                        if (const auto it = table->find(need[0]); it != table->end())
                        {
                            object = it->second;
                            joint = need[0];
                            return true;
                        }
                    return false;
                }
                for (const auto& [j, o] : skinned)
                {
                    if (Parent(j) < 0)
                        continue;
                    if (std::all_of(need.begin(), need.end(), [&](int q) { return q == j || q == Parent(j); }))
                    {
                        object = o;
                        joint = j;
                        return true;
                    }
                }
                return false;
            }

            std::vector<Command> program;
            std::map<int, uint32_t> rigid, skinned;
            bool twist = false;
            std::map<uint32_t, size_t> objNode;
            std::map<int, Vec3> at;
        };

        // The role whose retargeting offset a part's palette entry `r` takes, the part going on `joint`'s set: its own,
        // but a forearm entry on its wrist's set where the frame twist-skins that forearm takes the wrist's (the hand's)
        // (tnmodel.py's _offset_role, which says why).
        int OffsetRole(int r, int joint, const Frame& frame)
        {
            if (IsTwist(r))
            {
                const int side = SideOf(r);
                if (joint == kLimbJoints[side][kHand] && frame.skinned.count(TwistSkin(kLimbJoints[side][kForearm])))
                    return Side(side, kHand);
            }
            return r;
        }

        // A texture's fetch constant and its data: its base level's, and its mips' when they have an address of
        // their own (tnmodel.py's texture_regions).
        struct Texture
        {
            std::vector<uint32_t> fetch;
            Bytes base, mips;
            bool hasMips = false;
        };

        std::vector<Texture> TextureRegions(const Model& m)
        {
            std::vector<std::vector<uint32_t>> fetches;
            for (const Resource& r : m.tex)
                fetches.push_back(m.Fetch(r));
            std::set<uint32_t> unique;
            for (const auto& f : fetches)
            {
                unique.insert(f[1] & 0xFFFFF000);
                if (f[5] & 0xFFFFF000)
                    unique.insert(f[5] & 0xFFFFF000);
            }
            std::vector<uint32_t> starts(unique.begin(), unique.end());
            starts.push_back(m.FirstVb());
            const auto region = [&](uint32_t at) {
                const size_t next = starts[size_t(std::find(starts.begin(), starts.end(), at) - starts.begin()) + 1];
                return m.in.Slice(m.dataBase + at, m.dataBase + std::max<size_t>(at, next));
            };
            std::vector<Texture> out;
            for (const auto& f : fetches)
            {
                Texture t{ f, region(f[1] & 0xFFFFF000), {}, (f[5] & 0xFFFFF000) != 0 };
                if (t.hasMips)
                    t.mips = region(f[5] & 0xFFFFF000);
                out.push_back(std::move(t));
            }
            return out;
        }

        // A texel's byte offset in a Xenos tiled 2D texture of `pitch` texels a row, 2^log2Bpp bytes a texel.
        size_t TiledOffset(uint32_t x, uint32_t y, uint32_t pitch, uint32_t log2Bpp)
        {
            uint32_t macro = ((y >> 5) * (pitch >> 5)) << (log2Bpp + 7);
            uint32_t micro = ((y & 6) << 2) << log2Bpp;
            const uint32_t outer = macro + ((micro & ~0xFu) << 1) + (micro & 0xF) + ((y & 8) << (3 + log2Bpp)) + ((y & 1) << 4);
            macro = (x >> 5) << (log2Bpp + 7);
            micro = (x & 7) << log2Bpp;
            const uint32_t off = outer + macro + ((micro & ~0xFu) << 1) + (micro & 0xF);
            return ((off & ~0x1FFu) << 3) + ((off & 0x1C0) << 2) + (off & 0x3F) + ((y & 16) << 7) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6);
        }

        uint32_t TexWidth(const std::vector<uint32_t>& f)
        {
            return (f[2] & 0x1FFF) + 1;
        }
        uint32_t TexHeight(const std::vector<uint32_t>& f)
        {
            return ((f[2] >> 13) & 0x1FFF) + 1;
        }
        uint32_t TexPitch(const std::vector<uint32_t>& f)
        {
            return ((f[0] >> 22) & 0x1FF) * 32;
        }

        // Whether Halve can shrink a texture: tiled 8888, one level, at least 64 texels each way.
        bool Halvable(const Texture& t)
        {
            const std::vector<uint32_t>& f = t.fetch;
            const uint32_t w = TexWidth(f), h = TexHeight(f);
            return (f[1] & 0x3F) == kFormat8888 && (f[0] >> 31) && !t.hasMips && !((f[4] >> 6) & 0xF) && w >= 64 && h >= 64 && !((w | h) & 1) &&
                TexPitch(f) >= w;
        }

        // A tiled 8888 texture at half its width and height, each texel the rounded mean of the four it replaces.
        void Halve(Texture& t)
        {
            std::vector<uint32_t>& f = t.fetch;
            const uint32_t w = TexWidth(f), h = TexHeight(f), pitch = TexPitch(f);
            const uint32_t nw = w / 2, nh = h / 2, npitch = uint32_t(Align(nw, 32));
            Bytes out(Align(size_t(npitch) * Align(nh, 32) * 4, 0x1000), 0);
            for (uint32_t y = 0; y < nh; ++y)
                for (uint32_t x = 0; x < nw; ++x)
                {
                    size_t a[4];
                    for (uint32_t k = 0; k < 4; ++k)
                    {
                        a[k] = TiledOffset(2 * x + (k & 1), 2 * y + (k >> 1), pitch, 2);
                        if (a[k] + 4 > t.base.size())
                            Fail("a texture's data ends early");
                    }
                    const size_t o = TiledOffset(x, y, npitch, 2);
                    for (size_t c = 0; c < 4; ++c)
                        out[o + c] = uint8_t((t.base[a[0] + c] + t.base[a[1] + c] + t.base[a[2] + c] + t.base[a[3] + c] + 2) / 4);
                }
            f[0] = (f[0] & ~(0x1FFu << 22)) | (npitch / 32) << 22;
            f[2] = (f[2] & ~0x3FFFFFFu) | (nw - 1) | (nh - 1) << 13;
            t.base = std::move(out);
        }

        // Appends a texture's data at 4 KB boundaries and returns its fetch constant relocated.
        std::vector<uint32_t> PlaceTexture(Bytes& data, const Texture& t)
        {
            std::vector<uint32_t> f = t.fetch;
            size_t at = Align(data.size(), 0x1000);
            PadTo(data, at);
            Append(data, t.base);
            f[1] = (f[1] & 0xFFF) | uint32_t(at);
            if (t.hasMips)
            {
                at = Align(data.size(), 0x1000);
                PadTo(data, at);
                Append(data, t.mips);
                f[5] = (f[5] & 0xFFF) | uint32_t(at);
            }
            return f;
        }

        // A part: a DOAX2 node's geometries and where they go (tnmodel.py's parts): its source (the index of its model
        // among Assemble's sources), the object and joint, its weights' slots and count, and its origin.
        struct Part
        {
            const char* label;
            int source;
            const Model* m;
            size_t node;
            int role;
            const ObjectInfo* obj;
            std::vector<size_t> decls;
            std::map<uint32_t, std::vector<const Bytes*>> byDecl;
            Matrix at;
            std::vector<Vec3> offs;
            uint32_t target;
            int joint;
            Slots slots;
            std::set<int> folded;
            uint32_t count = 0;
            Vec3 origin{};
        };

        // A DOAX2 texture used, after halving: its key (its source, its index), size, and whether it can be halved again.
        struct UsedTexture
        {
            std::pair<int, size_t> key;
            size_t size;
            bool halvable;
        };

        // Hides every mesh but those `keep` (object index, mesh record) keeps, shrinking the geometries no kept mesh draws
        // and the CPU doesn't write (cloth) to one vertex, and those of `shrink` (CPU-written ones nothing writes any
        // more) to one vertex in each of their three copies: the textures the kept meshes draw (tnmodel.py's hide).
        template <typename Keep>
        std::set<uint32_t> Hide(std::vector<Obj>& objs, const Keep& keep, const std::set<std::pair<uint32_t, uint32_t>>& shrink = {})
        {
            std::set<uint32_t> keptTextures;
            for (uint32_t k = 0; k < objs.size(); ++k)
            {
                Obj& o = objs[k];
                std::set<uint32_t> visible;
                for (Bytes& rec : o.meshes)
                {
                    if (keep(k, rec))
                    {
                        visible.insert(MeshWord(rec, 2));
                        for (const auto& [s, t] : MeshTextures(rec))
                            if (t != 0xFFFFFFFF)
                                keptTextures.insert(t);
                    }
                    else
                        SetU32(rec, 20, 0);
                }
                for (size_t li = 0; li < o.decls.size(); ++li)
                {
                    Decl& d = o.decls[li];
                    if (!visible.count(uint32_t(li)) && (!d.words[8] || shrink.count({ k, uint32_t(li) })))
                    {
                        d.vbs.assign(d.words[8] ? 3 : 1, Bytes(Align(Stride(d.elements), 32), 0));
                        d.ib = Bytes(16, 0);
                        d.words[3] = 3;
                        d.words[5] = 1;
                    }
                }
            }
            return keptTextures;
        }

        // --- physics: DOA4's own moves the swimsuit's skirts and dresses (tnmodel.py's physics_plan, physics_catalog and
        // their helpers, which say how; analysis/doax2_swimsuits.md, Milestone 9) -------------------------------------

        // Whatever of the swimsuit's physics the converter can't take: the swimsuit stays as it was, rigid.
        struct PhysicsUnsupported : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        [[noreturn]] void Unsupported(const std::string& why)
        {
            throw PhysicsUnsupported(why);
        }

        constexpr size_t kRingSlots = 8, kObjectStreams = 32, kRingArena = 102400;
        // The rings a slot has room for where none of its lists has a swinging piece (type 0): its states past the array
        // of kRingSlots lie in type 0's memory (tnmodel.py's RING_ROOM; Milestone 27).
        constexpr size_t kRingRoom = 14;
        constexpr uint64_t kSlotArena = 204800; // the slot's whole arena (tnmodel.py's SLOT_ARENA)
        constexpr uint32_t kSpine = 23;
        constexpr uint32_t kRingFlags = 0x02 | 0x04 | 0x10 | 0x80 | 0x100;
        // The chains (type 1: Milestone 20; tnmodel.py's CHAIN_SLOTS ... CHAIN_KEY say what each is).
        constexpr size_t kChainSlots = 128;
        constexpr uint32_t kChainNodes = 24, kChainColliders = 9;
        constexpr size_t kFitLists[5] = { 4, 2, 1, 0, 3 };
        constexpr size_t kChainKey = size_t(1) << 20;
        constexpr size_t kChainDraws = 27;
        constexpr size_t kObjectWord = 0x7FF;
        constexpr int kRoleChain = -1; // a chain object's part's role (tnmodel.py's "chain")

        // The fit's chains can't be taken: they're left out, the rest of its physics kept.
        struct ChainsUnsupported : PhysicsUnsupported
        {
            explicit ChainsUnsupported(const std::string& why) : PhysicsUnsupported(why) {}
        };

        [[noreturn]] void NoChains(const std::string& why)
        {
            throw ChainsUnsupported(why);
        }

        std::string HexOf(uint64_t v)
        {
            static const char digits[] = "0123456789abcdef";
            std::string s;
            do
                s.insert(s.begin(), digits[v & 15]);
            while (v >>= 4);
            return "0x" + s;
        }

        std::string Thousands(uint64_t v)
        {
            std::string s = std::to_string(v);
            for (size_t k = s.size(); k > 3; k -= 3)
                s.insert(k - 3, ",");
            return s;
        }

        uint32_t PU32(const Bytes& b, uint64_t o)
        {
            if (o > b.size() || b.size() - o < 4)
                Unsupported("a reference out of the catalog (" + HexOf(o) + ")");
            return uint32_t(b[o]) << 24 | uint32_t(b[o + 1]) << 16 | uint32_t(b[o + 2]) << 8 | b[o + 3];
        }
        int32_t PI32(const Bytes& b, uint64_t o)
        {
            return int32_t(PU32(b, o));
        }
        double PF32(const Bytes& b, uint64_t o)
        {
            const uint32_t v = PU32(b, o);
            float f;
            memcpy(&f, &v, 4);
            return f;
        }
        uint8_t PU8(const Bytes& b, uint64_t o)
        {
            if (o >= b.size())
                Unsupported("a reference out of the catalog (" + HexOf(o) + ")");
            return b[o];
        }
        void PutU32At(Bytes& b, uint64_t o, uint32_t v)
        {
            PU32(b, o);
            SetU32(b, size_t(o), v);
        }
        // As struct.pack_into(">f"): rounded to nearest, a finite value too large for a float refused.
        void PutF32At(Bytes& b, uint64_t o, double v)
        {
            Bytes f;
            PutF32(f, v);
            PU32(b, o);
            std::copy(f.begin(), f.end(), b.begin() + ptrdiff_t(o));
        }
        void Add3(Bytes& b, uint64_t o, const Vec3& t)
        {
            const double x = PF32(b, o), y = PF32(b, o + 4), z = PF32(b, o + 8);
            PutF32At(b, o, x + t[0]);
            PutF32At(b, o + 4, y + t[1]);
            PutF32At(b, o + 8, z + t[2]);
        }
        void AddF(Bytes& b, uint64_t o, double v)
        {
            PutF32At(b, o, PF32(b, o) + v);
        }
        void Span(uint64_t lo, uint64_t hi, uint64_t at, uint64_t size, const char* what)
        {
            if (at < lo || at + size > hi)
                Unsupported(std::string(what) + " outside its block");
        }
        bool Named(const Bytes& b, uint64_t at, const char* name)
        {
            const size_t n = strlen(name);
            return at <= b.size() && b.size() - at >= n && memcmp(b.data() + at, name, n) == 0;
        }
        uint64_t A16(uint64_t v)
        {
            return (v + 15) & ~uint64_t(15);
        }

        // A DOA4 catalog's physics list (header +8): its place and its entries (type, offset from the list).
        uint64_t PhysicsList(const Bytes& cat, std::vector<std::pair<uint8_t, uint32_t>>& entries)
        {
            entries.clear();
            const uint64_t at = PU32(cat, 8);
            if (!at)
                return 0;
            for (;;)
            {
                const uint64_t e = at + 8 * entries.size();
                if (e + 8 > cat.size())
                    Unsupported("the frame's physics list runs past its catalog");
                if (cat[e] == 0xFF)
                    return at;
                entries.push_back({ cat[e], PU32(cat, e + 4) });
            }
        }

        // A tdpack's children (their places in the catalog, 0 for none) and its end.
        std::vector<uint64_t> TdPack(const Bytes& cat, uint64_t at, uint64_t& end)
        {
            if (!Named(cat, at, "tdpack"))
                Unsupported("not a tdpack");
            const uint32_t n = PU32(cat, at + 0x14), size = PU32(cat, at + 0x10), tab = PU32(cat, at + 0x20);
            if (n > 64)
                Unsupported("a tdpack of too many children");
            std::vector<uint64_t> kids;
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint32_t k = PU32(cat, at + tab + 4 * i);
                kids.push_back(k ? at + k : 0);
            }
            end = at + size;
            if (end > cat.size())
                Unsupported("a tdpack runs past its catalog");
            return kids;
        }

        // An object's vertex streams, counted over its geometries as the physics' references count them: each one's
        // geometry.
        std::vector<size_t> Streams(const ObjectInfo& obj)
        {
            std::vector<size_t> out;
            for (size_t li = 0; li < obj.decls.size(); ++li)
                out.insert(out.end(), obj.decls[li].streams.size(), li);
            return out;
        }

        // A type-2 record's blocks checked in its list's blob (tnmodel.py's _ring_blocks); not `strict`, a frame's own
        // ring's references alone are read, its flags and blocks let through.
        struct Ring
        {
            uint32_t cols = 0, rows = 0;
            std::array<uint32_t, 10> offs{};
            uint64_t groups = 0;
        };
        Ring RingBlocks(const Bytes& blob, uint64_t r, bool strict = true)
        {
            if (r + 96 > blob.size())
                Unsupported("a ring's record outside its list");
            Ring ring;
            ring.cols = blob[r + 6];
            ring.rows = blob[r + 7];
            const uint32_t flags = PU32(blob, r + 12);
            if (ring.cols < 1 || ring.cols > 30 || ring.rows < 1 || ring.rows > 24)
                Unsupported("a ring of " + std::to_string(ring.cols) + " x " + std::to_string(ring.rows));
            if (strict && (flags & ~(kRingFlags | 0xF0000000u)))
                Unsupported("a ring's flags " + HexOf(flags));
            for (size_t i = 0; i < 10; ++i)
                ring.offs[i] = PU32(blob, r + 56 + 4 * i);
            if (strict && (ring.offs[7] || ring.offs[8]))
                Unsupported("a ring with anchors from vertices or twist limits");
            const uint64_t n = blob.size();
            const uint64_t sizes[4] = { 4ull * ring.rows, 4ull * ring.cols, 4ull * ring.cols, 16ull * ring.cols };
            for (size_t k = 0; k < 4; ++k)
                if (ring.offs[k])
                    Span(0, n, ring.offs[k], sizes[k], "a ring's block");
            if (!ring.offs[3] || !ring.offs[4] || !ring.offs[5])
                Unsupported("a ring without anchors, references or colliders");
            ring.groups = uint64_t(ring.cols) * ring.rows;
            if (ring.offs[9])
            {
                if (!(flags & 0x80))
                    Unsupported("a ring's vertex offsets without their flag");
                ring.groups = 0;
                uint64_t q = ring.offs[9];
                for (uint64_t p = 0; p < uint64_t(ring.cols) * ring.rows; ++p)
                {
                    for (;;)
                    {
                        Span(0, n, q, 16, "a ring's vertex offsets");
                        if (PF32(blob, q) == 999.0)
                            break;
                        ++ring.groups;
                        q += 16;
                    }
                    q += 16;
                }
            }
            else if (flags & 0x80)
                Unsupported("a ring's vertex-offset flag without its offsets");
            return ring;
        }

        // A ring's vertex references (R+72): each word's place, up to `groups` groups or a group starting with -1.
        std::vector<uint64_t> RingRefs(const Bytes& blob, uint64_t at, uint64_t groups)
        {
            std::vector<uint64_t> out;
            for (uint64_t q = at, g = 0; g < groups; q += 4)
            {
                const uint32_t w = PU32(blob, q);
                if (w == 0xFFFFFFFF)
                    break;
                out.push_back(q);
                if (!(w & 1))
                    ++g;
                if (out.size() > 100000)
                    Unsupported("a ring's references don't end");
            }
            return out;
        }

        // A ring's colliders (R+76): each 28-byte entry's place, up to the one whose type is 0xFF.
        std::vector<uint64_t> Colliders(const Bytes& blob, uint64_t at)
        {
            std::vector<uint64_t> out;
            for (uint64_t c = at;; c += 28)
            {
                Span(0, blob.size(), c, 2, "a ring's collider");
                if (blob[c + 1] == 0xFF)
                    return out;
                Span(0, blob.size(), c, 28, "a ring's collider");
                out.push_back(c);
                if (out.size() > 256)
                    Unsupported("a ring's colliders don't end");
            }
        }

        // Moves a ring's collider by d (in its joint's frame).
        void MoveCollider(Bytes& blob, uint64_t c, const Vec3& d)
        {
            const uint8_t t = blob[c + 1];
            const uint64_t p = c + 4;
            if (t == 2)
            {
                const double a = PF32(blob, p);
                if (!std::isfinite(a))
                    Fail("a capsule collider's axis isn't a number");
                const double axis = std::nearbyint(a); // Python's round: halves to even
                if (axis != 0 && axis != 1 && axis != 2)
                    Unsupported("a capsule collider's axis");
                // Its two coordinates off the axis, in the order both games read them: along x, z then y; along y, x
                // then z; along z, x then y (DOA4's chains' capsules sub_82339AC0 and sub_82339D68 and its rings'
                // sub_8233EDE8, DOAX2's sub_82479328, sub_824795C8 and sub_8247FB38; tnmodel.py's CAPSULE_OFF_AXIS).
                static constexpr size_t kOffAxis[3][2] = { { 2, 1 }, { 0, 2 }, { 0, 1 } };
                const size_t ax = size_t(axis);
                AddF(blob, p + 4, d[kOffAxis[ax][0]]);
                AddF(blob, p + 8, d[kOffAxis[ax][1]]);
                AddF(blob, p + 16, d[ax]);
                AddF(blob, p + 20, d[ax]);
            }
            else if (t == 3 || t == 4)
                Add3(blob, p, d);
            else if (t == 7)
            {
                AddF(blob, p, d[0]);
                AddF(blob, p + 4, d[1]);
                AddF(blob, p + 16, d[2]);
                AddF(blob, p + 20, d[2]);
            }
            else if (t != 0 && t != 1 && t != 5 && t != 6 && t != 8)
                Unsupported("a collider of type " + std::to_string(t));
        }

        // A MULTI_CLOTH's sheets (their CLOTH_DATA places), checked: version 2, within [at, end).
        std::vector<uint64_t> ClothSheets(const Bytes& mc, uint64_t at, uint64_t end)
        {
            if (!Named(mc, at, "MULTI_CLOTH") || at % 16)
                Unsupported("not a MULTI_CLOTH at a 16-byte boundary");
            const uint32_t ver = PU32(mc, at + 16), rel = PU32(mc, at + 20), n = PU32(mc, at + 24), tab = PU32(mc, at + 28);
            if (ver != 2 || rel || n > 16)
                Unsupported("a MULTI_CLOTH of version " + std::to_string(ver) + ", " + std::to_string(n) + " sheets");
            std::vector<uint64_t> sheets;
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint64_t cd = at + PU32(mc, at + tab + 4 * i);
                Span(at, end, cd, 0x58, "a cloth sheet");
                if (!Named(mc, cd, "CLOTH_DATA") || PU32(mc, cd + 0x1C))
                    Unsupported("a sheet that isn't CLOTH_DATA as the disc has it");
                sheets.push_back(cd);
            }
            return sheets;
        }

        // A sheet's GRID_WRITEs (CLOTH_DATA +0x30, each +40 the next's offset from the first): each one's place.
        std::vector<uint64_t> GridWrites(const Bytes& mc, uint64_t cd, uint64_t lo, uint64_t hi)
        {
            std::vector<uint64_t> out;
            if (!PU32(mc, cd + 0x30))
                return out;
            const uint64_t first = cd + PU32(mc, cd + 0x30);
            for (uint64_t g = first; g;)
            {
                Span(lo, hi, g, 0x60, "a GRID_WRITE");
                out.push_back(g);
                if (out.size() > 64)
                    Unsupported("GRID_WRITEs that don't end");
                const uint32_t n = PU32(mc, g + 40);
                g = n ? first + n : 0;
            }
            return out;
        }

        // A sheet's collision primitives (CLOTH_DATA +0x38): each one's place.
        std::vector<uint64_t> Primitives(const Bytes& mc, uint64_t cd, uint64_t lo, uint64_t hi)
        {
            std::vector<uint64_t> out;
            if (!PU32(mc, cd + 0x38))
                return out;
            const uint64_t col = cd + PU32(mc, cd + 0x38);
            for (uint64_t k = 0;;)
            {
                const uint64_t e = col + k;
                Span(lo, hi, e, 16, "a cloth primitive");
                const uint32_t size = PU32(mc, e + 12);
                Span(lo, hi, e, std::max<uint64_t>(size, 0x60), "a cloth primitive");
                out.push_back(e);
                const uint32_t next = PU32(mc, e + 8);
                if (next == 0 || next <= k)
                    return out;
                k = next;
            }
        }

        uint64_t PrimitiveWork(int32_t t)
        {
            return t == 2 ? 32 : t >= 1 && t <= 9 ? 320 : 0;
        }

        // The work buffer the game gives a MULTI_CLOTH (sub_82355808: each sheet's, then the SPARE_CHUNK's).
        uint64_t ClothWork(const Bytes& mc, uint64_t at)
        {
            uint64_t total = 0;
            const uint32_t n = PU32(mc, at + 24), tab = PU32(mc, at + 28), spare = PU32(mc, at + 32);
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint64_t cd = at + PU32(mc, at + tab + 4 * i);
                const uint64_t gd = cd + PU32(mc, cd + 0x24);
                uint64_t size = A16(uint64_t(PU32(mc, gd + 36)) * 128 + 224);
                for (const uint64_t e : Primitives(mc, cd, at, mc.size()))
                    size += PrimitiveWork(PI32(mc, e));
                size = A16(size);
                size = A16(size + 48ull * PU32(mc, gd + 44));
                total += size;
            }
            if (spare)
            {
                const uint64_t sc = at + spare;
                if (Named(mc, sc, "SPARE_CHUNK"))
                {
                    const uint32_t count = PU32(mc, sc + 28), stab = PU32(mc, sc + 32);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const uint64_t sd = sc + PU32(mc, sc + stab + 4 * i);
                        total = A16(total);
                        if (PU32(mc, sd + 32) == 1)
                        {
                            const uint64_t list = sd + PU32(mc, sd + 40);
                            for (uint64_t k = 0;;)
                            {
                                const uint64_t e = list + k;
                                total += PrimitiveWork(PI32(mc, e));
                                const uint32_t next = PU32(mc, e + 8);
                                if (next == 0 || next <= k)
                                    break;
                                k = next;
                            }
                        }
                        total = A16(total);
                    }
                }
            }
            return total;
        }

        // The frame's geometries (object, geometry) its own skirt rings write, which nothing writes once its physics list
        // is dropped, and `also` (its chest morph's, when the morph names the converted chest instead), but those its cloth
        // sheets write when it keeps them; empty when its records can't be read (tnmodel.py's frame_shrinkable).
        std::set<std::pair<uint32_t, uint32_t>> FrameShrinkable(const Bytes& cat, bool keepCloth, const std::set<std::pair<uint32_t, uint32_t>>& also = {})
        {
            std::set<std::pair<uint32_t, uint32_t>> out = also;
            try
            {
                std::vector<std::pair<uint8_t, uint32_t>> entries;
                const uint64_t at = PhysicsList(cat, entries);
                const Bytes blob = at ? Bytes(cat.begin() + ptrdiff_t(at), cat.end()) : Bytes();
                for (const auto& [t, r] : entries)
                {
                    if (t != 2)
                        continue;
                    const Ring ring = RingBlocks(blob, r, false);
                    const uint32_t obj = uint32_t(blob[r + 4] << 8 | blob[r + 5]) & 0x7FF;
                    for (const uint64_t q : RingRefs(blob, ring.offs[4], ring.groups))
                        out.insert({ obj, (PU32(blob, q) >> 24) & 0x7F });
                }
                const uint64_t mc = PU32(cat, 20);
                if (keepCloth && mc)
                    for (const uint64_t cd : ClothSheets(cat, mc, cat.size()))
                        for (const uint64_t g : GridWrites(cat, cd, mc, cat.size()))
                        {
                            const uint32_t obj = uint32_t(PI32(cat, g + 24));
                            for (uint64_t k = g + PU32(cat, g + 28);; k += 4)
                            {
                                const uint32_t w = PU32(cat, k);
                                if (w == 0xFFFFFFFF)
                                    break;
                                if (!(w & 0x80000000))
                                    out.erase({ obj, (w >> 24) & 0x7F });
                            }
                        }
            }
            catch (const PhysicsUnsupported&)
            {
                out.clear();
            }
            return out;
        }

        // The fit's physics DOA4 can run (PhysicsPlan): its rings' list (a blob) and their records, its MULTI_CLOTH (the
        // slot's block and sheets), the geometries they write ((node, geometry): the fit's pelvis object's, or an extra
        // node's on the pelvis or the chest), and each object they may write: its node and its joint.
        struct Physics
        {
            Bytes blob;
            std::vector<uint64_t> rings;
            bool cloth = false;
            uint64_t clothAt = 0, clothEnd = 0;
            std::vector<uint64_t> sheets;
            std::set<std::pair<size_t, size_t>> written;
            std::map<uint32_t, size_t> nodeOf;
            std::map<uint32_t, int> jointOf;
            uint64_t copiesLeftOut = 0; // the frame's vertex copies PhysicsCatalog leaves out for room (Tina's)
            uint64_t mergedFrom = 0;    // the fit's rings, when MergeRings put them side by side in fewer (La Mariposa's)
            // A frame that keeps its list (Tina's): its chains PhysicsCatalog leaves out (those moving only what the
            // conversion hides), and those it keeps beside the swimsuit's.
            uint64_t frameChainsLeftOut = 0, frameChains = 0;
            // The chains (TakeChains): their records in the blob, the objects they write (their joints), the frame's
            // object each goes into, each one's anchor vertex's bind place where it has one, their nodes, how many of
            // their objects go after the frame's, and those left out: by kind and for a reason.
            std::vector<uint64_t> chains;
            std::map<uint32_t, int> chainObjects;
            std::map<uint32_t, uint32_t> chainTargets;
            std::map<uint64_t, Vec3> anchors;
            uint64_t chainNodes = 0, appended = 0;
            // Each anchor vertex's place (its node, geometry and vertex in the swimsuit), and how many ChainRecords keeps
            // live.
            std::map<uint64_t, std::array<size_t, 3>> anchorRefs;
            uint64_t live = 0;
            std::map<std::string, int> chainsKinds;
            std::vector<std::string> chainsOut;

            // Leaves the chains out (their objects' geometry no longer written), with why (tnmodel.py's drop_chains).
            void DropChains(const std::string& why)
            {
                for (const auto& [o, joint] : chainObjects)
                    nodeOf.erase(o);
                for (auto it = written.begin(); it != written.end();)
                    it = it->first >= kChainKey ? written.erase(it) : std::next(it);
                if (!chains.empty())
                    chainsOut.push_back("all " + std::to_string(chains.size()) + ": " + why);
                chains.clear();
                chainObjects.clear();
                chainTargets.clear();
                anchors.clear();
                chainNodes = 0;
                appended = 0;
                anchorRefs.clear();
                live = 0;
                frameChainsLeftOut = 0;
                frameChains = 0;
            }
        };

        // A sheet DOA4 can run on the converted pelvis or chest (tnmodel.py's _check_sheet).
        template <typename Written>
        void CheckSheet(const Bytes& mc, uint64_t cd, uint64_t lo, uint64_t hi, const Written& written)
        {
            for (const uint64_t o : { 0x20u, 0x24u, 0x30u })
                if (!PU32(mc, cd + o))
                    Unsupported("a sheet without its property, grid or writes");
            if (PU32(mc, cd + 0x44) || PU32(mc, cd + 0x50) || PU32(mc, cd + 0x54))
                Unsupported("a sheet with lists or key chains the converter doesn't take");
            const uint64_t prop = cd + PU32(mc, cd + 0x20);
            Span(lo, hi, prop, 0xA0, "a sheet's property");
            const int32_t joint = PI32(mc, prop + 48);
            if (joint != kJointPelvis && joint != kJointChest)
                Unsupported("a sheet hung on joint " + std::to_string(joint));
            const uint64_t gd = cd + PU32(mc, cd + 0x24);
            Span(lo, hi, gd, 48, "a sheet's grid");
            const uint64_t points = gd + PU32(mc, gd + 32), count = PU32(mc, gd + 36);
            Span(lo, hi, points, 48 * count, "a sheet's points");
            Span(lo, hi, gd + PU32(mc, gd + 40), 16ull * PU32(mc, gd + 44), "a sheet's triangles");
            if (PU32(mc, cd + 0x2C))
            {
                const uint64_t fx = cd + PU32(mc, cd + 0x2C);
                Span(lo, hi, fx, 32, "a sheet's pins");
                Span(lo, hi, fx + PU32(mc, fx + 24), 32ull * PU32(mc, fx + 28), "a sheet's pins");
            }
            for (const uint64_t e : Primitives(mc, cd, lo, hi))
            {
                const int32_t t = PI32(mc, e), j = PI32(mc, e + 4);
                std::vector<int32_t> joints = { j };
                if (t == 9)
                    joints.push_back(PI32(mc, e + 96));
                if ((t != 1 && t != 2 && t != 4 && t != 8 && t != 9) ||
                    std::any_of(joints.begin(), joints.end(), [](int32_t q) { return !((q >= 0 && q < 15) || q == kSpine); }))
                {
                    std::string list;
                    for (const int32_t q : joints)
                        list += (list.empty() ? "" : ", ") + std::to_string(q);
                    Unsupported("a cloth primitive of type " + std::to_string(t) + " on joints [" + list + "]");
                }
            }
            for (const uint64_t g : GridWrites(mc, cd, lo, hi))
            {
                if (PI32(mc, g + 48) != -2 && PI32(mc, g + 48) != joint)
                    Unsupported("a GRID_WRITE in another joint's space");
                const int32_t obj = PI32(mc, g + 24);
                for (uint64_t k = g + PU32(mc, g + 28);; k += 4)
                {
                    Span(lo, hi, k, 4, "a GRID_WRITE's stream");
                    const uint32_t w = PU32(mc, k);
                    if (w == 0xFFFFFFFF)
                        break;
                    if (w & 0x80000000)
                    {
                        if ((w & 0x7FFFFFFF) >= count)
                            Unsupported("a GRID_WRITE's point past its grid");
                    }
                    else
                        written(int64_t(obj), (w >> 24) & 0x7F, joint);
                }
            }
        }

        std::set<int64_t> SuitWrites(const Bytes* suitCat);
        std::vector<Vec3> Positions(const DeclInfo& d, const Bytes& vb);

        // The swimsuit catalog's physics list for the fit `root` where none of its rings says which: its only list, or of
        // five, the one for the fit's rank among the model's five fits (tnmodel.py's fit_list, which says why); false if
        // none.
        bool FitList(const Model& suit, const Bytes& suitCat, size_t root, uint64_t& list, uint64_t& end)
        {
            uint64_t tdEnd = 0;
            const std::vector<uint64_t> kids = TdPack(suitCat, PU32(suitCat, 8), tdEnd);
            std::vector<uint64_t> lists;
            for (const uint64_t k : kids)
                if (k)
                    lists.push_back(k);
            uint64_t lst = 0;
            if (lists.size() == 1)
                lst = lists[0];
            else
            {
                std::vector<size_t> fits;
                for (size_t r = 0; r < suit.hie.size(); ++r)
                {
                    if (suit.hie[r].parent != -1)
                        continue;
                    size_t count = 0;
                    for (size_t i = 0; i < suit.hie.size(); ++i)
                        count += suit.Root(i) == r;
                    if (count >= kRoles)
                        fits.push_back(r);
                }
                const auto at = std::find(fits.begin(), fits.end(), root);
                if (lists.size() != 5 || kids.size() < 5 || fits.size() != 5 || at == fits.end())
                    return false;
                lst = kids[kFitLists[size_t(at - fits.begin())]];
                if (!lst)
                    return false;
            }
            uint64_t next = tdEnd;
            for (const uint64_t c : kids)
                if (c && c > lst)
                    next = std::min(next, c);
            list = lst;
            end = next;
            return true;
        }

        // A chain's offsets (R+80), checked within its list: how many (tnmodel.py's _chain_offsets).
        uint64_t ChainOffsets(const Bytes& blob, uint64_t r)
        {
            uint64_t q = PU32(blob, r + 80);
            if (!q)
                NoChains("a chain without its offsets");
            uint64_t count = 0;
            for (uint32_t n = 0; n < PU8(blob, r); ++n)
                for (int k = 0; k < 1025; ++k)
                {
                    Span(0, blob.size(), q, 16, "a chain's offsets");
                    q += 16;
                    if (PF32(blob, q - 16) == 999.0)
                        break;
                    if (k == 1024)
                        NoChains("a chain's offsets that don't end");
                    ++count;
                }
            return count;
        }

        // A chain's vertex references (R+84): each word's place, but -1's (tnmodel.py's _chain_refs).
        std::vector<uint64_t> ChainRefs(const Bytes& blob, uint64_t r, uint64_t count)
        {
            uint64_t q = PU32(blob, r + 84);
            if (!q)
                NoChains("a chain without its vertex references");
            std::vector<uint64_t> out;
            for (uint64_t g = 0; g < count; ++g)
            {
                Span(0, blob.size(), q, 4, "a chain's vertex references");
                if (PU32(blob, q) == 0xFFFFFFFF)
                {
                    q += 4;
                    continue;
                }
                for (;;)
                {
                    Span(0, blob.size(), q, 4, "a chain's vertex references");
                    const uint32_t w = PU32(blob, q);
                    out.push_back(q);
                    q += 4;
                    if (!(w & 1))
                        break;
                    if (out.size() > 100000)
                        NoChains("a chain's vertex references that don't end");
                }
            }
            return out;
        }

        // A chain's colliders, each one's type within the chains' table and its joint one the converter moves
        // (tnmodel.py's _chain_colliders).
        std::vector<uint64_t> ChainColliders(const Bytes& blob, uint64_t at)
        {
            std::vector<uint64_t> out;
            for (const uint64_t c : Colliders(blob, at))
            {
                const uint32_t t = blob[c + 1], j = blob[c];
                if (t >= kChainColliders)
                    NoChains("a chain's collider of type " + std::to_string(t));
                if (!(j < 15 || j == kSpine))
                    NoChains("a chain's collider on joint " + std::to_string(j));
                out.push_back(c);
            }
            return out;
        }

        // A chain the converter takes, every block of it checked, or the kind it leaves out (tnmodel.py's _chain_check).
        struct ChainInfo
        {
            std::string kind; // empty: taken
            uint32_t object = 0;
            std::vector<uint64_t> refs;
        };
        ChainInfo ChainCheck(const Bytes& blob, uint64_t r, const Model& suit)
        {
            ChainInfo info;
            if (r + 100 > blob.size())
                NoChains("a chain's record outside its list");
            const uint32_t nodes = blob[r], joint = blob[r + 1], out = PU32(blob, r + 76);
            if (!out)
            {
                info.kind = "without an output";
                return info;
            }
            Span(0, blob.size(), out, 4, "a chain's output");
            const uint32_t head = uint32_t(blob[out] << 8 | blob[out + 1]);
            if (head != 0xFFFF)
            {
                info.kind = head == 0xFFFE ? "FFFE" : "per-node";
                return info;
            }
            if (joint != uint32_t(kJointChest) && joint != uint32_t(kJointPelvis))
            {
                info.kind = "on joint " + std::to_string(joint);
                return info;
            }
            if (nodes < 1 || nodes > kChainNodes)
                NoChains("a chain of " + std::to_string(nodes) + " nodes");
            if (PU32(blob, r + 96))
                NoChains("a chain with a second output");
            const uint32_t o = uint32_t(blob[out + 2] << 8 | blob[out + 3]) & 0x7FF;
            if (o >= suit.objects.size())
                NoChains("a chain writing object " + std::to_string(o) + ", which the swimsuit hasn't");
            const ObjectInfo& obj = suit.objects[o];
            bool cpu = obj.palette.empty() && !obj.decls.empty();
            for (const DeclInfo& d : obj.decls)
                cpu = cpu && d.cpu && d.streams.size() == 1;
            if (!cpu)
                NoChains("a chain writing object " + std::to_string(o) + ", which the CPU doesn't write");
            const uint64_t count = ChainOffsets(blob, r);
            info.refs = ChainRefs(blob, r, count);
            const std::vector<size_t> streams = Streams(obj);
            for (const uint64_t q : info.refs)
            {
                const uint32_t w = PU32(blob, q), stream = (w >> 24) & 0x7F, off = w & 0xFFFFFE;
                if (stream >= streams.size())
                    NoChains("a chain's reference to a geometry its object hasn't");
                const DeclInfo& d = obj.decls[streams[stream]];
                const uint32_t st = Stride(d.elements, 0);
                if (!st || off % st || off / st >= d.vertices)
                    NoChains("a chain's reference not on a vertex");
            }
            if (const uint32_t col = PU32(blob, r + 72))
                ChainColliders(blob, col);
            if (const uint32_t b = PU32(blob, r + 88))
                Span(0, blob.size(), b, 12, "a chain's block +88");
            info.object = o;
            return info;
        }

        // The chains of the fit's list DOA4 can run as the swimsuit's own (tnmodel.py's take_chains, which says how).
        void TakeChains(Physics& plan, const Model& suit, const std::vector<size_t>& rig)
        {
            const Bytes& blob = plan.blob;
            std::vector<std::pair<uint8_t, uint32_t>> entries;
            for (uint64_t k = 0;; k += 8)
            {
                Span(0, blob.size(), k, 8, "a physics list's entry");
                if (blob[k] == 0xFF)
                    break;
                entries.push_back({ blob[k], PU32(blob, k + 4) });
            }
            const std::vector<Matrix> w = suit.World();
            const size_t fitRoot = suit.Root(rig[0]);
            std::vector<size_t> fitNodes;
            for (size_t n = 0; n < suit.hie.size(); ++n)
                if (suit.Root(n) == fitRoot)
                    fitNodes.push_back(n);
            struct Taken
            {
                uint64_t r;
                uint32_t o;
                std::vector<uint64_t> refs;
                bool anchored;
                Vec3 anchor;
                std::array<size_t, 3> aref{};
            };
            std::vector<Taken> taken;
            for (size_t j = 0; j < entries.size(); ++j)
            {
                const auto [t, r] = entries[j];
                if (t != 1)
                    continue;
                if (j + 1 < entries.size() && (entries[j + 1].first == 249 || entries[j + 1].first == 254))
                {
                    plan.chainsOut.push_back("the chain at " + HexOf(r) + ": with alternatives");
                    continue;
                }
                try
                {
                    ChainInfo info = ChainCheck(blob, r, suit);
                    if (!info.kind.empty())
                    {
                        plan.chainsKinds[info.kind]++;
                        continue;
                    }
                    const uint32_t o = info.object;
                    if (plan.jointOf.count(o))
                        NoChains("a chain writing object " + std::to_string(o) + ", one of the fit's the rings or sheets write");
                    const int joint = blob[r + 1];
                    if (const auto it = plan.chainObjects.find(o); it != plan.chainObjects.end() && it->second != joint)
                        NoChains("chains on two joints writing object " + std::to_string(o));
                    Taken tk{ r, o, std::move(info.refs), false, {} };
                    if (const uint32_t ref = PU32(blob, r + 68))
                    {
                        // The anchor vertex: on the fit's own chest, its base stream (DOAX2 blends it with the bust's morph).
                        const uint32_t ao = blob[r + 2];
                        size_t holder = SIZE_MAX;
                        for (const size_t n : fitNodes)
                            if (suit.hie[n].a == ao)
                            {
                                holder = n;
                                break;
                            }
                        if (holder == SIZE_MAX || ao >= suit.objects.size())
                            NoChains("an anchor vertex in object " + std::to_string(ao) + ", which the fit hasn't");
                        const ObjectInfo& aobj = suit.objects[ao];
                        const std::vector<size_t> streams = Streams(aobj);
                        const uint32_t si = (ref >> 24) & 0x7F;
                        if (si >= streams.size() || (si && streams[si - 1] == streams[si]))
                            NoChains("an anchor vertex in a stream other than a geometry's first");
                        const DeclInfo& d = aobj.decls[streams[si]];
                        const uint32_t st = Stride(d.elements, 0);
                        const uint32_t v = st ? (ref & 0xFFFFFF) / st : 0;
                        if (!st || (ref & 0xFFFFFF) % st || v >= d.vertices)
                            NoChains("an anchor vertex not on a vertex");
                        const Vec3 p = Positions(d, suit.DeclVbs(d)[0])[v];
                        const size_t jn = joint == kJointChest ? rig[size_t(kChest)] : rig[size_t(kPelvis)];
                        tk.anchored = true;
                        for (size_t c = 0; c < 3; ++c)
                            tk.anchor[c] = p[c] + w[holder][12 + c] - w[jn][12 + c];
                        tk.aref = { holder, streams[si], v };
                    }
                    taken.push_back(std::move(tk));
                    plan.chainObjects.emplace(o, joint);
                }
                catch (const PhysicsUnsupported& e)
                {
                    plan.chainsOut.push_back("the chain at " + HexOf(r) + ": " + e.what());
                }
            }
            for (Taken& tk : taken)
            {
                if (plan.chainObjects.at(tk.o) != blob[tk.r + 1])
                    continue;
                plan.chains.push_back(tk.r);
                plan.chainNodes += blob[tk.r];
                if (tk.anchored)
                {
                    plan.anchors[tk.r] = tk.anchor;
                    plan.anchorRefs[tk.r] = tk.aref;
                }
                plan.nodeOf[tk.o] = kChainKey + tk.o;
                const std::vector<size_t> streams = Streams(suit.objects[tk.o]);
                for (const uint64_t q : tk.refs)
                    plan.written.insert({ kChainKey + tk.o, streams[(PU32(blob, q) >> 24) & 0x7F] });
            }
        }

        // What of the swimsuit fit's physics moves its pelvis geometry, or an extra node's on the pelvis or the chest
        // (tnmodel.py's physics_plan): false when it has none; PhysicsUnsupported when it can't be taken.
        bool PhysicsPlan(const Model& suit, const Bytes& suitCat, size_t root, const Model& body, Physics& plan, bool chains)
        {
            if (suitCat.size() < 24 || memcmp(suitCat.data(), "CAT\0", 4) != 0)
                Unsupported("the swimsuit's catalog isn't one");
            plan.nodeOf[suit.hie.at(root).a] = root;
            plan.jointOf[suit.hie.at(root).a] = kJointPelvis;
            std::vector<size_t> rig, extras;
            FitRig(suit, root, body, rig, extras);
            const std::set<int64_t> writes = extras.empty() ? std::set<int64_t>{} : SuitWrites(&suitCat);
            for (const size_t n : extras)
            {
                const int j = Roles()[size_t(ExtraRole(suit, n, rig))].joints[0].first;
                // (The extra nodes Convert takes: those whose objects rings or sheets write; the others' objects are the
                // chains' or their copies.)
                if ((j == kJointPelvis || j == kJointChest) && writes.count(int64_t(suit.hie[n].a)))
                {
                    const uint32_t o = suit.hie[n].a;
                    if (plan.nodeOf.count(o))
                        Unsupported("two of the fit's nodes carry object " + std::to_string(o));
                    plan.nodeOf[o] = n;
                    plan.jointOf[o] = j;
                }
            }
            const auto written = [&](int64_t objIndex, uint32_t stream, int joint) {
                const auto j = objIndex >= 0 ? plan.jointOf.find(uint32_t(objIndex)) : plan.jointOf.end();
                if (j == plan.jointOf.end() || j->second != joint)
                    Unsupported("a reference to object " + std::to_string(objIndex) + ", not one of the fit's on joint " + std::to_string(joint));
                if (j->first >= suit.objects.size())
                    Fail("the fit's node carries an object the model doesn't have");
                const ObjectInfo& obj = suit.objects[j->first];
                const std::vector<size_t> streams = Streams(obj);
                if (stream >= streams.size())
                    Unsupported("a reference to a geometry the object doesn't have");
                const size_t li = streams[stream];
                const DeclInfo& d = obj.decls[li];
                if (!d.cpu || d.streams.size() != 1 || !obj.palette.empty())
                    Unsupported("a reference to a geometry the CPU doesn't write");
                plan.written.insert({ plan.nodeOf.at(j->first), li });
            };

            // Type 2: the tdpack child whose rings write the fit's objects.
            if (PU32(suitCat, 8))
            {
                uint64_t end = 0;
                const std::vector<uint64_t> kids = TdPack(suitCat, PU32(suitCat, 8), end);
                for (const uint64_t list : kids)
                {
                    if (!list)
                        continue;
                    std::set<uint32_t> ringObjects;
                    for (uint64_t k = list;; k += 8)
                    {
                        Span(list, end, k, 8, "a physics list's entry");
                        if (suitCat[k] == 0xFF)
                            break;
                        if (suitCat[k] == 2)
                        {
                            const uint64_t r = list + PU32(suitCat, k + 4);
                            Span(list, end, r, 96, "a ring's record");
                            ringObjects.insert(uint32_t(suitCat[r + 4] << 8 | suitCat[r + 5]) & 0x7FF);
                        }
                    }
                    if (std::none_of(ringObjects.begin(), ringObjects.end(), [&](uint32_t o) { return plan.jointOf.count(o) != 0; }))
                        continue;
                    if (std::any_of(ringObjects.begin(), ringObjects.end(), [&](uint32_t o) { return plan.jointOf.count(o) == 0; }))
                        Unsupported("rings on other objects than the fit's on the pelvis or the chest");
                    uint64_t next = end;
                    for (const uint64_t c : kids)
                        if (c && c > list)
                            next = std::min(next, c);
                    plan.blob.assign(suitCat.begin() + ptrdiff_t(list), suitCat.begin() + ptrdiff_t(next));
                    std::vector<std::pair<uint8_t, uint32_t>> entries;
                    for (uint64_t k = 0;; k += 8)
                    {
                        Span(0, plan.blob.size(), k, 8, "a physics list's entry");
                        if (plan.blob[k] == 0xFF)
                            break;
                        entries.push_back({ plan.blob[k], PU32(plan.blob, k + 4) });
                    }
                    for (size_t j = 0; j < entries.size(); ++j)
                    {
                        const auto [t, r] = entries[j];
                        if ((t == 249 || t == 254) && j && entries[j - 1].first == 2)
                            Unsupported("a ring with alternatives");
                        if (t != 2)
                            continue;
                        const Ring ring = RingBlocks(plan.blob, r);
                        const uint32_t ro = uint32_t(plan.blob[r + 4] << 8 | plan.blob[r + 5]) & 0x7FF;
                        const int joint = plan.jointOf.at(ro);
                        if (plan.blob[r + 2] != joint)
                            Unsupported("a ring on joint " + std::to_string(plan.blob[r + 2]) + ", writing an object on " + std::to_string(joint));
                        for (const uint64_t q : RingRefs(plan.blob, ring.offs[4], ring.groups))
                            written(int64_t(ro), (PU32(plan.blob, q) >> 24) & 0x7F, joint);
                        Colliders(plan.blob, ring.offs[5]);
                        plan.rings.push_back(r);
                    }
                    break;
                }
            }

            // MULTI_CLOTH: the slot whose sheets write the fit's objects.
            if (const uint64_t at = PU32(suitCat, 20))
            {
                uint64_t end = suitCat.size();
                const std::vector<uint64_t> slots = Named(suitCat, at, "tdpack") ? TdPack(suitCat, at, end) : std::vector<uint64_t>{ at };
                for (const uint64_t s : slots)
                {
                    if (!s)
                        continue;
                    uint64_t next = end;
                    for (const uint64_t c : slots)
                        if (c && c > s)
                            next = std::min(next, c);
                    const std::vector<uint64_t> sheets = ClothSheets(suitCat, s, next);
                    std::set<int32_t> objects;
                    for (const uint64_t cd : sheets)
                        for (const uint64_t g : GridWrites(suitCat, cd, s, next))
                            objects.insert(PI32(suitCat, g + 24));
                    if (std::none_of(objects.begin(), objects.end(), [&](int32_t o) { return o >= 0 && plan.jointOf.count(uint32_t(o)) != 0; }))
                        continue;
                    plan.cloth = true;
                    plan.clothAt = s;
                    plan.clothEnd = next;
                    plan.sheets = sheets;
                    for (const uint64_t cd : sheets)
                        CheckSheet(suitCat, cd, s, next, written);
                    break;
                }
            }

            // Type 1, the chains: in the rings' list, else the list FitList names.
            if (chains && PU32(suitCat, 8))
            {
                if (plan.blob.empty())
                {
                    uint64_t list = 0, end = 0;
                    if (FitList(suit, suitCat, root, list, end))
                        plan.blob.assign(suitCat.begin() + ptrdiff_t(list), suitCat.begin() + ptrdiff_t(end));
                }
                if (!plan.blob.empty())
                    TakeChains(plan, suit, rig);
            }
            return !plan.rings.empty() || plan.cloth || !plan.chains.empty() || !plan.chainsKinds.empty() || !plan.chainsOut.empty();
        }

        // Where a written geometry ((node, geometry)) went in the converted model.
        struct Placed
        {
            uint32_t object = 0, index = 0, stride = 0, sourceStride = 0, vertices = 0, count = 0;
            int joint = 0;
        };
        using PlacedMap = std::map<std::pair<size_t, size_t>, Placed>;

        // Where an anchor vertex's geometry went (tnmodel.py's assemble): its object, index, stride, whether the CPU writes
        // it, its weights' count and joint, and its first copy's bytes and elements.
        struct Anchored
        {
            uint32_t object = 0, index = 0, stride = 0, cpu = 0, count = 0;
            int joint = 0;
            Bytes vb;
            std::vector<Element> elements;
        };
        using AnchoredMap = std::map<std::pair<size_t, size_t>, Anchored>;

        // Where an anchor vertex can stay live (tnmodel.py's live_anchor): the object, the R+68 word and the vertex's
        // place, if its geometry went into a CPU-written one (the breast motion's) rigid on the chain's joint, its
        // position the vertex's first 12 bytes; else nothing (a geometry the CPU doesn't write has no buffer to read:
        // the recompiled code would divide by zero).
        struct Live
        {
            uint32_t object = 0, word = 0;
            float place[3] = {};
        };

        std::optional<Live> LiveAnchor(const std::array<size_t, 3>* aref, const AnchoredMap* anchored, int joint)
        {
            if (!aref || !anchored)
                return std::nullopt;
            const auto found = anchored->find({ (*aref)[0], (*aref)[1] });
            if (found == anchored->end())
                return std::nullopt;
            const Anchored& a = found->second;
            if (!a.cpu || a.count || a.joint != joint || a.object > 0xFF || a.index > 0x7F)
                return std::nullopt;
            if (!std::any_of(a.elements.begin(), a.elements.end(),
                    [](const Element& e) { return e.usage == kPosition && e.index == 0 && e.offset == 0 && e.type == kFloat3; }))
                return std::nullopt;
            const uint64_t v = (*aref)[2];
            if ((v + 1) * a.stride > a.vb.size())
                return std::nullopt;
            Live live;
            live.object = a.object;
            live.word = uint32_t(a.index) << 24 | uint32_t(v * a.stride);
            for (size_t c = 0; c < 3; ++c)
            {
                const uint64_t at = v * a.stride + 4 * c;
                const uint32_t bits = uint32_t(a.vb[at]) << 24 | uint32_t(a.vb[at + 1]) << 16 | uint32_t(a.vb[at + 2]) << 8 | a.vb[at + 3];
                memcpy(&live.place[c], &bits, 4);
            }
            return live;
        }

        // The frame's object a written object's converted geometry went into (tnmodel.py's _target).
        uint32_t Target(int64_t objIndex, const Physics& plan, const PlacedMap& placed)
        {
            std::set<uint32_t> targets;
            const auto n = objIndex >= 0 ? plan.nodeOf.find(uint32_t(objIndex)) : plan.nodeOf.end();
            if (n != plan.nodeOf.end())
                for (const auto& [key, p] : placed)
                    if (key.first == n->second)
                        targets.insert(p.object);
            if (targets.size() != 1)
                Unsupported("object " + std::to_string(objIndex) + "'s written geometry in " + std::to_string(targets.size()) + " objects");
            const uint32_t t = *targets.begin();
            if (t > 0x7FF)
                Unsupported("an object past what a ring can name");
            return t;
        }

        // A vertex reference of a written object of the fit's, onto the converted geometry (tnmodel.py's _remap).
        uint32_t Remap(uint32_t word, int64_t objIndex, const Physics& plan, const Model& suit, const PlacedMap& placed, bool keepBit)
        {
            const auto n = objIndex >= 0 ? plan.nodeOf.find(uint32_t(objIndex)) : plan.nodeOf.end();
            if (n == plan.nodeOf.end())
                Unsupported("a reference to object " + std::to_string(objIndex) + ", which nothing placed");
            const std::vector<size_t> streams = Streams(suit.objects.at(n->first));
            const uint32_t stream = (word >> 24) & 0x7F, off = word & (keepBit ? 0xFFFFFEu : 0xFFFFFFu);
            const auto it = stream < streams.size() ? placed.find({ n->second, streams[stream] }) : placed.end();
            if (it == placed.end())
                Unsupported("a reference to a geometry not placed");
            const Placed& p = it->second;
            if (!p.sourceStride || off % p.sourceStride || off / p.sourceStride >= p.vertices)
                Unsupported("a reference not on a vertex");
            const uint64_t at = uint64_t(off / p.sourceStride) * p.stride;
            if (p.index > 0x7F || at > 0xFFFFFE)
                Unsupported("a reference past what one can hold");
            return p.index << 24 | uint32_t(at) | (keepBit ? word & 1 : 0);
        }

        // The objects any of the swimsuit catalog's rings or cloth sheets write, every list's and every slot's
        // (tnmodel.py's suit_writes, which says why): empty where there's none or it can't be read.
        std::set<int64_t> SuitWrites(const Bytes* suitCat)
        {
            std::set<int64_t> out;
            if (!suitCat)
                return out;
            const Bytes& cat = *suitCat;
            try
            {
                if (cat.size() < 24 || memcmp(cat.data(), "CAT\0", 4) != 0)
                    return out;
                if (const uint64_t at = PU32(cat, 8))
                {
                    uint64_t end = cat.size();
                    const std::vector<uint64_t> kids = Named(cat, at, "tdpack") ? TdPack(cat, at, end) : std::vector<uint64_t>{ at };
                    for (const uint64_t list : kids)
                    {
                        if (!list)
                            continue;
                        for (uint64_t k = list;; k += 8)
                        {
                            Span(list, end, k, 8, "a physics list's entry");
                            if (cat[k] == 0xFF)
                                break;
                            if (cat[k] == 2)
                            {
                                const uint64_t r = list + PU32(cat, k + 4);
                                Span(list, end, r, 96, "a ring's record");
                                out.insert(int64_t(uint32_t(cat[r + 4] << 8 | cat[r + 5]) & 0x7FF));
                            }
                        }
                    }
                }
                if (const uint64_t at = PU32(cat, 20))
                {
                    uint64_t end = cat.size();
                    const std::vector<uint64_t> slots = Named(cat, at, "tdpack") ? TdPack(cat, at, end) : std::vector<uint64_t>{ at };
                    for (const uint64_t s : slots)
                    {
                        if (!s)
                            continue;
                        uint64_t next = end;
                        for (const uint64_t c : slots)
                            if (c && c > s)
                                next = std::min(next, c);
                        for (const uint64_t cd : ClothSheets(cat, s, next))
                            for (const uint64_t g : GridWrites(cat, cd, s, next))
                                out.insert(int64_t(PI32(cat, g + 24)));
                    }
                }
            }
            catch (const PhysicsUnsupported&)
            {
                return {};
            }
            return out;
        }

        // The fit's extra nodes Convert takes: those whose objects the swimsuit's rings or sheets write, not skinned
        // (tnmodel.py's taken_extras); the thumbnails draw them with the rig's nodes.
        std::vector<size_t> TakenExtras(const Model& suit, size_t root, const Model& body, const Bytes* suitCat)
        {
            std::vector<size_t> rig, extras, out;
            FitRig(suit, root, body, rig, extras);
            const std::set<int64_t> writes = extras.empty() ? std::set<int64_t>{} : SuitWrites(suitCat);
            for (const size_t n : extras)
            {
                const uint32_t o = suit.hie[n].a;
                if (writes.count(int64_t(o)) && o < suit.objects.size() && suit.objects[o].palette.empty())
                    out.push_back(n);
            }
            return out;
        }

        // The physics report's geometries: the pelvis's ([li, ...]) and each extra node's (tnmodel.py's written_text).
        std::string WrittenText(const Physics& plan, size_t root)
        {
            const auto list = [](const std::vector<size_t>& v) {
                std::string s;
                for (const size_t x : v)
                    s += (s.empty() ? "" : ", ") + std::to_string(x);
                return "[" + s + "]";
            };
            std::vector<size_t> own;
            std::map<size_t, std::vector<size_t>> extra;
            for (const auto& [n, li] : plan.written)
            {
                if (n == root)
                    own.push_back(li);
                else if (n < kChainKey)
                    extra[n].push_back(li);
            }
            if (own.empty() && extra.empty())
                return "none of the fit's geometries";
            std::string out = !own.empty() ? "the pelvis's geometries " + list(own) : std::string();
            if (!extra.empty())
            {
                std::string nodes;
                for (const auto& [n, lis] : extra)
                    nodes += (nodes.empty() ? "" : ", ") + std::string("node ") + std::to_string(n) + "'s " + list(lis);
                out += (out.empty() ? "" : " and ") + std::string("the extra nodes' (") + nodes + ")";
            }
            return out;
        }

        // The pelvis's, the chest's and DOAX2's spine's places relative to DOA4's joints, as the converter moves them.
        struct Moves
        {
            Vec3 pelvis{}, chest{}, spine{}, head{};
        };

        // The frame's catalog with the fit's physics on the converted model (tnmodel.py's physics_catalog).
        // A slot's room for rings (tnmodel.py's ring_room, which says why; Milestone 27): kRingRoom where neither the list
        // the conversion keeps (`kept`: a frame that carries its head keeps its entries) nor any of the girl's heads
        // (`headPieces`, the most any of them has) has a swinging piece (type 0), and the fit's own `rings` fit in the
        // array (so that every ring past it is a head's); else its array's kRingSlots.
        size_t RingRoom(const std::vector<std::pair<uint8_t, uint32_t>>& kept, int headPieces, size_t rings)
        {
            return headPieces > 0 || rings > kRingSlots || std::any_of(kept.begin(), kept.end(), [](const auto& e) { return e.first == 0; })
                ? kRingSlots
                : kRingRoom;
        }

        // A row of open sheets side by side in at most `room` rings, for a slot whose head takes the rest of its room
        // (tnmodel.py's merge_rings, which says how and why; before Milestone 27, La Mariposa's carrier's lisCA took 6 of
        // an array of 8; now the fallback, for a slot that has a swinging piece too). Fills plan.blob and plan.rings;
        // PhysicsUnsupported when the rings aren't such a row.
        constexpr double kRingJoin = 0.015;

        void MergeRings(Physics& plan, int room)
        {
            const Bytes& blob = plan.blob;
            const std::vector<uint64_t>& rings = plan.rings;
            const size_t n = rings.size();
            if (room < 1)
                Unsupported("no room for a ring in the slot");
            std::set<std::pair<uint8_t, uint32_t>> kinds;
            for (const uint64_t r : rings)
            {
                Span(0, blob.size(), r, 8, "a ring's record");
                kinds.insert({ blob[r + 2], uint32_t(blob[r + 4] << 8 | blob[r + 5]) & 0x7FF });
            }
            if (kinds.size() > 1)
                Unsupported("rings over the slot's room on more than one object or joint");
            struct Sheet
            {
                Ring ring;
                uint32_t flags = 0;
                Vec3 first{}, last{};
            };
            std::vector<Sheet> info;
            for (const uint64_t r : rings)
            {
                Sheet sh;
                sh.ring = RingBlocks(blob, r);
                if (PU8(blob, r) != 1 || !sh.ring.offs[0] || !sh.ring.offs[1] || !sh.ring.offs[2])
                    Unsupported("rings over the slot's room that aren't open sheets with their spacing, lengths and angles");
                sh.flags = PU32(blob, r + 12) & ~0x10u;
                const uint64_t a = sh.ring.offs[3], z = sh.ring.offs[3] + 16ull * (sh.ring.cols - 1);
                sh.first = { PF32(blob, a), PF32(blob, a + 4), PF32(blob, a + 8) };
                sh.last = { PF32(blob, z), PF32(blob, z + 4), PF32(blob, z + 8) };
                info.push_back(sh);
            }
            std::vector<int64_t> next(n, -1);
            for (size_t a = 0; a < n; ++a)
            {
                bool found = false;
                double least = 0.0;
                for (size_t b = 0; b < n; ++b)
                {
                    if (b == a)
                        continue;
                    const double d = Dist3(info[a].last.data(), info[b].first.data());
                    if (d <= kRingJoin && (!found || d < least))
                    {
                        found = true;
                        least = d;
                        next[a] = int64_t(b);
                    }
                }
            }
            std::vector<int64_t> taken;
            for (const int64_t x : next)
                if (x >= 0)
                    taken.push_back(x);
            std::vector<size_t> starts;
            for (size_t a = 0; a < n; ++a)
                if (std::find(taken.begin(), taken.end(), int64_t(a)) == taken.end())
                    starts.push_back(a);
            if (std::set<int64_t>(taken.begin(), taken.end()).size() != taken.size() || starts.size() > 1)
                Unsupported("rings over the slot's room that don't hang in one row");
            std::vector<size_t> chain = { starts.empty() ? 0 : starts[0] };
            while (next[chain.back()] >= 0 && size_t(next[chain.back()]) != chain[0] && chain.size() <= n)
                chain.push_back(size_t(next[chain.back()]));
            if (chain.size() != n)
                Unsupported("rings over the slot's room that don't hang in one row");
            const size_t g = std::min(size_t(room), n);
            bool found = false;
            uint32_t bestMost = 0;
            std::vector<std::vector<size_t>> best;
            std::vector<size_t> cuts;
            for (size_t k = 1; k < g; ++k)
                cuts.push_back(k);
            for (;;)
            {
                std::vector<size_t> bounds = { 0 };
                bounds.insert(bounds.end(), cuts.begin(), cuts.end());
                bounds.push_back(n);
                std::vector<std::vector<size_t>> split;
                for (size_t k = 0; k < g; ++k)
                    split.emplace_back(chain.begin() + ptrdiff_t(bounds[k]), chain.begin() + ptrdiff_t(bounds[k + 1]));
                bool alike = true;
                uint32_t most = 0;
                for (const auto& grp : split)
                {
                    uint32_t cols = 0;
                    for (const size_t s : grp)
                    {
                        const Sheet& a = info[s];
                        const Sheet& f = info[grp[0]];
                        alike = alike && a.ring.rows == f.ring.rows && a.flags == f.flags && (a.ring.offs[9] != 0) == (f.ring.offs[9] != 0);
                        cols += a.ring.cols;
                    }
                    most = std::max(most, cols);
                }
                if (alike && most <= 30 && (!found || most < bestMost))
                {
                    found = true;
                    bestMost = most;
                    best = split;
                }
                // The next split (combinations of g - 1 cuts among 1..n-1, in order).
                int64_t k = int64_t(g) - 2;
                while (k >= 0 && cuts[size_t(k)] == n - (g - 1) + size_t(k))
                    --k;
                if (k < 0)
                    break;
                ++cuts[size_t(k)];
                for (size_t j = size_t(k) + 1; j + 1 < g; ++j)
                    cuts[j] = cuts[j - 1] + 1;
            }
            if (!found)
                Unsupported("rings over the slot's room that don't fit side by side in it");
            Bytes out = blob;
            const auto block = [&](const Bytes& data) {
                const uint64_t at = A16(out.size());
                out.resize(size_t(at), 0);
                Append(out, data);
                return uint32_t(at);
            };
            const auto slice = [&](uint64_t at, uint64_t size) {
                if (at + size > blob.size())
                    Unsupported("a ring's block outside its list");
                return Bytes(blob.begin() + ptrdiff_t(at), blob.begin() + ptrdiff_t(at + size));
            };
            std::vector<uint64_t> made;
            for (const auto& grp : best)
            {
                const Sheet& f = info[grp[0]];
                uint32_t cols = 0;
                for (const size_t s : grp)
                    cols += info[s].ring.cols;
                const uint32_t rows = f.ring.rows;
                Bytes spacing, lengths, angles, anchors, refs, colliders, offsets;
                for (uint32_t k = 0; k < rows; ++k)
                {
                    double most = 0.0;
                    for (size_t i = 0; i < grp.size(); ++i)
                    {
                        const double v = PF32(blob, info[grp[i]].ring.offs[0] + 4ull * k);
                        most = i == 0 ? v : std::max(most, v);
                    }
                    PutF32(spacing, most);
                }
                for (const size_t s : grp)
                {
                    const Ring& ring = info[s].ring;
                    Append(lengths, slice(ring.offs[1], 4ull * ring.cols));
                    Append(angles, slice(ring.offs[2], 4ull * ring.cols));
                    Append(anchors, slice(ring.offs[3], 16ull * ring.cols));
                    for (const uint64_t q : RingRefs(blob, ring.offs[4], ring.groups))
                        Append(refs, slice(q, 4));
                }
                PutU32(refs, 0xFFFFFFFF);
                std::set<Bytes> seen;
                for (const size_t s : grp)
                    for (const uint64_t c : Colliders(blob, info[s].ring.offs[5]))
                    {
                        Bytes e = slice(c, 28);
                        if (seen.insert(e).second)
                            Append(colliders, e);
                    }
                Bytes end(28, 0);
                end[1] = 0xFF;
                Append(colliders, end);
                if (f.ring.offs[9])
                    for (const size_t s : grp)
                    {
                        uint64_t q = info[s].ring.offs[9];
                        for (uint64_t k = 0; k < uint64_t(info[s].ring.cols) * info[s].ring.rows; ++k)
                            for (;;)
                            {
                                Append(offsets, slice(q, 16));
                                q += 16;
                                if (PF32(blob, q - 16) == 999.0)
                                    break;
                            }
                    }
                Bytes rec = slice(rings[grp[0]], 96);
                rec[6] = uint8_t(cols);
                rec[7] = uint8_t(rows);
                rec[8] = 0xFF;
                SetU32(rec, 12, f.flags);
                const uint32_t at[6] = { block(spacing), block(lengths), block(angles), block(anchors), block(refs), block(colliders) };
                for (size_t k = 0; k < 6; ++k)
                    SetU32(rec, 56 + 4 * k, at[k]);
                const uint32_t offsetsAt = offsets.empty() ? 0 : block(offsets);
                SetU32(rec, 80, 0);
                SetU32(rec, 84, 0);
                SetU32(rec, 88, 0);
                SetU32(rec, 92, offsetsAt);
                made.push_back(block(rec));
            }
            plan.blob = std::move(out);
            plan.rings = std::move(made);
            plan.mergedFrom = n;
        }

        // What a frame's chain (its record `r` from its list at `at`) writes or draws, and whether a node of a per-node
        // output builds virtual joint 128 (FFFD) (tnmodel.py's frame_chain_objects, which says how).
        std::set<uint32_t> FrameChainObjects(const Bytes& cat, uint64_t at, uint64_t r, bool& fffd)
        {
            const uint64_t rec = at + r;
            Span(0, cat.size(), rec, 100, "a frame's chain");
            std::vector<uint32_t> outs = { PU32(cat, rec + 76) };
            if (const uint32_t second = PU32(cat, rec + 96))
                outs.push_back(PU32(cat, at + second));
            const auto u16 = [&](uint64_t q) {
                Span(0, cat.size(), q, 2, "a frame's chain's output");
                return uint32_t(cat[q]) << 8 | cat[q + 1];
            };
            std::set<uint32_t> objects;
            fffd = false;
            for (const uint32_t out : outs)
            {
                if (!out)
                    continue;
                uint64_t q = at + out;
                Span(0, cat.size(), q, 4, "a frame's chain's output");
                const uint32_t head = u16(q);
                if (head == 0xFFFF || head == 0xFFFE)
                {
                    objects.insert(u16(q + 2) & 0x7FF);
                    continue;
                }
                for (uint32_t n = 0; n < cat[rec]; ++n)
                    for (int k = 0;; ++k)
                    {
                        if (k == 64)
                            Unsupported("a frame's per-node chain whose node list doesn't end");
                        const uint32_t w = u16(q);
                        q += 2;
                        if (w == 0xFFFD && cat[rec + 3] == 1)
                        {
                            fffd = true;
                            continue;
                        }
                        objects.insert(w & 0x7FF);
                        if (cat[rec + 3] != 1 || !(w & 0x8000))
                            break;
                    }
            }
            return objects;
        }

        // The entries a frame that keeps its list may hold beside the swimsuit's chains (tnmodel.py's FRAME_KEPT, which
        // says what each takes of the arena and which objects it writes or draws).
        constexpr uint8_t kFrameKept[] = { 0, 1, 249, 250, 254 };

        // A frame's list for the swimsuit's chains beside it: its entries without its chains that move only what the
        // conversion hides, how many went, the chains kept, their bytes of the slot's arena, and the objects the entries
        // kept write or draw (tnmodel.py's frame_keeps, which says which).
        struct FrameKept
        {
            std::vector<std::pair<uint8_t, uint32_t>> entries;
            uint64_t leftOut = 0, chains = 0, arena = 0;
            std::set<uint32_t> objects;
        };

        FrameKept FrameKeeps(const Bytes& cat, uint64_t at, const std::vector<std::pair<uint8_t, uint32_t>>& kept, const std::set<uint32_t>& shown)
        {
            FrameKept out;
            uint64_t nodes = 0;
            try
            {
                int kind = -1; // the type of the last entry that isn't an alternative, whose record an alternative's is
                for (size_t k = 0; k < kept.size(); ++k)
                {
                    const auto [t, r] = kept[k];
                    if (std::find(std::begin(kFrameKept), std::end(kFrameKept), t) == std::end(kFrameKept))
                        NoChains("the frame's list holds an entry of type " + std::to_string(t) + ", whose share of the slot's arena isn't known");
                    if (t != 249 && t != 254)
                        kind = t;
                    if (t != 249 && kind == 1)
                    {
                        bool fffd = false;
                        const std::set<uint32_t> objects = FrameChainObjects(cat, at, r, fffd);
                        if (t == 1)
                        {
                            bool seen = false;
                            for (const uint32_t o : objects)
                                seen = seen || shown.count(o) != 0;
                            const bool alternative = k + 1 < kept.size() && (kept[k + 1].first == 249 || kept[k + 1].first == 254);
                            if (!fffd && !seen && !alternative)
                            {
                                ++out.leftOut;
                                continue;
                            }
                            ++out.chains;
                            nodes += PU8(cat, at + r);
                        }
                        out.objects.insert(objects.begin(), objects.end());
                    }
                    else if (t != 249 && kind == 0)
                    {
                        Span(0, cat.size(), at + r, 60, "a frame's swinging piece");
                        out.objects.insert((uint32_t(cat[at + r + 50]) << 8 | cat[at + r + 51]) & 0x7FF);
                    }
                    else if (t != 249 && kind == 250)
                    {
                        const uint32_t pair = PU32(cat, at + r + 2);
                        out.objects.insert(pair >> 16);
                        out.objects.insert(pair & 0xFFFF);
                    }
                    out.entries.push_back(kept[k]);
                }
            }
            catch (const PhysicsUnsupported& e)
            {
                NoChains(e.what());
            }
            out.arena = 64 * nodes;
            return out;
        }

        // The frame's objects free for the chains', by index (tnmodel.py's chain_room, which says which).
        std::vector<uint32_t> ChainRoom(const Model& base, const Frame& frame, const Bytes& cat, const std::set<uint32_t>& stays, bool clothStays)
        {
            std::set<uint32_t> named;
            std::set<int64_t> cloth;
            for (const Command& c : frame.program)
                named.insert(c.object);
            if (clothStays)
            {
                try
                {
                    if (const uint32_t mc = PU32(cat, 20))
                        for (const uint64_t cd : ClothSheets(cat, mc, cat.size()))
                            for (const uint64_t g : GridWrites(cat, cd, mc, cat.size()))
                                cloth.insert(int64_t(PI32(cat, g + 24)));
                }
                catch (const PhysicsUnsupported&)
                {
                    return {};
                }
            }
            std::vector<uint32_t> out;
            for (uint32_t k = 0; k < base.objects.size(); ++k)
            {
                if (named.count(k) || stays.count(k) || cloth.count(int64_t(k)))
                    continue;
                bool eye = false;
                for (const Bytes& rec : base.objects[k].meshes)
                    eye = eye || MeshWord(rec, 12) == kMaterialEyes;
                if (!eye)
                    out.push_back(k);
            }
            return out;
        }

        // The report's line for the fit's chains left out, if any (tnmodel.py's chains_lines).
        std::vector<std::string> ChainsLines(const Physics& plan)
        {
            std::string line;
            for (const auto& [kind, n] : plan.chainsKinds)
                line += (line.empty() ? "" : "; ") + std::to_string(n) + " " + kind;
            for (const std::string& why : plan.chainsOut)
                line += (line.empty() ? "" : "; ") + why;
            if (line.empty())
                return {};
            return { "chains left out: " + line };
        }

        // Moves a chain's collider by d (tnmodel.py's _move_chain_collider).
        void MoveChainCollider(Bytes& blob, uint64_t c, const Vec3& d)
        {
            const uint8_t t = blob[c + 1];
            if (t == 0 || t == 1 || t == 5)
                for (size_t k = 0; k < 3; ++k)
                {
                    AddF(blob, c + 4 + 8 * k, d[k]);
                    AddF(blob, c + 8 + 8 * k, d[k]);
                }
            else if (t == 6)
            {
                blob[c + 1] = 2;
                MoveCollider(blob, c, d);
                blob[c + 1] = 6;
            }
            else
                MoveCollider(blob, c, d);
        }

        // The fit's chains made the converted model's, in the list's blob, and its guards (tnmodel.py's chain_records,
        // which says how); the outputs of later chains writing an object at its first's anchor marked 0x0800, written
        // but not drawn.
        void ChainRecords(Physics& plan, Bytes& blob, const PlacedMap& placed, const Model& suit, const Moves& moves, std::set<uint64_t>& moved,
            int headChains, uint64_t arena, const AnchoredMap* anchored, uint64_t frameChains = 0, uint64_t frameArena = 0)
        {
            if (int64_t(plan.chains.size()) + headChains + int64_t(frameChains) > int64_t(kChainSlots))
                NoChains(std::to_string(plan.chains.size()) + " chains and the head's " + std::to_string(headChains) +
                    (frameChains ? " and the frame's list's " + std::to_string(frameChains) : std::string()) + ", over a slot's " +
                    std::to_string(kChainSlots));
            if (arena + 64 * plan.chainNodes > kRingArena)
                NoChains("rings and chains of " + std::to_string(arena + 64 * plan.chainNodes) + " bytes of the slot's arena");
            if (frameArena + arena + 64 * plan.chainNodes > kSlotArena)
                NoChains("the frame's list's " + std::to_string(frameArena) + " bytes of the slot's arena and the rings' and chains' " +
                    std::to_string(arena + 64 * plan.chainNodes) + ", over its " + std::to_string(kSlotArena));
            const auto moveOf = [&](int64_t joint) -> const Vec3* {
                return joint == kJointPelvis ? &moves.pelvis : joint == kJointChest ? &moves.chest : joint == kJointHead ? &moves.head : nullptr;
            };
            std::map<uint64_t, uint32_t> objects;
            for (const uint64_t r : plan.chains)
            {
                const uint32_t out = PU32(blob, r + 76);
                objects[r] = uint32_t(PU8(blob, out + 2) << 8 | PU8(blob, out + 3)) & 0x7FF;
            }
            std::set<uint64_t> refs;
            for (const uint64_t r : plan.chains)
            {
                // Its joint, read before its references are rewritten. ChainCheck checked it, but an earlier chain's
                // rewrites may have landed on it (references overlapping another record: a damaged swimsuit).
                const uint32_t o = objects.at(r);
                const uint8_t joint = PU8(blob, r + 1);
                const Vec3* move = moveOf(joint);
                if (!move)
                    NoChains("a chain on joint " + std::to_string(joint) + " after the chains' rewrites");
                const Vec3& d = *move;
                for (const uint64_t q : ChainRefs(blob, r, ChainOffsets(blob, r)))
                    if (refs.insert(q).second)
                        PutU32At(blob, q, Remap(PU32(blob, q), int64_t(o), plan, suit, placed, true));
                const auto aref = plan.anchorRefs.find(r);
                const std::optional<Live> live = plan.anchors.count(r) ? LiveAnchor(aref == plan.anchorRefs.end() ? nullptr : &aref->second, anchored,
                    joint) : std::nullopt;
                if (live)
                {
                    for (size_t k = 0; k < 3; ++k)
                        PutF32At(blob, r + 20 + 4 * k, live->place[k]);
                    PutU32At(blob, r + 68, live->word);
                    blob[r + 2] = uint8_t(live->object);
                    ++plan.live;
                }
                else if (const auto a = plan.anchors.find(r); a != plan.anchors.end())
                {
                    for (size_t k = 0; k < 3; ++k)
                        PutF32At(blob, r + 20 + 4 * k, a->second[k] + d[k]);
                    PutU32At(blob, r + 68, 0);
                    blob[r + 2] = 0;
                }
                else
                    Add3(blob, r + 20, d);
                if (const uint32_t col = PU32(blob, r + 72))
                    for (const uint64_t c : ChainColliders(blob, col))
                    {
                        if (!moved.insert(c).second)
                            continue;
                        if (blob[c] == kSpine)
                        {
                            blob[c] = uint8_t(kJointPelvis);
                            MoveChainCollider(blob, c, moves.spine);
                        }
                        else if (const Vec3* dc = moveOf(blob[c]))
                            MoveChainCollider(blob, c, *dc);
                    }
                PutU32At(blob, r + 92, 0);
                PutU32At(blob, r + 96, 0);
            }
            std::map<uint32_t, uint64_t> first;
            for (const uint64_t r : plan.chains)
            {
                const uint32_t o = objects.at(r);
                uint32_t target = Target(int64_t(o), plan, placed);
                const auto f = first.find(o);
                if (f == first.end())
                {
                    first.emplace(o, r);
                    const uint32_t out = PU32(blob, r + 76);
                    PutU32At(blob, out, 0xFFFF0000u | target);
                    continue;
                }
                const uint64_t fr = f->second;
                if (blob[r + 1] == blob[fr + 1] && std::equal(blob.begin() + ptrdiff_t(r + 20), blob.begin() + ptrdiff_t(r + 32), blob.begin() + ptrdiff_t(fr + 20)) &&
                    PU32(blob, r + 68) == PU32(blob, fr + 68))
                    target |= 0x0800;
                else if (PU32(blob, r + 76) == PU32(blob, fr + 76))
                    continue;
                const uint64_t at = A16(blob.size());
                blob.resize(size_t(at), 0);
                Bytes block;
                for (const uint32_t v : { 0xFFFF0000u | target })
                    for (int sh = 24; sh >= 0; sh -= 8)
                        block.push_back(uint8_t(v >> sh));
                Append(blob, block);
                PutU32At(blob, r + 76, uint32_t(at));
            }
        }

        Bytes PhysicsCatalog(const Bytes& frameCat, bool carriesHead, int headRings, const Model& suit, const Bytes& suitCat, size_t root,
            Physics& plan, const PlacedMap& placed, const Moves& moves, const std::set<uint32_t>& shown, int headChains,
            const AnchoredMap* anchored = nullptr, int headPieces = 0)
        {
            Bytes cat = frameCat;
            if (cat.size() < 24 || memcmp(cat.data(), "CAT\0", 4) != 0)
                Unsupported("the frame's catalog isn't one");
            const auto moveOf = [&](int64_t joint) -> const Vec3* {
                return joint == kJointPelvis ? &moves.pelvis : joint == kJointChest ? &moves.chest : nullptr;
            };
            if (!plan.rings.empty() || !plan.chains.empty())
            {
                std::vector<std::pair<uint8_t, uint32_t>> frameEntries, kept;
                const uint64_t frameList = PhysicsList(cat, frameEntries);
                if (carriesHead)
                    for (size_t j = 0; j < frameEntries.size(); ++j)
                    {
                        const auto [t, r] = frameEntries[j];
                        if ((t == 249 || t == 254) && j && frameEntries[j - 1].first == 2)
                            Unsupported("the frame's rings have alternatives");
                        if (t != 2)
                            kept.push_back({ t, r });
                    }
                uint64_t frameChains = 0, frameArena = 0;
                if (carriesHead && frameList && !plan.chains.empty())
                {
                    // The frame's list stays (its records hold the head it carries: Tina's hair), and its chains that move
                    // only what the conversion hides make room for the swimsuit's (FrameKeeps), which mustn't go into an
                    // object the entries it keeps write or draw.
                    FrameKept keeps = FrameKeeps(cat, frameList, kept, shown);
                    kept = std::move(keeps.entries);
                    plan.frameChainsLeftOut = keeps.leftOut;
                    plan.frameChains = frameChains = keeps.chains;
                    frameArena = keeps.arena;
                    std::set<uint32_t> clash;
                    for (const auto& [o, target] : plan.chainTargets)
                        if (keeps.objects.count(target))
                            clash.insert(target);
                    if (!clash.empty())
                        NoChains("the chains' object " + std::to_string(*clash.begin()) + ", which the frame's own list writes or draws");
                }
                const size_t room = RingRoom(kept, headPieces, plan.rings.size());
                if (plan.rings.size() + size_t(std::max(headRings, 0)) > room)
                    MergeRings(plan, int(room) - std::max(headRings, 0));
                if (plan.rings.size() + size_t(std::max(headRings, 0)) > room)
                    Unsupported(std::to_string(plan.rings.size()) + " rings and the head's " + std::to_string(headRings) + ", over a slot's " +
                        std::to_string(room));
                Bytes& blob = plan.blob;
                uint64_t arena = 0;
                std::set<uint64_t> moved;
                for (const uint64_t r : plan.rings)
                {
                    const Ring ring = RingBlocks(blob, r);
                    arena += ring.cols * 32ull + A16(ring.rows * 4ull) + ring.cols * (ring.rows + 1ull) * 64; // as the game allocates it
                    blob[r + 3] = 0;
                    const uint32_t ro = uint32_t(blob[r + 4] << 8 | blob[r + 5]) & 0x7FF;
                    const uint32_t target = Target(int64_t(ro), plan, placed);
                    blob[r + 4] = uint8_t(target >> 8);
                    blob[r + 5] = uint8_t(target);
                    for (const uint64_t q : RingRefs(blob, ring.offs[4], ring.groups))
                        PutU32At(blob, q, Remap(PU32(blob, q), int64_t(ro), plan, suit, placed, true));
                    const Vec3* anchors = moveOf(blob[r + 2]);
                    if (!anchors)
                        Unsupported("a ring on joint " + std::to_string(blob[r + 2]));
                    for (uint32_t c = 0; c < ring.cols; ++c)
                        Add3(blob, ring.offs[3] + 16ull * c, *anchors);
                    for (const uint64_t c : Colliders(blob, ring.offs[5]))
                    {
                        moved.insert(c);
                        if (const Vec3* d = moveOf(blob[c]))
                            MoveCollider(blob, c, *d);
                        else if (blob[c] == kSpine)
                        {
                            blob[c] = uint8_t(kJointPelvis);
                            MoveCollider(blob, c, moves.spine);
                        }
                    }
                    // The normals block (R+80) isn't taken: the normals stay at rest, as on DOA4's own skirts.
                    PutU32At(blob, r + 80, 0);
                }
                if (arena > kRingArena)
                    Unsupported("rings of " + std::to_string(arena) + " bytes of the slot's arena");
                if (!plan.chains.empty())
                    ChainRecords(plan, blob, placed, suit, moves, moved, headChains, arena, anchored, frameChains, frameArena);
                const uint64_t at = A16(cat.size());
                cat.resize(size_t(at), 0);
                if (carriesHead && frameList)
                {
                    // The frame's list stays where it is (its records have the costume's head: Tina's hair), its own
                    // rings replaced by the swimsuit's, whose records follow the catalog with its chains', their offsets
                    // from its list.
                    const int64_t need = int64_t(kept.size() + plan.rings.size() + plan.chains.size()) - int64_t(frameEntries.size());
                    if (need > 0)
                    {
                        // Room: the frame's vertex copies (type 250) between objects whose own meshes the conversion all
                        // hides, as many as the rings need, those from the objects the frame's own rings wrote first, then
                        // in the list's order (tnmodel.py's physics_catalog says why).
                        std::set<uint32_t> ringObjects;
                        for (const auto& [t, r] : frameEntries)
                            if (t == 2)
                                ringObjects.insert(PU32(cat, frameList + r + 4) >> 16 & 0x7FF);
                        std::vector<std::pair<int, size_t>> spare;
                        for (size_t k = 0; k < kept.size(); ++k)
                        {
                            if (kept[k].first != 250)
                                continue;
                            const uint32_t pair = PU32(cat, frameList + kept[k].second + 2);
                            const uint32_t src = pair >> 16, dst = pair & 0xFFFF;
                            if (shown.count(src) || shown.count(dst) || (k + 1 < kept.size() && (kept[k + 1].first == 249 || kept[k + 1].first == 254)))
                                continue;
                            spare.push_back({ ringObjects.count(src) ? 0 : 1, k });
                        }
                        std::sort(spare.begin(), spare.end());
                        if (spare.size() >= size_t(need))
                        {
                            std::set<size_t> drop;
                            for (size_t i = 0; i < size_t(need); ++i)
                                drop.insert(spare[i].second);
                            std::vector<std::pair<uint8_t, uint32_t>> left;
                            for (size_t k = 0; k < kept.size(); ++k)
                                if (!drop.count(k))
                                    left.push_back(kept[k]);
                            kept = std::move(left);
                            plan.copiesLeftOut = uint64_t(need);
                        }
                    }
                    if (kept.size() + plan.rings.size() + plan.chains.size() > frameEntries.size())
                    {
                        if (!plan.chains.empty())
                            NoChains("no room in the frame's physics list");
                        Unsupported("no room in the frame's physics list");
                    }
                    const uint64_t shift = at - frameList;
                    for (const uint64_t r : plan.rings)
                        for (size_t i = 0; i < 10; ++i)
                            if (const uint32_t o = PU32(blob, r + 56 + 4 * i))
                                PutU32At(blob, r + 56 + 4 * i, uint32_t(o + shift));
                    // A chain's blocks (R+72 to R+96), as the game relocates them: from the list.
                    for (const uint64_t r : plan.chains)
                        for (size_t i = 0; i < 7; ++i)
                            if (const uint32_t o = PU32(blob, r + 72 + 4 * i))
                                PutU32At(blob, r + 72 + 4 * i, uint32_t(o + shift));
                    std::vector<std::pair<uint8_t, uint32_t>> entries = kept;
                    for (const uint64_t r : plan.rings)
                        entries.push_back({ 2, uint32_t(r + shift) });
                    for (const uint64_t r : plan.chains)
                        entries.push_back({ 1, uint32_t(r + shift) });
                    for (size_t i = 0; i <= entries.size(); ++i)
                    {
                        const size_t e = size_t(frameList + 8 * i);
                        const auto [t, r] = i < entries.size() ? entries[i] : std::pair<uint8_t, uint32_t>{ 0xFF, 0 };
                        cat[e] = t;
                        cat[e + 1] = cat[e + 2] = cat[e + 3] = 0;
                        SetU32(cat, e + 4, r);
                    }
                }
                else
                {
                    // The fit's list after the catalog, as the new physics list: its rings, then its chains.
                    std::vector<std::pair<uint8_t, uint64_t>> entries;
                    for (const uint64_t r : plan.rings)
                        entries.push_back({ 2, r });
                    for (const uint64_t r : plan.chains)
                        entries.push_back({ 1, r });
                    for (size_t i = 0; i <= entries.size(); ++i)
                    {
                        const size_t e = 8 * i;
                        Span(0, blob.size(), e, 8, "a physics list's entry");
                        blob[e] = i < entries.size() ? entries[i].first : 0xFF;
                        blob[e + 1] = blob[e + 2] = blob[e + 3] = 0;
                        SetU32(blob, e + 4, i < entries.size() ? uint32_t(entries[i].second) : 0);
                    }
                    SetU32(cat, 8, uint32_t(at));
                }
                Append(cat, blob);
            }
            else if (!carriesHead)
                SetU32(cat, 8, 0); // the frame's physics list goes all the same (it moved only its hidden geometry): none, as lei06 has
            if (plan.cloth)
            {
                const uint64_t old = PU32(frameCat, 20);
                Bytes spare;
                if (old)
                {
                    const std::vector<uint64_t> frameSheets = ClothSheets(frameCat, old, frameCat.size());
                    if (!frameSheets.empty() && carriesHead)
                        Unsupported("the frame's cloth sheets are its head's");
                    if (const uint64_t sp = PU32(frameCat, old + 32))
                    {
                        // Its SPARE_CHUNK runs to the catalog's end: nothing the header, the sections or the sheets name
                        // lies after its start.
                        const uint64_t at = old + sp;
                        std::vector<uint64_t> named;
                        for (const uint64_t o : { 4u, 8u, 12u, 16u })
                            named.push_back(PU32(frameCat, o));
                        named.insert(named.end(), frameSheets.begin(), frameSheets.end());
                        for (uint64_t k = PU32(frameCat, 4); k; k += 8)
                        {
                            Span(0, frameCat.size(), k, 8, "the frame's sections");
                            if (!frameCat[k])
                                break;
                            named.push_back(PU32(frameCat, k + 4));
                        }
                        if (!Named(frameCat, at, "SPARE_CHUNK") || std::any_of(named.begin(), named.end(), [&](uint64_t v) { return v >= at; }))
                            Unsupported("the frame's SPARE_CHUNK isn't its catalog's last block");
                        spare.assign(frameCat.begin() + ptrdiff_t(at), frameCat.end());
                    }
                }
                Bytes mc(suitCat.begin() + ptrdiff_t(plan.clothAt), suitCat.begin() + ptrdiff_t(plan.clothEnd));
                PadTo(mc, size_t(A16(mc.size())));
                PutU32At(mc, 32, spare.empty() ? 0 : uint32_t(mc.size()));
                Append(mc, spare);
                for (const uint64_t cd : plan.sheets)
                {
                    const uint64_t c = cd - plan.clothAt;
                    // Each sheet's points and pins in its joint's space, moved as the parts on that joint (pelvis or chest).
                    const Vec3* hang = moveOf(PI32(mc, c + PU32(mc, c + 0x20) + 48));
                    if (!hang)
                        Unsupported("a sheet hung on another joint than the pelvis or the chest");
                    const uint64_t gd = c + PU32(mc, c + 0x24);
                    const uint64_t points = gd + PU32(mc, gd + 32), count = PU32(mc, gd + 36);
                    for (uint64_t k = 0; k < count; ++k)
                        Add3(mc, points + 48 * k, *hang);
                    if (PU32(mc, c + 0x2C))
                    {
                        const uint64_t fx = c + PU32(mc, c + 0x2C);
                        const uint64_t pins = fx + PU32(mc, fx + 24);
                        for (uint64_t k = 0, n = PU32(mc, fx + 28); k < n; ++k)
                            Add3(mc, pins + 32 * k, *hang);
                    }
                    for (const uint64_t e : Primitives(mc, c, 0, mc.size()))
                    {
                        const int32_t t = PI32(mc, e), j = PI32(mc, e + 4);
                        if (j == kSpine)
                        {
                            // DOAX2's spine, which DOA4 doesn't have: onto the pelvis, as the rings' colliders go.
                            PutU32At(mc, e + 4, uint32_t(kJointPelvis));
                            Add3(mc, e + 48, moves.spine);
                        }
                        else if ((t == 1 || t == 2 || t == 4 || t == 8 || t == 9) && moveOf(j))
                            Add3(mc, e + 48, *moveOf(j));
                        if (t == 9)
                        {
                            const int32_t j2 = PI32(mc, e + 96);
                            if (j2 == kSpine)
                            {
                                PutU32At(mc, e + 96, uint32_t(kJointPelvis));
                                Add3(mc, e + 80, moves.spine);
                            }
                            else if (moveOf(j2))
                                Add3(mc, e + 80, *moveOf(j2));
                        }
                    }
                    PutU32At(mc, c + 0x48, 0);
                    for (const uint64_t g : GridWrites(mc, c, 0, mc.size()))
                    {
                        const int32_t go = PI32(mc, g + 24);
                        PutU32At(mc, g + 24, Target(int64_t(go), plan, placed));
                        for (uint64_t k = g + PU32(mc, g + 28);; k += 4)
                        {
                            const uint32_t w = PU32(mc, k);
                            if (w == 0xFFFFFFFF)
                                break;
                            if (!(w & 0x80000000))
                                PutU32At(mc, k, Remap(w, int64_t(go), plan, suit, placed, false));
                        }
                    }
                }
                const uint64_t at = A16(cat.size());
                cat.resize(size_t(at), 0);
                Append(cat, mc);
                SetU32(cat, 20, uint32_t(at));
            }
            return cat;
        }

        // --- breast motion: DOA4's chest morph moves the converted chest, and its twins' moving parts through aliases
        // (tnmodel.py's chest_motion, alias_plan, split_twin, seam_points, window, list_motion and motion_catalog, which
        // say how; analysis/doax2_swimsuits.md, Milestones 10, 13, 14 and 15) -----------------------------------------

        // Whatever keeps the breast motion from being taken: the chest stays rigid, as before.
        struct MotionUnsupported : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        [[noreturn]] void NoMotion(const std::string& why)
        {
            throw MotionUnsupported(why);
        }

        constexpr uint32_t kMotionSlot = 4;
        constexpr size_t kUp = 5, kDown = 6;
        // DOAX2's targets that move the breasts sideways and fore and aft, as the converted chest's patterns 3 to 6: +x,
        // -x, +z, -z (tnmodel.py's SWAY).
        constexpr size_t kSway[4] = { 1, 4, 2, 3 };
        constexpr double kSeamCells = 20000.0, kWindowCells = 25.0;
        // The share of DOAX2's down and up targets the converted chest's patterns move (1 and 2, and each breast's own, 7
        // to 10), the same for every girl and swimsuit (tnmodel.py's MOTION_SCALE, which says why), and of its targets 1-4
        // (SWAY_SCALE: the user's look passed it).
        constexpr double kMotionScale = 0.67;
        constexpr double kSwayScale = 0.67;
        // DOAX2's midline (tnmodel.py's SIDE): side A's weights beyond +kSide in x, side B's beyond -kSide, both between.
        constexpr double kSide = 0.03;

        uint32_t MU32(const Bytes& b, uint64_t o)
        {
            if (o > b.size() || b.size() - o < 4)
                NoMotion("a reference out of the catalog (" + HexOf(o) + ")");
            return uint32_t(b[o]) << 24 | uint32_t(b[o + 1]) << 16 | uint32_t(b[o + 2]) << 8 | b[o + 3];
        }

        bool Magic(const Bytes& b, uint64_t at, const char (&magic)[5])
        {
            return at <= b.size() && b.size() - at >= 4 && memcmp(b.data() + at, magic, 4) == 0;
        }

        Vec3 F3(const Bytes& b, size_t o)
        {
            const In in{ b };
            return { in.F32(o), in.F32(o + 4), in.F32(o + 8) };
        }

        double Length(const Vec3& a, const Vec3& b)
        {
            const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }

        // A geometry's positions (tnmodel.py's Model.positions).
        std::vector<Vec3> Positions(const DeclInfo& d, const Bytes& vb)
        {
            const Element* pos = nullptr;
            for (const Element& e : d.elements)
                if (!pos && e.stream == 0 && e.usage == kPosition && e.index == 0)
                    pos = &e;
            if (!pos)
                Fail("a geometry without positions");
            const In in{ vb };
            const uint32_t st = Stride(d.elements, 0);
            std::vector<Vec3> out;
            for (uint32_t v = 0; v < d.vertices; ++v)
            {
                const std::vector<double> p = Decode(pos->type, in, size_t(v) * st + pos->offset);
                if (p.size() < 3)
                    Fail("a geometry's positions aren't three values");
                out.push_back({ p[0], p[1], p[2] });
                CheckPlace(out.back());
            }
            return out;
        }

        using Cell = std::array<int64_t, 3>;

        // A place's cell, of 1 / scale m. The place is checked here too, where a model's places (with their nodes'
        // matrices) go into the maps by cells.
        Cell CellOf(const Vec3& p, double scale)
        {
            CheckPlace(p);
            return { int64_t(std::floor(p[0] * scale)), int64_t(std::floor(p[1] * scale)), int64_t(std::floor(p[2] * scale)) };
        }

        // The cells a map's queries from `places` can look in: those of the places, `pad` cells more each way. A map takes
        // a triangle's or segment's cells only there (Within): the cells its queries look in are the same, and a damaged
        // model's triangle metres across can't take a cell for each centimetre of it (tnmodel.py's _reach).
        using CellBox = std::array<Cell, 2>;
        CellBox Reach(const std::vector<Vec3>& places, double scale, int64_t pad)
        {
            CellBox box{};
            for (size_t i = 0; i < places.size(); ++i)
            {
                const Cell c = CellOf(places[i], scale);
                for (size_t k = 0; k < 3; ++k)
                {
                    box[0][k] = i ? std::min(box[0][k], c[k] - pad) : c[k] - pad;
                    box[1][k] = i ? std::max(box[1][k], c[k] + pad) : c[k] + pad;
                }
            }
            return box;
        }

        // The cells from `a` to `b` inside `reach`.
        void Within(Cell& a, Cell& b, const CellBox& reach)
        {
            for (size_t k = 0; k < 3; ++k)
            {
                a[k] = std::max(a[k], reach[0][k]);
                b[k] = std::min(b[k], reach[1][k]);
            }
        }

        // A vertex's places in the chest morph's patterns: at rest, down and up, then at DOAX2's targets 1-4 (kSway), then
        // at side A's down and up and side B's (ListMotion).
        using MotionValue = std::array<Bytes, kMotionPatterns>;
        // A vertex the chest morph lists in a geometry: its byte offset there and its places.
        using Listed = std::vector<std::pair<uint32_t, MotionValue>>;

        // A twin the chest morph moves through an alias (AliasPlan): its object and its moving part's geometry (SplitTwin),
        // stride and vertices, and the vertices listed in it.
        struct Twin
        {
            uint32_t object = 0, local = 0, stride = 0, vertices = 0;
            Listed listed;
        };

        // A skin vertex CoverHold holds: its factor and the cloth's six target displacements over it.
        struct Held
        {
            double k = 1.0;
            std::array<Vec3, 6> cloth{};
        };
        using HeldMap = std::map<std::pair<size_t, size_t>, std::map<uint32_t, Held>>;
        // CoverHold's numbers, for the report (tnmodel.py's cover_hold's).
        struct CoverStats
        {
            size_t places = 0, covered = 0, held = 0;
            double deepest = 0.0, least = 1.0;
        };

        // The breast motion a conversion carries (ChestMotionOf): the frame's chest morph (its MPV's place, the object, the
        // geometries it writes), the scales for DOAX2's down and up targets (kMotionScale) and its targets 1-4
        // (kSwayScale), the twins it moves through aliases ((part, geometry)) and why the others aren't (AliasPlan), the
        // seam points by the window's cells, and what Assemble lists: the morph's entries and their values (MotionValue),
        // the chest's object's geometries it made CPU-written, and each alias made; and the values MotionCatalog kept,
        // those the entries share once. And the skin under the swimsuit's cloth held back (CoverHold): each held vertex
        // by (part, geometry) and vertex, and the report's numbers.
        struct ChestMotion
        {
            uint64_t mpv = 0;
            uint32_t object = 0;
            std::set<uint32_t> geometries;
            double down = 1.0, up = 1.0, sway = 1.0;
            std::set<std::pair<size_t, size_t>> aliased;
            std::vector<std::string> refused;
            std::map<Cell, std::vector<Vec3>> seams;
            std::vector<uint32_t> entries;
            std::vector<MotionValue> values;
            std::vector<uint32_t> written;
            std::vector<Twin> twins;
            size_t distinct = 0;
            HeldMap held;
            CoverStats cover;
        };

        // The frame's chest morph (its catalog's MPV slot 4: three patterns of the chest object's vertices, rest, down and
        // up, which DOA4's spring blends) and the scale for DOAX2's targets (kMotionScale), where the frame's patterns and
        // DOAX2's body's chest targets move (tnmodel.py's chest_motion).
        ChestMotion ChestMotionOf(const Frame& frame, const Bytes& cat, const Model& body)
        {
            if (cat.size() < 24 || memcmp(cat.data(), "CAT\0", 4) != 0)
                NoMotion("the frame's catalog isn't one");
            const uint64_t mpv = MU32(cat, 12);
            if (!mpv || !Magic(cat, mpv, "MPV\0") || MU32(cat, mpv + 32) <= kMotionSlot)
                NoMotion("the frame has no chest morph");
            const uint64_t p = MU32(cat, mpv + 36 + 4 * kMotionSlot), mpp = mpv + p;
            if (!p || !Magic(cat, mpp, "MPP\0"))
                NoMotion("the frame has no chest morph");
            const uint32_t obj = MU32(cat, mpp + 12), mode = MU32(cat, mpp + 16), n = MU32(cat, mpp + 20), lst = MU32(cat, mpp + 24);
            const auto chest = frame.rigid.find(kJointChest);
            if (mode != 0 || n != 3 || chest == frame.rigid.end() || obj != chest->second)
                NoMotion("the frame's chest morph isn't three patterns of positions on its chest's object (object " + std::to_string(obj) +
                    ", mode " + std::to_string(mode) + ", " + std::to_string(n) + " patterns)");
            // The runtime would take the frame's own morph for a converted one (its patterns 3 to 6 and the spring's state).
            if (MU32(cat, mpp + 4) == kMotionMarker)
                NoMotion("the frame's chest morph carries the converted one's marker");
            ChestMotion m;
            m.mpv = mpv;
            m.object = obj;
            uint64_t pats[3];
            for (size_t k = 0; k < 3; ++k)
                pats[k] = MU32(cat, mpp + 28 + 4 * k);
            uint64_t values = 0;
            for (uint64_t k = mpp + lst;; k += 4)
            {
                const uint32_t e = MU32(cat, k);
                if (e == 0xFFFFFFFF)
                    break;
                if (values == 0 || (e & 0x80000000))
                    ++values;
                m.geometries.insert((e >> 24) & 0x7F);
                if (values > 0x100000)
                    NoMotion("the frame's chest morph's list doesn't end");
            }
            if (!values)
                NoMotion("the frame's chest morph lists nothing");
            for (const uint64_t po : pats)
                if (mpp + po + 12 * values > cat.size())
                    NoMotion("the frame's chest morph's patterns run past its catalog");
            // Whether both move, down and up: the farthest any vertex goes in the frame's patterns, and in the targets of
            // DOAX2's body's chest. The scale doesn't depend on them (kMotionScale; until milestone 12 it was their ratio).
            double own[2] = { 0.0, 0.0 };
            for (uint64_t v = 0; v < values; ++v)
            {
                const Vec3 rest = F3(cat, size_t(mpp + pats[0] + 12 * v));
                for (size_t i = 1; i <= 2; ++i)
                    own[i - 1] = std::max(own[i - 1], Length(F3(cat, size_t(mpp + pats[i] + 12 * v)), rest));
            }
            const std::vector<size_t> rig = RigNodes(body, body.Root(0));
            const size_t chestNode = rig[size_t(kChest)];
            if (body.hie[chestNode].a >= body.objects.size())
                Fail("the body's chest carries an object the model doesn't have");
            double theirs[2] = { 0.0, 0.0 };
            for (const DeclInfo& d : body.objects[body.hie[chestNode].a].decls)
            {
                if (d.streams.size() <= kDown)
                    continue;
                const std::vector<Vec3> base = Positions(d, body.DeclVbs(d)[0]);
                const Bytes targets[2] = { body.Vb(d.streams[kDown][0]), body.Vb(d.streams[kUp][0]) };
                const uint32_t strides[2] = { d.streams[kDown][1], d.streams[kUp][1] };
                for (uint32_t v = 0; v < d.vertices; ++v)
                    for (size_t i = 0; i < 2; ++i)
                        theirs[i] = std::max(theirs[i], Length(F3(targets[i], size_t(v) * strides[i]), base[v]));
            }
            if (!theirs[0] || !theirs[1] || !own[0] || !own[1])
                NoMotion("no breast targets in DOAX2's body, or no motion in the frame's");
            m.down = kMotionScale;
            m.up = kMotionScale;
            m.sway = kSwayScale;
            return m;
        }

        template <typename T, typename F>
        void ForNear(const std::map<Cell, std::vector<T>>& cells, const Cell& c, const F& f)
        {
            for (int64_t dx = -1; dx <= 1; ++dx)
                for (int64_t dy = -1; dy <= 1; ++dy)
                    for (int64_t dz = -1; dz <= 1; ++dz)
                        if (const auto it = cells.find({ c[0] + dx, c[1] + dy, c[2] + dz }); it != cells.end())
                            for (const T& item : it->second)
                                f(item);
        }

        // A DOAX2 geometry's breast targets the converted chest's patterns take, in their order (down, up, then kSway's):
        // each its vertex buffer and its stride (tnmodel.py's _targets).
        struct MorphTarget
        {
            Bytes vb;
            uint32_t stride = 0;
        };
        std::vector<MorphTarget> TargetsOf(const Model& m, const DeclInfo& d)
        {
            std::vector<MorphTarget> out;
            for (const size_t s : { kDown, kUp, kSway[0], kSway[1], kSway[2], kSway[3] })
                out.push_back({ m.Vb(d.streams[s][0]), d.streams[s][1] });
            return out;
        }

        // Which of a DOAX2 geometry's vertices its breast targets move: each one whose down or up target, or one of the
        // other four (kSway), isn't its place at rest (tnmodel.py's moving).
        std::vector<bool> Moving(const Model& m, const DeclInfo& d)
        {
            const std::vector<Vec3> base = Positions(d, m.DeclVbs(d)[0]);
            const std::vector<MorphTarget> targets = TargetsOf(m, d);
            std::vector<bool> out;
            for (uint32_t v = 0; v < d.vertices; ++v)
            {
                bool moves = false;
                for (const MorphTarget& t : targets)
                {
                    const Vec3 p = F3(t.vb, size_t(v) * t.stride);
                    for (size_t k = 0; k < 3; ++k)
                        moves = moves || p[k] != base[v][k];
                }
                out.push_back(moves);
            }
            return out;
        }

        // A twin's mesh's strips (primitive restarts between them) by part: the moving part's (a triangle with a vertex
        // one of DOAX2's breast targets moves) and the rest's, in DOAX2's vertex numbers. A strip whose real triangles are
        // all one part's stays whole; one with both parts' is cut into its real triangles, an odd one with its first two
        // vertices swapped; one with no real triangle goes (tnmodel.py's split_strips, which says why).
        std::array<Strips, 2> SplitStrips(const uint16_t* indices, size_t count, const std::vector<bool>& moving)
        {
            std::array<Strips, 2> out;
            std::vector<uint16_t> strip;
            for (size_t k = 0; k <= count; ++k)
            {
                if (k < count && indices[k] != 0xFFFF)
                {
                    strip.push_back(indices[k]);
                    continue;
                }
                std::vector<std::pair<size_t, size_t>> tris;
                for (size_t t = 0; t + 2 < strip.size(); ++t)
                {
                    const uint16_t a = strip[t], b = strip[t + 1], c = strip[t + 2];
                    if (a == b || b == c || a == c)
                        continue;
                    if (a >= moving.size() || b >= moving.size() || c >= moving.size())
                        Fail("a mesh's index past its geometry's vertices");
                    tris.push_back({ t, moving[a] || moving[b] || moving[c] ? 0 : 1 });
                }
                bool one = !tris.empty();
                for (const auto& [t, part] : tris)
                    one = one && part == tris[0].second;
                if (one)
                    out[tris[0].second].push_back(strip);
                else
                    for (const auto& [t, part] : tris)
                    {
                        const uint16_t a = strip[t], b = strip[t + 1], c = strip[t + 2];
                        out[part].push_back(t % 2 ? std::vector<uint16_t>{ b, a, c } : std::vector<uint16_t>{ a, b, c });
                    }
                strip.clear();
            }
            return out;
        }

        // A twin cut in two for its alias (tnmodel.py's split_twin): its meshes' strips by part (SplitStrips), and each
        // part's vertices, DOAX2's numbers in order: the moving part's, which the morph writes through the alias, and the
        // rest's; a vertex both parts' triangles name is in both, at rest in each.
        struct TwinSplit
        {
            std::array<std::vector<uint32_t>, 2> vertices;
            std::vector<std::array<Strips, 2>> meshes;
        };

        std::vector<uint16_t> IndicesOf(const Model& m, const DeclInfo& d)
        {
            const Bytes ib = m.Ib(d.words[2]);
            std::vector<uint16_t> idx;
            for (size_t k = 0; k + 1 < ib.size(); k += 2)
                idx.push_back(uint16_t(ib[k] << 8 | ib[k + 1]));
            return idx;
        }

        TwinSplit SplitTwin(const Model& m, const DeclInfo& d, const std::vector<const Bytes*>& recs, const std::vector<bool>& moving)
        {
            const std::vector<uint16_t> idx = IndicesOf(m, d);
            TwinSplit out;
            std::array<std::set<uint32_t>, 2> used;
            for (const Bytes* rec : recs)
            {
                const uint32_t start = MeshWord(*rec, 4), cnt = MeshWord(*rec, 5);
                if (size_t(start) + cnt > idx.size())
                    Fail("a mesh's indices outside its geometry's");
                out.meshes.push_back(SplitStrips(idx.data() + start, cnt, moving));
                for (size_t p = 0; p < 2; ++p)
                    for (const auto& s : out.meshes.back()[p])
                        used[p].insert(s.begin(), s.end());
            }
            for (size_t p = 0; p < 2; ++p)
            {
                if (!used[p].empty() && *used[p].rbegin() >= d.vertices)
                    Fail("a mesh's index past its geometry's vertices");
                out.vertices[p].assign(used[p].begin(), used[p].end());
            }
            return out;
        }

        // What a twin's buffers add when it's cut in two and aliased (`st`, its converted stride), as WriteTpr puts them:
        // the moving part's three copies and index buffer and the alias's index buffer packed (kPack bytes apart), the
        // rest's vertex and index buffers each on a page of its own; less the twin's own vertex and index buffers, each on
        // its page (tnmodel.py's twin_cost).
        int64_t TwinCost(const Model& m, const DeclInfo& d, const std::vector<const Bytes*>& recs, const std::vector<bool>& moving, uint64_t st)
        {
            const TwinSplit split = SplitTwin(m, d, recs, moving);
            const std::vector<uint16_t> idx = IndicesOf(m, d);
            uint64_t whole = 0, parts[2] = { 0, 0 };
            for (const Bytes* rec : recs)
                whole += Stitch(idx.data() + MeshWord(*rec, 4), MeshWord(*rec, 5)).size();
            for (const auto& ms : split.meshes)
                for (size_t p = 0; p < 2; ++p)
                    parts[p] += JoinStrips(ms[p]).size();
            const auto vb = [&](uint64_t n) { return int64_t(Align(Align(size_t(st * n), 32), 0x1000)); };
            const auto ib = [](uint64_t n) { return int64_t(Align(Align(size_t(2 * n), 16), 0x1000)); };
            const auto packed = [](size_t bytes) { return int64_t(Align(bytes, kPack)); };
            return 3 * packed(Align(size_t(st * split.vertices[0].size()), 32)) + vb(split.vertices[1].size()) + packed(Align(size_t(2 * parts[0]), 16)) +
                ib(parts[1]) + packed(16) - vb(d.vertices) - ib(whole);
        }

        // Where a vertex the morph moves meets one it doesn't: a vertex one of DOAX2's breast targets moves, of a geometry the
        // morph writes (going into the chest's object with DOAX2's targets, or aliased: AliasPlan), within 1 / kSeamCells
        // m of a vertex it doesn't write, in DOAX2's bind pose, the body's and the fit's together, by the window's cells
        // (tnmodel.py's seam_points, which says why).
        std::map<Cell, std::vector<Vec3>> SeamPoints(const std::vector<Part>& parts, uint32_t chestObject,
            const std::set<std::pair<size_t, size_t>>& aliased)
        {
            std::map<Cell, std::vector<std::pair<Vec3, bool>>> places;
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (p.role == kRoleChain)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    const bool writes = d.streams.size() > kDown && (p.target == chestObject || aliased.count({ pi, li }));
                    const std::vector<bool> moves = writes ? Moving(*p.m, d) : std::vector<bool>();
                    const std::vector<Vec3> positions = Positions(d, p.m->DeclVbs(d)[0]);
                    for (size_t v = 0; v < positions.size(); ++v)
                    {
                        const Vec3& q = positions[v];
                        const Vec3 w{ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] };
                        places[CellOf(w, kSeamCells)].push_back({ w, writes && moves[v] });
                    }
                }
            }
            std::map<Cell, std::vector<Vec3>> seams;
            for (const auto& [c, items] : places)
                for (const auto& [w, inside] : items)
                {
                    if (!inside)
                        continue;
                    bool seam = false;
                    ForNear(places, c, [&](const std::pair<Vec3, bool>& q) {
                        seam = seam || (!q.second && Dist3(w.data(), q.first.data()) < 1.0 / kSeamCells);
                    });
                    if (seam)
                        seams[CellOf(w, kWindowCells)].push_back(w);
                }
            return seams;
        }

        // How much of the motion a vertex at `w` takes: nothing at a seam, all from 1 / kWindowCells m away, smoothly
        // between (tnmodel.py's window).
        double Window(const std::map<Cell, std::vector<Vec3>>& seams, const Vec3& w)
        {
            bool any = false;
            double best = 0.0;
            ForNear(seams, CellOf(w, kWindowCells), [&](const Vec3& q) {
                const double dx = w[0] - q[0], dy = w[1] - q[1], dz = w[2] - q[2];
                const double d2 = dx * dx + dy * dy + dz * dz;
                if (!any || d2 < best)
                    best = d2;
                any = true;
            });
            if (!any)
                return 1.0;
            const double t = std::sqrt(best) * kWindowCells;
            return t >= 1.0 ? 1.0 : t * t * (3.0 - 2.0 * t);
        }

        Bytes Packed3(const Vec3& p)
        {
            Bytes out;
            for (const double x : p)
                PutF32(out, x);
            return out;
        }

        // The chest morph's entries for a DOAX2 geometry it writes (tnmodel.py's list_motion, which says why): each vertex
        // a breast target moves, with its places (MotionValue: DOAX2's targets at the chest's scales and faded at the
        // seams, then its down and up again times the vertex's share of each side's weights, SideShare), in the geometry's
        // own space. With `into`, a twin's: (its byte offset, its places) go there instead, for its alias's entries; with
        // `place` too, the offsets are in the twin's moving part, which holds the vertices `place` maps (DOAX2's vertex:
        // its index there, or -1). A vertex CoverHold holds (`key`, the geometry's part and number in chest.held) moves by
        // the cloth's motion over it and its factor of its own less that, for each target (its sides' places that times
        // the share): listed or not as unheld, so that the lists are the same. Whether any is.
        bool ListMotion(ChestMotion& chest, const Model& m, const DeclInfo& d, const Matrix& at, const Decl& nd, const std::vector<Vec3>& pts,
            uint32_t local, Listed* into = nullptr, const std::vector<int64_t>* place = nullptr, const std::pair<size_t, size_t>* key = nullptr)
        {
            const auto heldOf = key ? chest.held.find(*key) : chest.held.end();
            const std::map<uint32_t, Held>* held = heldOf != chest.held.end() ? &heldOf->second : nullptr;
            const std::vector<Vec3> base = Positions(d, m.DeclVbs(d)[0]);
            const std::vector<MorphTarget> targets = TargetsOf(m, d);
            constexpr size_t kTargets = 6; // down, up, then kSway's
            static_assert(kMotionSway + 4 == kMotionSides && kMotionDown == 1 && kMotionUp == 2, "the patterns' order");
            const double scales[kTargets] = { chest.down, chest.up, chest.sway, chest.sway, chest.sway, chest.sway };
            if (targets.size() != kTargets)
                Fail("a geometry's breast targets aren't six");
            const uint64_t st = Stride(nd.elements);
            if ((!into && local > 0x7F) || st * d.vertices > 0x1000000)
                NoMotion("geometry " + std::to_string(local) + " of the chest's object, past what the morph's list can name");
            bool listed = false;
            for (uint32_t v = 0; v < d.vertices; ++v)
            {
                if (place && (v >= place->size() || (*place)[v] < 0))
                    continue;
                const Vec3& b = base[v];
                const double f = Window(chest.seams, { b[0] + at[12], b[1] + at[13], b[2] + at[14] });
                if (f == 0.0)
                    continue;
                const Vec3& p = pts[v];
                MotionValue value;
                value[0] = Packed3(p);
                bool moves = false;
                for (size_t i = 0; i < kTargets; ++i)
                {
                    const Vec3 t = F3(targets[i].vb, size_t(v) * targets[i].stride);
                    const double fs = scales[i] * f;
                    Vec3 q;
                    for (size_t k = 0; k < 3; ++k)
                        q[k] = p[k] + fs * (t[k] - b[k]);
                    value[i + 1] = Packed3(q);
                    moves = moves || value[i + 1] != value[0];
                }
                const double r = SideShare(b[0]);
                size_t pattern = kMotionSides;
                for (const double share : { r, 1.0 - r })
                    for (size_t i = 0; i < 2; ++i, ++pattern)
                    {
                        const Vec3 t = F3(targets[i].vb, size_t(v) * targets[i].stride);
                        const double fs = scales[i] * f * share;
                        Vec3 q;
                        for (size_t k = 0; k < 3; ++k)
                            q[k] = p[k] + fs * (t[k] - b[k]);
                        value[pattern] = Packed3(q);
                        moves = moves || value[pattern] != value[0];
                    }
                if (!moves)
                    continue;
                if (const auto h = held ? held->find(v) : std::map<uint32_t, Held>::const_iterator(); held && h != held->end())
                {
                    std::array<Vec3, kTargets> moved;
                    for (size_t i = 0; i < kTargets; ++i)
                    {
                        const Vec3 t = F3(targets[i].vb, size_t(v) * targets[i].stride);
                        const double fs = scales[i] * f;
                        const Vec3& c = h->second.cloth[i];
                        for (size_t k = 0; k < 3; ++k)
                            moved[i][k] = c[k] + h->second.k * (fs * (t[k] - b[k]) - c[k]);
                        Vec3 q;
                        for (size_t k = 0; k < 3; ++k)
                            q[k] = p[k] + moved[i][k];
                        value[i + 1] = Packed3(q);
                    }
                    size_t heldPattern = kMotionSides;
                    for (const double share : { r, 1.0 - r })
                        for (size_t i = 0; i < 2; ++i, ++heldPattern)
                        {
                            Vec3 q;
                            for (size_t k = 0; k < 3; ++k)
                                q[k] = p[k] + share * moved[i][k];
                            value[heldPattern] = Packed3(q);
                        }
                }
                if (into)
                    into->push_back({ uint32_t((place ? uint64_t((*place)[v]) : v) * st), std::move(value) });
                else
                {
                    chest.entries.push_back((chest.entries.empty() ? 0u : 0x80000000u) | local << 24 | uint32_t(v * st));
                    chest.values.push_back(std::move(value));
                }
                listed = true;
            }
            return listed;
        }

        // The report's words for the chest morph's targets and values (tnmodel.py's _scales).
        std::string Scales(const ChestMotion& chest)
        {
            char scale[160];
            snprintf(scale, sizeof scale, "%.3f (down), %.3f (up) and %.3f (1-4: sideways, fore and aft), down and up for each side too", chest.down,
                chest.up, chest.sway);
            return std::string("DOAX2's targets at ") + scale + ", " + Thousands(chest.distinct) + " values";
        }

        // The catalog with the chest morph's slot naming the converted chest: a block of DOA4's form after the catalog, the
        // MPV's slot pointing at it, kMotionPatterns patterns, the entries whose places are the same in every pattern
        // sharing one value (the values in the order the entries first name them, each value's entries together in their
        // order, bit 31 on each one but the first where the value changes), its MPP+4 kMotionMarker and kMotionState's
        // bytes left for the runtime's spring (tnmodel.py's motion_catalog, which says why). Sets chest.distinct.
        Bytes MotionCatalog(const Bytes& cat, ChestMotion& chest)
        {
            const uint64_t n = chest.entries.size();
            if (!n)
                NoMotion("nothing on the chest's object moves");
            std::map<Bytes, size_t> index;
            std::vector<std::pair<const MotionValue*, std::vector<uint32_t>>> groups;
            for (size_t i = 0; i < n; ++i)
            {
                Bytes key;
                for (const Bytes& place : chest.values[i])
                    Append(key, place);
                const auto [it, added] = index.emplace(std::move(key), groups.size());
                if (added)
                    groups.push_back({ &chest.values[i], {} });
                groups[it->second].second.push_back(chest.entries[i] & 0x7FFFFFFF);
            }
            chest.distinct = groups.size();
            const uint64_t lst = kMotionState + kMotionStateSize;
            uint64_t pats[kMotionPatterns];
            pats[0] = A16(lst + 4 * (n + 1));
            for (size_t k = 1; k < kMotionPatterns; ++k)
                pats[k] = A16(pats[k - 1] + 12 * chest.distinct);
            Bytes block(size_t(A16(pats[kMotionPatterns - 1] + 12 * chest.distinct)), 0);
            memcpy(block.data(), "MPP\0", 4);
            const uint32_t head[6] = { kMotionMarker, 0, chest.object, 0, kMotionPatterns, uint32_t(lst) };
            for (size_t k = 0; k < 6; ++k)
                SetU32(block, 4 + 4 * k, head[k]);
            for (size_t k = 0; k < kMotionPatterns; ++k)
                SetU32(block, 28 + 4 * k, uint32_t(pats[k]));
            uint64_t at = lst;
            for (size_t i = 0; i < groups.size(); ++i)
            {
                for (size_t j = 0; j < groups[i].second.size(); ++j, at += 4)
                    SetU32(block, size_t(at), groups[i].second[j] | (i && !j ? 0x80000000u : 0u));
                for (size_t k = 0; k < kMotionPatterns; ++k)
                    std::copy((*groups[i].first)[k].begin(), (*groups[i].first)[k].end(), block.begin() + ptrdiff_t(pats[k] + 12 * i));
            }
            SetU32(block, size_t(at), 0xFFFFFFFF);
            Bytes out = cat;
            const uint64_t place = A16(out.size());
            out.resize(size_t(place), 0);
            Append(out, block);
            SetU32(out, size_t(chest.mpv + 36 + 4 * kMotionSlot), uint32_t(place - chest.mpv));
            return out;
        }

        // --- hands from another costume (tnmodel.py's hand_plan and hands_catalog and the comment before them, which say
        // why; analysis/doax2_swimsuits.md, Milestone 17): a costume that carries its head and has gloves (Tina's tin00)
        // wears another of the girl's costumes' bare hands instead of DOAX2's, posed by that costume's MPV slots 0 and 1.

        // Whatever keeps the donor's hands from being taken: DOAX2's hands, as before.
        struct HandsUnsupported : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        [[noreturn]] void NoHands(const std::string& why)
        {
            throw HandsUnsupported(why);
        }

        uint32_t HU32(const Bytes& b, uint64_t o)
        {
            if (o > b.size() || b.size() - o < 4)
                NoHands("a reference out of the catalog (" + HexOf(o) + ")");
            return GetU32(b, size_t(o));
        }

        constexpr int kHandJoints[2] = { 5, 11 };

        // An MPV slot's block (tnmodel.py's _mpp): the MPV's place, the block's, its object, mode, patterns' places,
        // entries and bytes.
        struct MorphBlock
        {
            uint64_t mpv = 0, at = 0, size = 0;
            uint32_t object = 0, mode = 0;
            std::vector<uint32_t> pats, entries;
        };

        MorphBlock Mpp(const Bytes& cat, uint32_t slot)
        {
            if (cat.size() < 24 || memcmp(cat.data(), "CAT\0", 4) != 0)
                NoHands("not a catalog");
            MorphBlock out;
            out.mpv = HU32(cat, 12);
            if (!out.mpv || out.mpv + 40 + 4 * uint64_t(slot) > cat.size() || memcmp(cat.data() + out.mpv, "MPV\0", 4) != 0 ||
                HU32(cat, out.mpv + 32) <= slot)
                NoHands("no MPV slot " + std::to_string(slot));
            const uint32_t p = HU32(cat, out.mpv + 36 + 4 * uint64_t(slot));
            out.at = out.mpv + p;
            if (!p || out.at + 28 > cat.size() || memcmp(cat.data() + out.at, "MPP\0", 4) != 0)
                NoHands("MPV slot " + std::to_string(slot) + " has no block");
            out.object = HU32(cat, out.at + 12);
            out.mode = HU32(cat, out.at + 16);
            const uint32_t npat = HU32(cat, out.at + 20), lst = HU32(cat, out.at + 24);
            if (out.mode > 2 || npat < 1 || npat > 64 || out.at + 28 + 4 * uint64_t(npat) > cat.size())
                NoHands("MPV slot " + std::to_string(slot) + "'s block: mode " + std::to_string(out.mode) + ", " + std::to_string(npat) +
                    " patterns");
            for (uint32_t k = 0; k < npat; ++k)
                out.pats.push_back(HU32(cat, out.at + 28 + 4 * uint64_t(k)));
            for (uint64_t k = out.at + lst;; k += 4)
            {
                if (k + 4 > cat.size() || out.entries.size() > 0x100000)
                    NoHands("MPV slot " + std::to_string(slot) + "'s list doesn't end");
                const uint32_t e = GetU32(cat, size_t(k));
                if (e == 0xFFFFFFFF)
                    break;
                out.entries.push_back(e);
            }
            uint64_t values = 0;
            for (size_t i = 0; i < out.entries.size(); ++i)
                if (i == 0 || (out.entries[i] & 0x80000000))
                    ++values;
            const uint64_t most = *std::max_element(out.pats.begin(), out.pats.end());
            out.size = A16(std::max<uint64_t>(most + (out.mode == 2 ? 24 : 12) * values, lst + 4 * (uint64_t(out.entries.size()) + 1)));
            if (out.at + out.size > cat.size() + 15)
                NoHands("MPV slot " + std::to_string(slot) + "'s block runs past its catalog");
            return out;
        }

        // A catalog section's place (its first of that kind), or 0 (tnmodel.py's _section).
        uint64_t SectionOf(const Bytes& cat, uint32_t kind)
        {
            for (uint64_t k = HU32(cat, 4); k + 8 <= cat.size(); k += 8)
            {
                if (cat[size_t(k)] == 0)
                    return 0;
                if (cat[size_t(k) + 2] == kind)
                    return GetU32(cat, size_t(k) + 4);
            }
            return 0;
        }

        // The hand poses' map: the catalog's section 5's first block (tnmodel.py's _pose_map).
        Bytes PoseMap(const Bytes& cat)
        {
            const uint64_t at = SectionOf(cat, 5);
            if (!at || at + 12 > cat.size())
                NoHands("no section 5");
            const uint32_t n = HU32(cat, at + 4);
            if (n < 1 || n > 16 || at + 8 + 4 * uint64_t(n) > cat.size())
                NoHands("section 5's blocks");
            const uint64_t first = HU32(cat, at + 8), end = n > 1 ? HU32(cat, at + 12) : at;
            if (!(0 < first && first < end && end <= cat.size()))
                NoHands("section 5's first block");
            return Bytes(cat.begin() + ptrdiff_t(first), cat.begin() + ptrdiff_t(end));
        }

        // Hands from another costume (tnmodel.py's Hands): for each hand joint, the frame's object and the donor's
        // geometries and meshes (records, info records, the geometry each names in the frame's object), the textures they
        // draw, and the donor's MPV blocks for slots 0 and 1, remapped.
        struct Hands
        {
            struct Mesh
            {
                Bytes rec, info;
                uint32_t decl = 0;
            };
            struct Object
            {
                uint32_t frameObject = 0;
                std::vector<Decl> decls;
                std::vector<Mesh> meshes;
            };
            std::unique_ptr<Model> model;
            std::vector<Object> objects;
            std::vector<uint32_t> textures;
            std::map<uint32_t, Bytes> blocks;
        };

        // The donor's (a costume of the same girl with bare hands) hands for the frame (tnmodel.py's hand_plan).
        std::unique_ptr<Hands> HandPlan(const Model& base, const Frame& frame, const Bytes& cat, const Bytes& donorBytes, const Bytes& donorCat)
        {
            auto plan = std::make_unique<Hands>();
            plan->model = std::make_unique<Model>(donorBytes);
            const Model& donor = *plan->model;
            const Frame dframe(donor, donorCat);
            if (PoseMap(cat) != PoseMap(donorCat))
                NoHands("the donor's poses' map isn't the frame's");
            std::map<uint32_t, std::pair<uint32_t, std::map<uint32_t, uint32_t>>> where;
            for (const int j : kHandJoints)
            {
                if (!frame.rigid.count(j) || !dframe.rigid.count(j))
                    NoHands("no rigid object on joint " + std::to_string(j));
                const uint32_t fo = frame.rigid.at(j), dk = dframe.rigid.at(j);
                if (fo >= base.objects.size() || dk >= donor.objects.size())
                    NoHands("a hand object the model doesn't have");
                const Obj dobj(donor, dk);
                const ObjectInfo& info = donor.objects[dk];
                std::vector<size_t> recs;
                for (size_t i = 0; i < info.meshes.size(); ++i)
                    if (MeshWord(info.meshes[i], 12) == kMaterialHand && MeshWord(info.meshes[i], 5))
                        recs.push_back(i);
                if (recs.empty())
                    NoHands("the donor's hand on joint " + std::to_string(j) + " has no skin");
                std::set<uint32_t> geos;
                for (const size_t i : recs)
                    geos.insert(MeshWord(info.meshes[i], 2));
                if (*geos.rbegin() >= dobj.decls.size())
                    NoHands("the donor's hand skin isn't CPU-written");
                for (const uint32_t li : geos)
                    if (!dobj.decls[li].words[8])
                        NoHands("the donor's hand skin isn't CPU-written");
                const uint32_t first = uint32_t(base.objects[fo].decls.size());
                std::map<uint32_t, uint32_t> remap;
                uint32_t k = 0;
                for (const uint32_t li : geos)
                    remap[li] = first + k++;
                Hands::Object o;
                o.frameObject = fo;
                for (const uint32_t li : geos)
                    o.decls.push_back(dobj.decls[li]);
                for (const size_t i : recs)
                {
                    if (i >= info.info.size())
                        NoHands("a donor's mesh without its info record");
                    o.meshes.push_back({ info.meshes[i], info.info[i], remap.at(MeshWord(info.meshes[i], 2)) });
                }
                plan->objects.push_back(std::move(o));
                for (const size_t i : recs)
                    for (const auto& [s, t] : MeshTextures(info.meshes[i]))
                        if (t != 0xFFFFFFFF && std::find(plan->textures.begin(), plan->textures.end(), t) == plan->textures.end())
                            plan->textures.push_back(t);
                where[dk] = { fo, remap };
            }
            for (const uint32_t slot : { 0u, 1u })
            {
                const MorphBlock f = Mpp(cat, slot), d = Mpp(donorCat, slot);
                const auto it = where.find(d.object);
                if (it == where.end() || it->second.first != f.object || d.pats.size() != f.pats.size() || d.mode != f.mode)
                    NoHands("MPV slot " + std::to_string(slot) + ": the donor's block isn't for the frame's hand");
                Bytes block(donorCat.begin() + ptrdiff_t(d.at), donorCat.begin() + ptrdiff_t(std::min<uint64_t>(donorCat.size(), d.at + d.size)));
                block.resize(size_t(d.size), 0);
                SetU32(block, 12, it->second.first);
                const uint32_t lst = GetU32(block, 24);
                for (size_t i = 0; i < d.entries.size(); ++i)
                {
                    const uint32_t e = d.entries[i], g = (e >> 24) & 0x7F;
                    const auto r = it->second.second.find(g);
                    if (r == it->second.second.end() || r->second > 0x7F)
                        NoHands("MPV slot " + std::to_string(slot) + " names a geometry the donor's hand skin doesn't have");
                    SetU32(block, size_t(lst + 4 * i), (e & 0x80FFFFFF) | r->second << 24);
                }
                plan->blocks[slot] = std::move(block);
            }
            std::sort(plan->textures.begin(), plan->textures.end());
            return plan;
        }

        // The catalog with its MPV slots 0 and 1 naming the donor's hands, the blocks after the catalog (tnmodel.py's
        // hands_catalog).
        Bytes HandsCatalog(const Bytes& cat, const Hands& plan)
        {
            Bytes out = cat;
            const uint32_t mpv = GetU32(out, 12);
            for (const uint32_t slot : { 0u, 1u })
            {
                const uint64_t at = A16(out.size());
                out.resize(size_t(at), 0);
                Append(out, plan.blocks.at(slot));
                SetU32(out, size_t(mpv + 36 + 4 * slot), uint32_t(at - mpv));
            }
            return out;
        }

        // --- The neck's seam with DOA4's head (tnmodel.py's neck_fit and the comment before it, which say why;
        // analysis/doax2_swimsuits.md, Milestone 16): the top of DOAX2's neck moved onto the rim DOA4's heads meet (the
        // skeletons put the head joint and the necks' tops at other heights above the shoulders), and the rest of the
        // neck after it.

        // tnmodel.py's NECK_GAP, NECK_TOP, NECK_REACH, NECK_BLEND and NECK_CELLS.
        constexpr double kNeckGap = 100.0, kNeckTop = 0.999, kNeckReach = 0.03, kNeckBlend = 0.8, kNeckCells = 25.0;

        using Triangle3 = std::array<size_t, 3>;

        // A strip's triangles (primitive restarts between strips, degenerate ones skipped) (tnmodel.py's
        // strip_triangles).
        std::vector<Triangle3> StripTriangles(const uint16_t* indices, size_t count)
        {
            std::vector<Triangle3> out;
            std::vector<uint16_t> strip;
            for (size_t k = 0; k <= count; ++k)
            {
                if (k < count && indices[k] != 0xFFFF)
                {
                    strip.push_back(indices[k]);
                    continue;
                }
                for (size_t i = 0; i + 2 < strip.size(); ++i)
                {
                    const uint16_t a = strip[i], b = strip[i + 1], c = strip[i + 2];
                    if (a != b && b != c && a != c)
                        out.push_back({ a, b, c });
                }
                strip.clear();
            }
            return out;
        }

        // Each point's place: the lowest-numbered point within 1 / kSeamCells m of it, or of a point that is
        // (tnmodel.py's weld).
        std::vector<size_t> Weld(const std::vector<Vec3>& points)
        {
            std::map<Cell, std::vector<size_t>> cells;
            std::vector<size_t> place;
            for (size_t i = 0; i < points.size(); ++i)
            {
                const Cell c = CellOf(points[i], kSeamCells);
                size_t k = i;
                ForNear(cells, c, [&](size_t j) {
                    if (place[j] < k && Dist3(points[j].data(), points[i].data()) < 1.0 / kSeamCells)
                        k = place[j];
                });
                place.push_back(k);
                cells[c].push_back(i);
            }
            return place;
        }

        // The open edges of `triangles`, joined at their places (Weld), each used by one triangle (a triangle drawn twice
        // counted once), chained into loops of places from the lowest edge on: those whose every place is on two open
        // edges (tnmodel.py's open_loops).
        std::vector<std::vector<size_t>> OpenLoops(const std::vector<size_t>& place, const std::vector<Triangle3>& triangles)
        {
            std::set<Triangle3> seen;
            std::map<std::pair<size_t, size_t>, int> count;
            for (const Triangle3& t : triangles)
            {
                Triangle3 s{ place.at(t[0]), place.at(t[1]), place.at(t[2]) };
                std::sort(s.begin(), s.end());
                if (s[0] == s[1] || s[1] == s[2] || !seen.insert(s).second)
                    continue;
                ++count[{ s[0], s[1] }];
                ++count[{ s[1], s[2] }];
                ++count[{ s[0], s[2] }];
            }
            std::vector<std::pair<size_t, size_t>> edges;
            for (const auto& [e, n] : count)
                if (n == 1)
                    edges.push_back(e);
            std::map<size_t, std::vector<size_t>> ends;
            for (const auto& [u, v] : edges)
            {
                ends[u].push_back(v);
                ends[v].push_back(u);
            }
            std::vector<std::vector<size_t>> loops;
            std::set<std::pair<size_t, size_t>> used;
            for (const auto& [u, v] : edges)
            {
                if (used.count({ u, v }))
                    continue;
                std::vector<size_t> loop{ u };
                size_t prev = u, cur = v;
                bool simple = ends[u].size() == 2;
                used.insert({ u, v });
                while (cur != u)
                {
                    const std::vector<size_t>& e = ends[cur];
                    if (e.size() != 2)
                    {
                        simple = false;
                        break;
                    }
                    loop.push_back(cur);
                    const size_t next = e[0] != prev ? e[0] : e[1];
                    used.insert({ std::min(cur, next), std::max(cur, next) });
                    prev = cur;
                    cur = next;
                }
                if (simple)
                    loops.push_back(std::move(loop));
            }
            return loops;
        }

        // A loop's area vector (Newell's; tnmodel.py's _newell).
        Vec3 Newell(const std::vector<Vec3>& points)
        {
            Vec3 n{ 0.0, 0.0, 0.0 };
            for (size_t i = 0; i < points.size(); ++i)
            {
                const Vec3& a = points[i];
                const Vec3& b = points[(i + 1) % points.size()];
                n[0] += (a[1] - b[1]) * (a[2] + b[2]);
                n[1] += (a[2] - b[2]) * (a[0] + b[0]);
                n[2] += (a[0] - b[0]) * (a[1] + b[1]);
            }
            return n;
        }

        // The squared distance from p to the segment ab (tnmodel.py's _segment2).
        double Segment2(const Vec3& p, const Vec3& a, const Vec3& b)
        {
            const double ab[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const double ap[3] = { p[0] - a[0], p[1] - a[1], p[2] - a[2] };
            const double den = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
            double t = den > 0.0 ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / den : 0.0;
            t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
            const double d[3] = { ap[0] - ab[0] * t, ap[1] - ab[1] * t, ap[2] - ab[2] * t };
            return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        }

        double Dot3(const double* a, const double* b)
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }

        // The point of the triangle abc nearest p (Ericson's regions): its corners' weights there (w) and its squared
        // distance from p (tnmodel.py's _nearest_on). The triangle mustn't be degenerate.
        double NearestOn(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c, Vec3& w)
        {
            const double ab[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const double ac[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
            const double ap[3] = { p[0] - a[0], p[1] - a[1], p[2] - a[2] };
            const double d1 = Dot3(ab, ap), d2 = Dot3(ac, ap);
            if (d1 <= 0.0 && d2 <= 0.0)
                w = { 1.0, 0.0, 0.0 };
            else
            {
                const double bp[3] = { p[0] - b[0], p[1] - b[1], p[2] - b[2] };
                const double d3 = Dot3(ab, bp), d4 = Dot3(ac, bp);
                const double vc = d1 * d4 - d3 * d2;
                if (d3 >= 0.0 && d4 <= d3)
                    w = { 0.0, 1.0, 0.0 };
                else if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
                {
                    const double t = d1 / (d1 - d3);
                    w = { 1.0 - t, t, 0.0 };
                }
                else
                {
                    const double cp[3] = { p[0] - c[0], p[1] - c[1], p[2] - c[2] };
                    const double d5 = Dot3(ab, cp), d6 = Dot3(ac, cp);
                    const double vb = d5 * d2 - d1 * d6;
                    const double va = d3 * d6 - d5 * d4;
                    if (d6 >= 0.0 && d5 <= d6)
                        w = { 0.0, 0.0, 1.0 };
                    else if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
                    {
                        const double t = d2 / (d2 - d6);
                        w = { 1.0 - t, 0.0, t };
                    }
                    else if (va <= 0.0 && d4 - d3 >= 0.0 && d5 - d6 >= 0.0)
                    {
                        const double t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
                        w = { 0.0, 1.0 - t, t };
                    }
                    else
                    {
                        const double den = 1.0 / (va + vb + vc);
                        const double v = vb * den, t = vc * den;
                        w = { 1.0 - v - t, v, t };
                    }
                }
            }
            double d[3];
            for (size_t k = 0; k < 3; ++k)
                d[k] = p[k] - (w[0] * a[k] + w[1] * b[k] + w[2] * c[k]);
            return Dot3(d, d);
        }

        // Each of a loop's points (`small`) to a distinct one of a loop at least as long (`large`), both going the same
        // way, in their order, the assignment with the least squared distances (each loop about its own centre) and
        // kNeckGap times the squared distances of large's points left out from the chords around them: large's index for
        // each of small's points (tnmodel.py's neck_match).
        std::vector<size_t> NeckMatch(const std::vector<Vec3>& small, const std::vector<Vec3>& large)
        {
            const size_t p = small.size(), q = large.size();
            if (p == 0 || q < p)
                Fail("a neck's loops the wrong way round");
            Vec3 cs{ 0.0, 0.0, 0.0 }, cl{ 0.0, 0.0, 0.0 };
            for (size_t k = 0; k < 3; ++k)
            {
                for (const Vec3& x : small)
                    cs[k] += x[k];
                for (const Vec3& x : large)
                    cl[k] += x[k];
                cs[k] /= double(p);
                cl[k] /= double(q);
            }
            std::vector<std::vector<double>> pair(p, std::vector<double>(q));
            for (size_t i = 0; i < p; ++i)
                for (size_t j = 0; j < q; ++j)
                {
                    double d[3];
                    for (size_t k = 0; k < 3; ++k)
                        d[k] = (small[i][k] - cs[k]) - (large[j][k] - cl[k]);
                    pair[i][j] = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
                }
            bool found = false;
            double best = 0.0;
            std::vector<size_t> out;
            for (size_t s = 0; s < q; ++s)
            {
                std::vector<size_t> at(q + 1);
                for (size_t k = 0; k <= q; ++k)
                    at[k] = (s + k) % q; // step k of the walk from s; step q is s again
                std::vector<std::vector<double>> gap(q + 1, std::vector<double>(q + 1, 0.0));
                for (size_t a = 0; a < q; ++a)
                    for (size_t b = a + 2; b <= q; ++b)
                    {
                        double g = 0.0;
                        for (size_t m = a + 1; m < b; ++m)
                            g += Segment2(large[at[m]], large[at[a]], large[at[b]]);
                        gap[a][b] = kNeckGap * g;
                    }
                std::vector<std::vector<double>> cost(p, std::vector<double>(q, 0.0));
                std::vector<std::vector<char>> known(p, std::vector<char>(q, 0));
                std::vector<std::vector<size_t>> back(p, std::vector<size_t>(q, 0));
                cost[0][0] = pair[0][at[0]];
                known[0][0] = 1;
                for (size_t i = 1; i < p; ++i)
                    for (size_t k = i; k < q - p + i + 1; ++k)
                        for (size_t k0 = i - 1; k0 < k; ++k0)
                        {
                            if (!known[i - 1][k0])
                                continue;
                            const double c = cost[i - 1][k0] + gap[k0][k] + pair[i][at[k]];
                            if (!known[i][k] || c < cost[i][k])
                            {
                                cost[i][k] = c;
                                back[i][k] = k0;
                                known[i][k] = 1;
                            }
                        }
                for (size_t k = p - 1; k < q; ++k)
                {
                    if (!known[p - 1][k])
                        continue;
                    const double c = cost[p - 1][k] + gap[k][q];
                    if (!found || c < best)
                    {
                        found = true;
                        best = c;
                        std::vector<size_t> steps{ k };
                        for (size_t i = p - 1; i > 0; --i)
                            steps.push_back(back[i][steps.back()]);
                        out.clear();
                        for (auto it = steps.rbegin(); it != steps.rend(); ++it)
                            out.push_back(at[*it]);
                    }
                }
            }
            return out;
        }

        // The one loop (of six places or more) whose places are all on the head's joint (`weight`: a place's least first
        // weight), or none (tnmodel.py's _loop_on_head).
        const std::vector<size_t>* LoopOnHead(const std::vector<std::vector<size_t>>& loops, const std::map<size_t, double>& weight)
        {
            const std::vector<size_t>* found = nullptr;
            size_t n = 0;
            for (const std::vector<size_t>& loop : loops)
            {
                if (loop.size() < 6)
                    continue;
                bool all = true;
                for (const size_t x : loop)
                {
                    const auto it = weight.find(x);
                    all = all && it != weight.end() && it->second >= kNeckTop;
                }
                if (all)
                {
                    found = &loop;
                    ++n;
                }
            }
            return n == 1 ? found : nullptr;
        }

        // Each part's and geometry's shift for each of its vertices (NeckFit).
        using Shifts = std::map<std::pair<size_t, size_t>, std::vector<Vec3>>;

        // A triangle's normal, its length twice the triangle's area (tnmodel.py's _normal).
        Vec3 Normal(const Vec3& a, const Vec3& b, const Vec3& c)
        {
            const Vec3 u{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const Vec3 v{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
            return { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
        }

        double Dot3(const Vec3& a, const Vec3& b)
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }

        // A geometry's triangles as its meshes `recs` draw them, meshes past its indices and triangles past its
        // vertices left out (tnmodel.py's _decl_triangles).
        std::vector<Triangle3> DeclTriangles(const Model& m, const DeclInfo& d, const std::vector<const Bytes*>& recs)
        {
            const Bytes ib = m.Ib(d.words[2]);
            std::vector<uint16_t> idx;
            for (size_t k = 0; k + 1 < ib.size(); k += 2)
                idx.push_back(uint16_t(ib[k] << 8 | ib[k + 1]));
            std::vector<Triangle3> out;
            for (const Bytes* rec : recs)
            {
                const uint32_t start = MeshWord(*rec, 4), cnt = MeshWord(*rec, 5);
                if (size_t(start) + cnt > idx.size())
                    continue;
                const std::vector<uint16_t> strip = Stitch(idx.data() + start, cnt);
                for (const Triangle3& t : StripTriangles(strip.data(), strip.size()))
                    if (std::max({ t[0], t[1], t[2] }) < d.vertices)
                        out.push_back(t);
            }
            return out;
        }

        // The neck's fit's last step (tnmodel.py's _unfold, which says why): where it folds a triangle of the
        // swimsuit's (facing as in DOAX2's bind pose before the fit and not after), the places of its corners whose
        // weights ConvertDecl divided by their sum, and every such place joined to them through such places, each take
        // the mean of their other neighbours' retargeting displacements in place of their own, through their shifts
        // (`out`); a place another geometry has too keeps its own. `before`: the neck object's parts' places as
        // converted before the fit. Returns the places moved: with no fold, none, and `out` as it was.
        size_t Unfold(const std::vector<Part>& parts, Shifts& out, const std::map<std::pair<size_t, size_t>, std::vector<Vec3>>& before)
        {
            struct Fold
            {
                size_t pi, li;
                Triangle3 tri;
            };
            std::vector<Fold> folds;
            for (const auto& [key, sh] : out)
            {
                const Part& p = parts[key.first];
                if (strcmp(p.label, "body") == 0 || p.offs.size() < 2)
                    continue;
                const DeclInfo& d = p.obj->decls[key.second];
                std::vector<Vec3> bind;
                for (const Vec3& q : Positions(d, p.m->DeclVbs(d)[0]))
                    bind.push_back({ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] });
                std::vector<Vec3> pre;
                if (const auto it = before.find(key); it != before.end())
                    pre = it->second;
                else
                    ConvertDecl(*p.m, d, p.at, p.origin, p.offs, p.slots, p.count, pre);
                const auto still = [&](size_t x) { return sh[x][0] == 0.0 && sh[x][1] == 0.0 && sh[x][2] == 0.0; };
                for (const Triangle3& t : DeclTriangles(*p.m, d, p.byDecl.at(uint32_t(key.second))))
                {
                    if (still(t[0]) && still(t[1]) && still(t[2]))
                        continue;
                    const Vec3 nb = Normal(bind[t[0]], bind[t[1]], bind[t[2]]);
                    const Vec3 n0 = Normal(pre[t[0]], pre[t[1]], pre[t[2]]);
                    Vec3 q[3];
                    for (size_t k = 0; k < 3; ++k)
                        q[k] = { pre[t[k]][0] + sh[t[k]][0], pre[t[k]][1] + sh[t[k]][1], pre[t[k]][2] + sh[t[k]][2] };
                    const Vec3 n1 = Normal(q[0], q[1], q[2]);
                    if (Dot3(n0, n0) < 1e-24 || Dot3(nb, nb) < 1e-24)
                        continue;
                    if (Dot3(n0, n1) <= 0.0 && Dot3(nb, n0) > 0.0 && Dot3(nb, n1) <= 0.0)
                        folds.push_back({ key.first, key.second, t });
                }
            }
            if (folds.empty())
                return 0;
            // Every geometry's places in DOAX2's bind pose, for the seams.
            struct Spot
            {
                Vec3 w;
                size_t pi, li;
            };
            std::map<Cell, std::vector<Spot>> cells;
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    for (const Vec3& q : Positions(d, p.m->DeclVbs(d)[0]))
                    {
                        const Vec3 w{ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] };
                        cells[CellOf(w, kSeamCells)].push_back({ w, pi, li });
                    }
                }
            }
            // The geometry's places (Weld), whose weights were divided, each vertex's displacement (ConvertDecl's), and
            // each place's neighbours.
            struct Geo
            {
                std::vector<Vec3> bind;
                std::vector<size_t> place;
                std::vector<char> divided;
                std::vector<Vec3> disp;
                std::map<size_t, std::set<size_t>> around;
            };
            std::map<std::pair<size_t, size_t>, Geo> geo;
            std::set<std::tuple<size_t, size_t, size_t>> done;
            size_t moved = 0;
            for (const Fold& f : folds)
            {
                const Part& p = parts[f.pi];
                const std::pair<size_t, size_t> key{ f.pi, f.li };
                if (!geo.count(key))
                {
                    Geo g;
                    const DeclInfo& d = p.obj->decls[f.li];
                    for (const Vec3& q : Positions(d, p.m->DeclVbs(d)[0]))
                        g.bind.push_back({ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] });
                    g.place = Weld(g.bind);
                    const Bytes srcBytes = p.m->DeclVbs(d)[0];
                    const In src{ srcBytes };
                    const uint32_t st = Stride(d.elements, 0);
                    const Element* blend = nullptr;
                    for (const Element& e : d.elements)
                        if (!blend && e.stream == 0 && e.usage == kBlendWeight && e.index == 0)
                            blend = &e;
                    if (!blend)
                        Fail("a skinned geometry without blend weights");
                    for (uint32_t v = 0; v < d.vertices; ++v)
                    {
                        std::vector<double> w = Decode(blend->type, src, size_t(v) * st + blend->offset);
                        if (w.size() < p.offs.size())
                            Fail(std::to_string(w.size()) + " blend weights for a palette of " + std::to_string(p.offs.size()));
                        double total = 0.0;
                        for (const double x : w)
                            total += x;
                        const bool cut = total > 1e-6 && std::fabs(total - 1.0) > kWeightSum;
                        if (cut)
                            for (double& x : w)
                                x = x / total;
                        g.divided.push_back(cut);
                        Vec3 dv{ 0.0, 0.0, 0.0 };
                        for (size_t j = 0; j < p.offs.size(); ++j)
                            for (size_t k = 0; k < 3; ++k)
                                dv[k] += w[j] * p.offs[j][k];
                        g.disp.push_back(dv);
                    }
                    for (const Triangle3& t : DeclTriangles(*p.m, d, p.byDecl.at(uint32_t(f.li))))
                        for (const auto& [u, v] : { std::pair{ t[0], t[1] }, std::pair{ t[1], t[2] }, std::pair{ t[2], t[0] } })
                            if (g.place[u] != g.place[v])
                            {
                                g.around[g.place[u]].insert(g.place[v]);
                                g.around[g.place[v]].insert(g.place[u]);
                            }
                    geo[key] = std::move(g);
                }
                const Geo& g = geo.at(key);
                std::vector<Vec3>& sh = out.at(key);
                // the divided corners and every divided place joined to them by divided places (the patch of such
                // weights)
                std::vector<size_t> stack;
                for (const size_t x : f.tri)
                    if (g.divided[g.place[x]])
                        stack.push_back(g.place[x]);
                while (!stack.empty())
                {
                    const size_t pl = stack.back();
                    stack.pop_back();
                    if (!done.insert({ f.pi, f.li, pl }).second)
                        continue;
                    const auto ar = g.around.find(pl);
                    if (ar != g.around.end())
                        for (const size_t q : ar->second)
                            if (g.divided[q] && !done.count({ f.pi, f.li, q }))
                                stack.push_back(q);
                    bool shared = false;
                    ForNear(cells, CellOf(g.bind[pl], kSeamCells), [&](const Spot& s) {
                        if ((s.pi != f.pi || s.li != f.li) && Dist3(s.w.data(), g.bind[pl].data()) < 1.0 / kSeamCells)
                            shared = true;
                    });
                    if (shared)
                        continue;
                    std::vector<size_t> ring;
                    if (ar != g.around.end())
                        for (const size_t q : ar->second)
                            if (!g.divided[q])
                                ring.push_back(q);
                    if (ring.empty())
                        continue;
                    Vec3 mean{ 0.0, 0.0, 0.0 };
                    for (const size_t q : ring)
                        for (size_t k = 0; k < 3; ++k)
                            mean[k] += g.disp[q][k];
                    for (size_t k = 0; k < 3; ++k)
                        mean[k] = mean[k] / double(ring.size());
                    for (size_t u = 0; u < g.place.size(); ++u)
                        if (g.place[u] == pl)
                            for (size_t k = 0; k < 3; ++k)
                                sh[u][k] = sh[u][k] + (mean[k] - g.disp[u][k]);
                    ++moved;
                }
            }
            return moved;
        }

        // The neck's fit (tnmodel.py's neck_fit, which says how): a shift for each vertex of each geometry of the parts
        // going into the frame's neck object, and the report line; none, and why, where there's no fit to make.
        Shifts NeckFit(const Frame& frame, const Model& base, const std::vector<Part>& parts, std::string& line)
        {
            Shifts out;
            const auto neckAt = frame.skinned.find(kJointHead);
            if (neckAt == frame.skinned.end())
            {
                line = "the frame draws no neck";
                return out;
            }
            const uint32_t neck = neckAt->second;
            // The rim.
            const ObjectInfo& o = base.objects.at(neck);
            std::vector<Vec3> rim;
            std::vector<double> rimWeight;
            std::vector<Triangle3> rimTris;
            std::map<uint32_t, size_t> first;
            for (const Bytes& rec : o.meshes)
            {
                const uint32_t start = MeshWord(rec, 4), cnt = MeshWord(rec, 5);
                if (cnt == 0)
                    continue;
                const uint32_t li = MeshWord(rec, 2);
                if (li >= o.decls.size())
                    Fail("a mesh names a geometry its object doesn't have");
                const DeclInfo& d = o.decls[li];
                if (!first.count(li))
                {
                    first[li] = rim.size();
                    const Bytes vb = base.DeclVbs(d)[0];
                    const std::vector<Vec3> ps = Positions(d, vb);
                    rim.insert(rim.end(), ps.begin(), ps.end());
                    const uint32_t st = Stride(d.elements, 0);
                    const Element* bw = nullptr;
                    for (const Element& e : d.elements)
                        if (!bw && e.stream == 0 && e.usage == kBlendWeight && e.index == 0)
                            bw = &e;
                    const In in{ vb };
                    for (uint32_t v = 0; v < d.vertices; ++v)
                        rimWeight.push_back(bw ? Decode(bw->type, in, size_t(v) * st + bw->offset).at(0) : 1.0);
                }
                const Bytes ib = base.Ib(d.words[2]);
                std::vector<uint16_t> idx;
                for (size_t k = 0; k + 1 < ib.size(); k += 2)
                    idx.push_back(uint16_t(ib[k] << 8 | ib[k + 1]));
                if (size_t(start) + cnt > idx.size())
                    Fail("a mesh's indices outside its geometry's");
                const size_t f = first[li];
                for (const Triangle3& t : StripTriangles(idx.data() + start, cnt))
                    rimTris.push_back({ t[0] + f, t[1] + f, t[2] + f });
            }
            const std::vector<size_t> rimPlace = Weld(rim);
            std::map<size_t, double> least;
            for (size_t i = 0; i < rimPlace.size(); ++i)
            {
                const auto it = least.find(rimPlace[i]);
                least[rimPlace[i]] = std::min(it == least.end() ? 1.0 : it->second, rimWeight[i]);
            }
            const std::vector<std::vector<size_t>> rimLoops = OpenLoops(rimPlace, rimTris);
            const std::vector<size_t>* rimFound = LoopOnHead(rimLoops, least);
            if (!rimFound)
            {
                line = "the frame's neck has no rim on the head's joint";
                return out;
            }
            std::vector<size_t> rimLoop = *rimFound;
            // The parts going into the neck object: each vertex's part, geometry and number, its place in DOAX2's bind
            // pose, where it's converted to, and its first weight; the body's triangles.
            struct Vert
            {
                size_t pi, li, v;
                Vec3 bind, conv;
                double w0;
            };
            std::vector<Vert> verts;
            std::vector<Triangle3> tris;
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (p.target != neck)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    std::vector<Vec3> pts;
                    const Decl nd = ConvertDecl(*p.m, d, p.at, p.origin, p.offs, p.slots, p.count, pts);
                    const uint32_t st = Stride(nd.elements);
                    const Element* bw = nullptr;
                    for (const Element& e : nd.elements)
                        if (!bw && e.usage == kBlendWeight)
                            bw = &e;
                    const std::vector<Vec3> src = Positions(d, p.m->DeclVbs(d)[0]);
                    const size_t b0 = verts.size();
                    const In in{ nd.vbs[0] };
                    for (uint32_t v = 0; v < d.vertices; ++v)
                        verts.push_back({ pi, li, v, { src[v][0] + p.at[12], src[v][1] + p.at[13], src[v][2] + p.at[14] }, pts[v],
                            bw ? in.F32(size_t(v) * st + bw->offset) : 1.0 });
                    if (strcmp(p.label, "body") == 0)
                        for (const Bytes* rec : p.byDecl.at(uint32_t(li)))
                        {
                            const uint32_t start = MeshWord(*rec, 4), cnt = MeshWord(*rec, 5);
                            if (size_t(start) + cnt > nd.sourceIndices.size())
                                Fail("a mesh's indices outside its geometry's");
                            const std::vector<uint16_t> strip = Stitch(nd.sourceIndices.data() + start, cnt);
                            for (const Triangle3& t : StripTriangles(strip.data(), strip.size()))
                                tris.push_back({ t[0] + b0, t[1] + b0, t[2] + b0 });
                        }
                }
            }
            std::vector<Vec3> binds;
            for (const Vert& x : verts)
                binds.push_back(x.bind);
            const std::vector<size_t> place = Weld(binds);
            least.clear();
            for (size_t i = 0; i < place.size(); ++i)
            {
                const auto it = least.find(place[i]);
                least[place[i]] = std::min(it == least.end() ? 1.0 : it->second, verts[i].w0);
            }
            const std::vector<std::vector<size_t>> topLoops = OpenLoops(place, tris);
            const std::vector<size_t>* topFound = LoopOnHead(topLoops, least);
            if (!topFound)
            {
                line = "DOAX2's neck has no top on the head's joint";
                return out;
            }
            std::vector<size_t> top = *topFound;
            // Where the parts meet another object's of their own model (the body's or the swimsuit's), in DOAX2's bind
            // pose.
            const auto isBody = [&](size_t pi) { return strcmp(parts[pi].label, "body") == 0; };
            std::map<Cell, std::vector<Vec3>> cells[2];
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (p.target == neck || p.role == kRoleChain)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    for (const Vec3& q : Positions(d, p.m->DeclVbs(d)[0]))
                    {
                        const Vec3 w{ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] };
                        cells[isBody(pi) ? 0 : 1][CellOf(w, kSeamCells)].push_back(w);
                    }
                }
            }
            std::vector<size_t> meets;
            for (size_t i = 0; i < verts.size(); ++i)
            {
                bool meet = false;
                ForNear(cells[isBody(verts[i].pi) ? 0 : 1], CellOf(verts[i].bind, kSeamCells), [&](const Vec3& q) {
                    meet = meet || Dist3(verts[i].bind.data(), q.data()) < 1.0 / kSeamCells;
                });
                if (meet)
                    meets.push_back(i);
            }
            const std::set<size_t> onTop(top.begin(), top.end());
            for (const size_t i : meets)
                if (onTop.count(place[i]))
                {
                    line = "the top of DOAX2's neck meets another object's part";
                    return out;
                }
            // The loops, the same way about the rim's normal pointed up; the top's moves.
            std::vector<Vec3> r4, r2;
            for (const size_t x : rimLoop)
                r4.push_back(rim[x]);
            for (const size_t x : top)
                r2.push_back(verts[x].conv);
            Vec3 up = Newell(r4);
            if (up[1] < 0.0)
                up = { -up[0], -up[1], -up[2] };
            for (const auto& [loop, pts] : { std::pair<std::vector<size_t>*, std::vector<Vec3>*>{ &rimLoop, &r4 }, { &top, &r2 } })
            {
                const Vec3 a = Newell(*pts);
                if (a[0] * up[0] + a[1] * up[1] + a[2] * up[2] < 0.0)
                {
                    std::reverse(loop->begin(), loop->end());
                    std::reverse(pts->begin(), pts->end());
                }
            }
            std::vector<Vec3> target(top.size());
            if (top.size() <= rimLoop.size())
            {
                const std::vector<size_t> to = NeckMatch(r2, r4);
                for (size_t i = 0; i < to.size(); ++i)
                    target[i] = r4[to[i]];
            }
            else
            {
                const std::vector<size_t> to = NeckMatch(r4, r2);
                const size_t n2 = r2.size(), n4 = r4.size();
                for (size_t r = 0; r < n4; ++r)
                {
                    const size_t a = to[r], b = to[(r + 1) % n4];
                    target[a] = r4[r];
                    const size_t steps = (b + n2 - a) % n2;
                    std::vector<double> length{ 0.0 };
                    for (size_t k = 0; k < steps; ++k)
                        length.push_back(length.back() + Dist3(r2[(a + k) % n2].data(), r2[(a + k + 1) % n2].data()));
                    for (size_t k = 1; k < steps; ++k)
                    {
                        const double f = length[steps] > 0.0 ? length[k] / length[steps] : 0.0;
                        Vec3& t = target[(a + k) % n2];
                        for (size_t c = 0; c < 3; ++c)
                            t[c] = r4[r][c] + (r4[(r + 1) % n4][c] - r4[r][c]) * f;
                    }
                }
            }
            std::map<size_t, Vec3> moved;
            for (size_t i = 0; i < top.size(); ++i)
                moved[top[i]] = { target[i][0] - r2[i][0], target[i][1] - r2[i][1], target[i][2] - r2[i][2] };
            // The head's move: the median of the top's moves, axis by axis (+ 0.0, so that no -0.0 is added). DOAX2 hangs
            // its head model's root on the body's head node, the neck's top, where the converter maps DOAX2's neck node
            // onto DOA4's head joint, the neck's base: its head lands short of DOA4's by one vector a girl, as the top of its
            // neck does (tnmodel.py's neck_fit says more). The swimsuit's pieces on DOAX2's head node (ears and the like)
            // move by it, and sit on DOA4's head as on DOAX2's.
            Vec3 headMove{};
            for (size_t c = 0; c < 3; ++c)
            {
                std::vector<double> axis;
                for (const size_t x : top)
                    axis.push_back(moved.at(x)[c]);
                std::sort(axis.begin(), axis.end());
                headMove[c] = axis[axis.size() / 2] + 0.0;
            }
            std::vector<Vec3> topAt;
            for (const size_t x : top)
                topAt.push_back(verts[x].bind);
            // The places that hold the skin: where the body's parts meet the body's parts in other objects (the chest,
            // the clavicles), so that the skin moves the same under every swimsuit.
            std::vector<Vec3> held;
            for (const size_t i : meets)
                if (isBody(verts[i].pi))
                    held.push_back(verts[i].bind);
            // The skin's shifts: each body vertex by its share of the top's moves.
            std::vector<Vec3> shift(verts.size());
            std::vector<char> done(verts.size(), 0);
            for (size_t i = 0; i < verts.size(); ++i)
            {
                if (!isBody(verts[i].pi))
                    continue;
                const Vec3& b = verts[i].bind;
                double share = 1.0;
                Vec3 mv{};
                if (const auto it = moved.find(place[i]); it != moved.end())
                    mv = it->second;
                else
                {
                    double dt = 0.0, df = 0.0;
                    for (size_t k = 0; k < topAt.size(); ++k)
                    {
                        const double d = Dist3(b.data(), topAt[k].data());
                        dt = k == 0 ? d : std::min(dt, d);
                    }
                    const std::vector<Vec3>& seamAt = held;
                    for (size_t k = 0; k < seamAt.size(); ++k)
                    {
                        const double d = Dist3(b.data(), seamAt[k].data());
                        df = k == 0 ? d : std::min(df, d);
                    }
                    share = seamAt.empty() ? 1.0 : df + dt > 0.0 ? df / (df + dt) : 0.0;
                    bool exact = false;
                    double num[3] = { 0.0, 0.0, 0.0 }, den = 0.0;
                    for (size_t k = 0; k < top.size(); ++k)
                    {
                        const Vec3& q = topAt[k];
                        const double dx = b[0] - q[0], dy = b[1] - q[1], dz = b[2] - q[2];
                        const double d2 = dx * dx + dy * dy + dz * dz;
                        const Vec3& m = moved.at(top[k]);
                        if (d2 == 0.0)
                        {
                            mv = m;
                            exact = true;
                            break;
                        }
                        const double wk = 1.0 / d2;
                        for (size_t c = 0; c < 3; ++c)
                            num[c] += m[c] * wk;
                        den += wk;
                    }
                    if (!exact)
                        for (size_t c = 0; c < 3; ++c)
                            mv[c] = num[c] / den;
                }
                shift[i] = { mv[0] * share, mv[1] * share, mv[2] * share };
                done[i] = 1;
            }
            // The swimsuit's, in every object: each vertex within kNeckReach of the skin takes the skin's shift where the
            // skin is nearest it, the skin being the body's triangles in DOAX2's bind pose: the neck object's, which move as
            // above, and the other objects' around them, which don't (the nearest point of each triangle, its shift its
            // corners' by their weights there). So what the swimsuit has on the neck moves with the skin under it, whatever
            // object it's drawn in (some swimsuits' chest and clavicle pieces reach above the body's own seam), the two
            // sides of the swimsuit's own seams move alike, and a strap on the chest stays put. The nearest point weighs 1,
            // each other triangle's (the least squared distance over its own) to the 32nd, left out under kNeckBlend (1.12
            // times as far): where two points of the skin are nearly as near (a concave throat), the shift blends from one
            // to the other rather than jumping, which folded a swimsuit's triangles. But where the nearest point's own
            // shift is none, none.
            std::vector<Vec3> skinAt, skinMv;
            std::map<size_t, size_t> atSkin;
            for (size_t i = 0; i < verts.size(); ++i)
                if (isBody(verts[i].pi))
                {
                    atSkin[i] = skinAt.size();
                    skinAt.push_back(verts[i].bind);
                    skinMv.push_back(shift[i]);
                }
            Vec3 lo = skinAt.at(0), hi = skinAt.at(0);
            for (const Vec3& q : skinAt)
                for (size_t k = 0; k < 3; ++k)
                {
                    lo[k] = std::min(lo[k], q[k]);
                    hi[k] = std::max(hi[k], q[k]);
                }
            std::vector<Triangle3> skin;
            const auto keep = [&](const Triangle3& t) {
                const Vec3 &a = skinAt[t[0]], &b = skinAt[t[1]], &c = skinAt[t[2]];
                for (size_t k = 0; k < 3; ++k)
                    if (std::max({ a[k], b[k], c[k] }) < lo[k] - 2.0 * kNeckReach || std::min({ a[k], b[k], c[k] }) > hi[k] + 2.0 * kNeckReach)
                        return;
                const double ab[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, ac[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
                if (ab[1] * ac[2] - ab[2] * ac[1] != 0.0 || ab[2] * ac[0] - ab[0] * ac[2] != 0.0 || ab[0] * ac[1] - ab[1] * ac[0] != 0.0)
                    skin.push_back(t);
            };
            for (const Triangle3& t : tris)
                keep({ atSkin.at(t[0]), atSkin.at(t[1]), atSkin.at(t[2]) });
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (!isBody(pi) || p.target == neck)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    const Bytes ib = p.m->Ib(d.words[2]);
                    std::vector<uint16_t> idx;
                    for (size_t k = 0; k + 1 < ib.size(); k += 2)
                        idx.push_back(uint16_t(ib[k] << 8 | ib[k + 1]));
                    const size_t b0 = skinAt.size();
                    for (const Vec3& q : Positions(d, p.m->DeclVbs(d)[0]))
                    {
                        skinAt.push_back({ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] });
                        skinMv.push_back({ 0.0, 0.0, 0.0 });
                    }
                    for (const Bytes* rec : p.byDecl.at(uint32_t(li)))
                    {
                        const uint32_t start = MeshWord(*rec, 4), cnt = MeshWord(*rec, 5);
                        if (size_t(start) + cnt > idx.size())
                            Fail("a mesh's indices outside its geometry's");
                        const std::vector<uint16_t> strip = Stitch(idx.data() + start, cnt);
                        for (const Triangle3& t : StripTriangles(strip.data(), strip.size()))
                        {
                            if (std::max({ t[0], t[1], t[2] }) >= d.vertices)
                                Fail("a mesh's index past its geometry's vertices");
                            keep({ t[0] + b0, t[1] + b0, t[2] + b0 });
                        }
                    }
                }
            }
            // Each triangle in the cells it touches, of those a swimsuit vertex's query can look in (suitShift: a place
            // within kNeckReach of the neck's box, and the cells next to its own), and a cell more each way.
            const CellBox reach = Reach({ { lo[0] - kNeckReach, lo[1] - kNeckReach, lo[2] - kNeckReach },
                                            { hi[0] + kNeckReach, hi[1] + kNeckReach, hi[2] + kNeckReach } },
                kNeckCells, 2);
            std::map<Cell, std::vector<size_t>> grid;
            for (size_t k = 0; k < skin.size(); ++k)
            {
                const Vec3 &a = skinAt[skin[k][0]], &b = skinAt[skin[k][1]], &c = skinAt[skin[k][2]];
                Cell c0 = CellOf({ std::min({ a[0], b[0], c[0] }), std::min({ a[1], b[1], c[1] }), std::min({ a[2], b[2], c[2] }) }, kNeckCells);
                Cell c1 = CellOf({ std::max({ a[0], b[0], c[0] }), std::max({ a[1], b[1], c[1] }), std::max({ a[2], b[2], c[2] }) }, kNeckCells);
                Within(c0, c1, reach);
                for (int64_t x = c0[0]; x <= c1[0]; ++x)
                    for (int64_t y = c0[1]; y <= c1[1]; ++y)
                        for (int64_t z = c0[2]; z <= c1[2]; ++z)
                            grid[{ x, y, z }].push_back(k);
            }
            const double reach2 = kNeckReach * kNeckReach;
            struct Near
            {
                double d2;
                Triangle3 t;
                Vec3 w;
            };
            std::vector<size_t> ks;
            std::vector<Near> near;
            // A swimsuit vertex's shift, by its place in DOAX2's bind pose.
            const auto suitShift = [&](const Vec3& b) -> Vec3 {
                for (size_t k = 0; k < 3; ++k)
                    if (b[k] < lo[k] - kNeckReach || b[k] > hi[k] + kNeckReach)
                        return { 0.0, 0.0, 0.0 };
                ks.clear();
                ForNear(grid, CellOf(b, kNeckCells), [&](size_t k) { ks.push_back(k); });
                std::sort(ks.begin(), ks.end());
                ks.erase(std::unique(ks.begin(), ks.end()), ks.end());
                near.clear();
                bool found = false;
                double least = 0.0;
                Vec3 plain{};
                for (const size_t k : ks)
                {
                    const Triangle3& t = skin[k];
                    Vec3 w;
                    const double d2 = NearestOn(b, skinAt[t[0]], skinAt[t[1]], skinAt[t[2]], w);
                    near.push_back({ d2, t, w });
                    if (!found || d2 < least)
                    {
                        found = true;
                        least = d2;
                        for (size_t j = 0; j < 3; ++j)
                            plain[j] = w[0] * skinMv[t[0]][j] + w[1] * skinMv[t[1]][j] + w[2] * skinMv[t[2]][j];
                    }
                }
                if (!found || least > reach2 || (plain[0] == 0.0 && plain[1] == 0.0 && plain[2] == 0.0))
                    return { 0.0, 0.0, 0.0 };
                double num[3] = { 0.0, 0.0, 0.0 }, den = 0.0;
                for (const Near& n : near)
                {
                    double u = 1.0;
                    if (n.d2 != least)
                    {
                        u = least / n.d2;
                        if (u < kNeckBlend)
                            continue;
                        for (int k = 0; k < 5; ++k)
                            u = u * u;
                    }
                    for (size_t j = 0; j < 3; ++j)
                        num[j] += u * (n.w[0] * skinMv[n.t[0]][j] + n.w[1] * skinMv[n.t[1]][j] + n.w[2] * skinMv[n.t[2]][j]);
                    den += u;
                }
                return { num[0] / den, num[1] / den, num[2] / den };
            };
            size_t onHead = 0;
            for (size_t i = 0; i < verts.size(); ++i)
                if (!done[i])
                {
                    if (parts[verts[i].pi].role == kHead)
                    {
                        shift[i] = headMove;
                        ++onHead;
                    }
                    else
                        shift[i] = suitShift(verts[i].bind);
                }
            size_t shifted = 0;
            for (size_t i = 0; i < verts.size(); ++i)
            {
                shifted += shift[i][0] != 0.0 || shift[i][1] != 0.0 || shift[i][2] != 0.0;
                out[{ verts[i].pi, verts[i].li }].push_back(shift[i]);
            }
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (isBody(pi) || p.target == neck || p.role == kRoleChain)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    std::vector<Vec3> sh;
                    size_t moves = 0;
                    for (const Vec3& q : Positions(d, p.m->DeclVbs(d)[0]))
                    {
                        if (p.role == kHead)
                        {
                            sh.push_back(headMove);
                            ++onHead;
                        }
                        else
                            sh.push_back(suitShift({ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] }));
                        moves += sh.back()[0] != 0.0 || sh.back()[1] != 0.0 || sh.back()[2] != 0.0;
                    }
                    if (moves)
                    {
                        out[{ pi, li }] = std::move(sh);
                        shifted += moves;
                    }
                }
            }
            std::map<std::pair<size_t, size_t>, std::vector<Vec3>> before;
            for (const Vert& x : verts)
                before[{ x.pi, x.li }].push_back(x.conv);
            const size_t unfolded = Unfold(parts, out, before);
            double total = 0.0, most = 0.0;
            for (const size_t x : top)
            {
                const Vec3& m = moved.at(x);
                const double d = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                total += d;
                most = std::max(most, d);
            }
            char text[384];
            snprintf(text, sizeof text, "neck: the top of DOAX2's neck (%zu vertices) onto the rim of the frame's (%zu), %.1f mm on average, %.1f at most; %zu vertices moved",
                top.size(), rimLoop.size(), total / double(top.size()) * 1000, most * 1000, shifted);
            line = text;
            if (onHead)
            {
                const double head = std::sqrt(headMove[0] * headMove[0] + headMove[1] * headMove[1] + headMove[2] * headMove[2]);
                snprintf(text, sizeof text, "; the swimsuit's pieces on DOAX2's head (%zu vertices) with the head, %.1f mm", onHead, head * 1000);
                line += text;
            }
            if (unfolded)
            {
                snprintf(text, sizeof text, "; %zu places where it folded triangles given their neighbours' displacement", unfolded);
                line += text;
            }
            return out;
        }

        // Where the physics' geometry goes as the model is assembled: the fit's root, the geometries the physics writes
        // ((node, geometry): made CPU-written, three copies of their vertices), and where each went.
        struct Written
        {
            size_t root = 0;
            const std::set<std::pair<size_t, size_t>>* decls = nullptr;
            PlacedMap* placed = nullptr;
            const std::set<std::pair<size_t, size_t>>* anchorDecls = nullptr;
            AnchoredMap* anchored = nullptr;
        };

        // Which geometries of other objects than the chest's the morph moves too, through aliases in the chest's object,
        // each cut in two (SplitTwin) so that only its moving part is CPU-written: those whose breast targets move a
        // vertex, but one the swimsuit's physics writes (`written`), one past what the morph's list can name, the `drop`
        // costliest (TwinCost; Convert leaves them out one by one while the model is over its budget with them), or one
        // with no room left among the kObjectStreams geometries the writer's table holds, whose report lines say why, in
        // the parts' order (tnmodel.py's alias_plan, which says how).
        void AliasPlan(ChestMotion& chest, const std::vector<Part>& parts, const std::vector<Obj>& objs, const Written* written, size_t drop)
        {
            int64_t room = int64_t(kObjectStreams) - int64_t(objs.at(chest.object).decls.size());
            for (const Part& p : parts)
                if (p.target == chest.object)
                    room -= int64_t(p.decls.size());
            struct Candidate
            {
                size_t pi, li;
                int64_t cost;
                std::string why, what;
            };
            std::vector<Candidate> twins;
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (p.target == chest.object)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    if (d.streams.size() <= kDown)
                        continue;
                    const std::vector<bool> moves = Moving(*p.m, d);
                    if (std::find(moves.begin(), moves.end(), true) == moves.end())
                        continue;
                    uint64_t st = 4ull * p.count;
                    for (const Element& e : KeptElements(d))
                        st += e.usage == kTexCoord ? 8 : 12;
                    std::string why;
                    if (written && strcmp(p.label, "suit") == 0 && written->decls->count({ p.node, li }))
                        why = "the swimsuit's physics writes it";
                    else if (st * d.vertices > 0x1000000)
                        why = "past what the morph's list can name";
                    const int64_t cost = why.empty() ? TwinCost(*p.m, d, p.byDecl.at(uint32_t(li)), moves, st) : 0;
                    twins.push_back({ pi, li, cost, why,
                        std::string(p.label) + " node " + std::to_string(p.node) + " (" + RoleName(p.role) + ")'s geometry " + std::to_string(li) +
                            ", in object " + std::to_string(p.target) });
                }
            }
            std::vector<Candidate*> costliest;
            for (Candidate& twin : twins)
                if (twin.why.empty())
                    costliest.push_back(&twin);
            std::stable_sort(costliest.begin(), costliest.end(), [](const Candidate* a, const Candidate* b) { return a->cost > b->cost; });
            for (size_t k = 0; k < std::min(drop, costliest.size()); ++k)
                costliest[k]->why = "the model over its budget with it";
            for (Candidate& twin : twins)
            {
                if (twin.why.empty() && room <= 0)
                    twin.why = "no room for its alias among the chest's object's " + std::to_string(kObjectStreams) + " geometries";
                if (twin.why.empty())
                {
                    chest.aliased.insert({ twin.pi, twin.li });
                    --room;
                }
                else
                    chest.refused.push_back("breast motion: " + twin.what + ", not aliased: " + twin.why + "; the window holds its seams");
            }
        }

        // --- textures decoded (tnmodel.py's decode_texture): the thumbnails' and material 59's highlights' ---

        constexpr uint32_t kFormatDxt1 = 18, kFormatDxt3 = 19, kFormatDxt5 = 20;

        // A texture's base level, decoded: RGBA rows.
        struct Image
        {
            uint32_t w = 0, h = 0;
            std::vector<uint8_t> rgba;
        };

        // tnmodel.py's texture_swap: the texture's bytes in the order its format reads them (1: each 16-bit word's swapped, 2: each
        // 32-bit word's).
        Bytes Swapped(const Bytes& raw, uint32_t endian)
        {
            Bytes b = raw;
            if (endian == 1)
                for (size_t i = 0; i + 1 < b.size(); i += 2)
                    std::swap(b[i], b[i + 1]);
            else if (endian == 2)
                for (size_t i = 0; i + 3 < b.size(); i += 4)
                {
                    std::swap(b[i], b[i + 3]);
                    std::swap(b[i + 1], b[i + 2]);
                }
            return b;
        }

        std::array<uint8_t, 3> Rgb565(uint32_t c)
        {
            return { uint8_t(((c >> 11) & 31) * 255 / 31), uint8_t(((c >> 5) & 63) * 255 / 63), uint8_t((c & 31) * 255 / 31) };
        }

        uint32_t Le16(const Bytes& b, size_t o)
        {
            return uint32_t(b[o]) | uint32_t(b[o + 1]) << 8;
        }

        // tnmodel.py's decode_texture: a texture's base level (DXT1, DXT3, DXT5 or 8888, tiled or linear), or none for
        // another format.
        bool DecodeTexture(const Texture& t, Image& out)
        {
            const std::vector<uint32_t>& f = t.fetch;
            const uint32_t format = f[1] & 0x3F, endian = (f[1] >> 6) & 3;
            const uint32_t w = TexWidth(f), h = TexHeight(f), pitch = TexPitch(f);
            const bool tiled = (f[0] >> 31) != 0;
            if ((format != kFormat8888 && format != kFormatDxt1 && format != kFormatDxt3 && format != kFormatDxt5) || uint64_t(w) * h > 4096 * 4096)
                return false;
            const Bytes raw = Swapped(t.base, endian);
            out.w = w;
            out.h = h;
            out.rgba.assign(size_t(w) * h * 4, 0);
            if (format == kFormat8888)
            {
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x)
                    {
                        const size_t o = tiled ? TiledOffset(x, y, uint32_t(Align(pitch, 32)), 2) : (size_t(y) * pitch + x) * 4;
                        if (o + 4 > raw.size())
                            continue;
                        uint8_t* p = &out.rgba[(size_t(y) * w + x) * 4];
                        // In memory as the GPU reads it, swapped: a, b, g, r.
                        p[0] = raw[o + 3];
                        p[1] = raw[o + 2];
                        p[2] = raw[o + 1];
                        p[3] = raw[o];
                    }
                return true;
            }
            const size_t block = format == kFormatDxt1 ? 8 : 16;
            const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bpitch = uint32_t(Align(pitch / 4, 32));
            for (uint32_t by = 0; by < bh; ++by)
                for (uint32_t bx = 0; bx < bw; ++bx)
                {
                    const size_t o = tiled ? TiledOffset(bx, by, bpitch, block == 8 ? 3 : 4) : (size_t(by) * (pitch / 4) + bx) * block;
                    if (o + block > raw.size())
                        continue;
                    std::array<uint8_t, 16> alpha;
                    alpha.fill(255);
                    if (format == kFormatDxt5)
                    {
                        const uint32_t a0 = raw[o], a1 = raw[o + 1];
                        uint64_t bits = 0;
                        for (size_t k = 0; k < 6; ++k)
                            bits |= uint64_t(raw[o + 2 + k]) << (8 * k);
                        std::array<uint32_t, 8> table{ a0, a1 };
                        if (a0 > a1)
                            for (uint32_t k = 0; k < 6; ++k)
                                table[2 + k] = ((6 - k) * a0 + (k + 1) * a1) / 7;
                        else
                        {
                            for (uint32_t k = 0; k < 4; ++k)
                                table[2 + k] = ((4 - k) * a0 + (k + 1) * a1) / 5;
                            table[6] = 0;
                            table[7] = 255;
                        }
                        for (size_t k = 0; k < 16; ++k)
                            alpha[k] = uint8_t(table[(bits >> (3 * k)) & 7]);
                    }
                    else if (format == kFormatDxt3)
                    {
                        uint64_t bits = 0;
                        for (size_t k = 0; k < 8; ++k)
                            bits |= uint64_t(raw[o + k]) << (8 * k);
                        for (size_t k = 0; k < 16; ++k)
                            alpha[k] = uint8_t(((bits >> (4 * k)) & 15) * 17);
                    }
                    const size_t c = o + block - 8;
                    const uint32_t c0 = Le16(raw, c), c1 = Le16(raw, c + 2);
                    const std::array<uint8_t, 3> p0 = Rgb565(c0), p1 = Rgb565(c1);
                    std::array<std::array<uint8_t, 3>, 4> palette{ p0, p1 };
                    const bool transparent = !(c0 > c1 || format != kFormatDxt1);
                    for (size_t k = 0; k < 3; ++k)
                    {
                        if (!transparent)
                        {
                            palette[2][k] = uint8_t((2 * p0[k] + p1[k]) / 3);
                            palette[3][k] = uint8_t((p0[k] + 2 * p1[k]) / 3);
                        }
                        else
                        {
                            palette[2][k] = uint8_t((p0[k] + p1[k]) / 2);
                            palette[3][k] = 0;
                        }
                    }
                    const uint32_t indices = uint32_t(Le16(raw, c + 4)) | uint32_t(Le16(raw, c + 6)) << 16;
                    for (uint32_t k = 0; k < 16; ++k)
                    {
                        const uint32_t x = bx * 4 + (k & 3), y = by * 4 + (k >> 2);
                        if (x >= w || y >= h)
                            continue;
                        const uint32_t i = (indices >> (2 * k)) & 3;
                        uint8_t* p = &out.rgba[(size_t(y) * w + x) * 4];
                        p[0] = palette[i][0];
                        p[1] = palette[i][1];
                        p[2] = palette[i][2];
                        p[3] = transparent && i == 3 ? 0 : alpha[k];
                    }
                }
            return true;
        }

        // --- material 59's highlight (tnmodel.py's, analysis/doax2_swimsuits.md, Milestone 22) ---
        //
        // DOAX2 draws material 59 with material 52's shader but for its highlight: (R.L)^power times its fourth stage's
        // texture (UV set 3) per texel, where 52's is the record's colour (words 40-42, halved by both games). Where the
        // texture can't be drawn (PatternMap, below), the mesh is drawn as 52, its record's colour the texture's mean over
        // the texels its triangles cover, doubled. Integers but for one division, the coverage test exact (UV set 3 snapped
        // to 1/256 of a texel), so Python and C++ agree to the bit.

        constexpr int64_t kHighlightGrid = 256;  // a texel's width and height in the coverage test's units
        constexpr double kHighlightReach = 256.0; // UV set 3's coordinates farther from 0 (repeats) keep the record's colour:
                                                  // the swimsuits' reach 117 at most, and 256 keeps the test's products within
                                                  // 64 bits for any texture decoded (8192 a side: 2^29 a coordinate)
        constexpr size_t kHighlightAt = 160;     // words 40-42 of a mesh record: the highlight's colour

        // Python's a // b and its ceiling, for b > 0.
        int64_t FloorDiv(int64_t a, int64_t b)
        {
            const int64_t q = a / b;
            return a % b != 0 && a < 0 ? q - 1 : q;
        }
        int64_t CeilDiv(int64_t a, int64_t b)
        {
            return -FloorDiv(-a, b);
        }
        // Python's a % b, for b > 0.
        int64_t Wrap(int64_t a, int64_t b)
        {
            const int64_t r = a % b;
            return r < 0 ? r + b : r;
        }

        // A source model's textures as material 59's highlights read them: each one's rows' running sums of red, green
        // and blue (DecodeTexture's base level), decoded once (tnmodel.py's Highlights).
        struct Highlights
        {
            struct Map
            {
                bool ok = false;
                int64_t w = 0, h = 0;
                std::vector<int64_t> sums; // row y's channel c from (y * 3 + c) * (w + 1): w + 1 running sums
                const int64_t* Row(int64_t y, int c) const
                {
                    return &sums[size_t((y * 3 + c) * (w + 1))];
                }
            };

            explicit Highlights(const Model& model) : m(&model) {}

            const Map& Rows(uint32_t t)
            {
                if (const auto it = maps.find(t); it != maps.end())
                    return it->second;
                if (!read)
                {
                    regions = TextureRegions(*m);
                    read = true;
                }
                Map map;
                Image image;
                if (t < regions.size() && DecodeTexture(regions[t], image))
                {
                    map.ok = true;
                    map.w = image.w;
                    map.h = image.h;
                    map.sums.assign(size_t(map.h * 3 * (map.w + 1)), 0);
                    for (int64_t y = 0; y < map.h; ++y)
                        for (int c = 0; c < 3; ++c)
                        {
                            int64_t* s = &map.sums[size_t((y * 3 + c) * (map.w + 1))];
                            for (int64_t x = 0; x < map.w; ++x)
                                s[x + 1] = s[x] + image.rgba[size_t((y * map.w + x) * 4 + c)];
                        }
                }
                return maps.emplace(t, std::move(map)).first->second;
            }

            const Model* m;
            bool read = false;
            std::vector<Texture> regions;
            std::map<uint32_t, Map> maps;
        };

        // A material-59 mesh's highlight colour for words 40-42 (`rec`, of geometry `d` of model `m`; tnmodel.py's
        // highlight): twice its fourth stage's texture's mean red, green and blue (0-1) over the texels whose centres its
        // triangles cover in UV set 3 (each as often as a triangle covers it, edges included; the texture repeats), or over
        // the texels under its vertices where its triangles cover none. False, with why, where it can't be had: the mesh then
        // keeps its record's colour.
        bool Highlight(const Model& m, const DeclInfo& d, const Bytes& rec, Highlights& maps, std::array<double, 3>& colour, std::string& why)
        {
            const std::vector<std::pair<size_t, uint32_t>> stages = MeshTextures(rec);
            if (stages.size() < 4 || stages[3].second == 0xFFFFFFFF || MeshWord(rec, 7) < kHighlightAt + 12)
            {
                why = "no fourth stage";
                return false;
            }
            const uint32_t t = stages[3].second;
            const Highlights::Map& map = maps.Rows(t);
            if (!map.ok)
            {
                why = "its texture " + std::to_string(t) + " can't be read";
                return false;
            }
            const Element* uv = nullptr;
            for (const Element& e : d.elements)
                if (!uv && e.stream == 0 && e.usage == kTexCoord && e.index == 3)
                    uv = &e;
            if (!uv)
            {
                why = "its geometry has no UV set 3";
                return false;
            }
            const uint32_t format = uv->type & 0x3F;
            if (format != 31 && format != 32 && format != 37 && format != 38)
            {
                why = "its UV set 3's format " + std::to_string(format) + " isn't read";
                return false;
            }
            const uint32_t st = Stride(d.elements, 0);
            const Bytes vb = m.DeclVbs(d)[0];
            const Bytes ib = m.Ib(d.words[2]);
            std::vector<uint16_t> idx(ib.size() / 2);
            for (size_t k = 0; k < idx.size(); ++k)
                idx[k] = uint16_t(ib[2 * k] << 8 | ib[2 * k + 1]);
            const uint32_t start = MeshWord(rec, 4), cnt = MeshWord(rec, 5);
            if (size_t(start) + cnt > idx.size())
            {
                why = "its indices are outside its geometry's";
                return false;
            }
            const In in{ vb };
            std::set<uint16_t> vertices;
            for (size_t k = start; k < size_t(start) + cnt; ++k)
                if (idx[k] != 0xFFFF)
                    vertices.insert(idx[k]);
            std::map<uint16_t, std::array<int64_t, 2>> grid;
            for (const uint16_t v : vertices)
            {
                if ((size_t(v) + 1) * st > vb.size())
                {
                    why = "a vertex is outside its buffer";
                    return false;
                }
                const std::vector<double> c = Decode(uv->type, in, size_t(v) * st + uv->offset);
                const double u = c[0], s = c[1];
                if (!(std::fabs(u) <= kHighlightReach && std::fabs(s) <= kHighlightReach))
                {
                    why = "UV set 3 out of reach";
                    return false;
                }
                grid[v] = { int64_t(std::floor(u * double(map.w) * double(kHighlightGrid) + 0.5)),
                    int64_t(std::floor(s * double(map.h) * double(kHighlightGrid) + 0.5)) };
            }
            const int64_t g = kHighlightGrid, half = kHighlightGrid / 2;
            std::array<int64_t, 3> total{};
            int64_t n = 0;
            const auto span = [&](int64_t y, int64_t x0, int64_t count) {
                const int64_t full = count / map.w, rem = count % map.w, x = Wrap(x0, map.w);
                for (int c = 0; c < 3; ++c)
                {
                    const int64_t* row = map.Row(Wrap(y, map.h), c);
                    const int64_t part = x + rem <= map.w ? row[x + rem] - row[x] : row[map.w] - row[x] + row[x + rem - map.w];
                    total[size_t(c)] += full * row[map.w] + part;
                }
            };
            for (const Triangle3& tri : StripTriangles(idx.data() + start, cnt))
            {
                int64_t ax = grid.at(uint16_t(tri[0]))[0], ay = grid.at(uint16_t(tri[0]))[1];
                int64_t bx = grid.at(uint16_t(tri[1]))[0], by = grid.at(uint16_t(tri[1]))[1];
                int64_t cx = grid.at(uint16_t(tri[2]))[0], cy = grid.at(uint16_t(tri[2]))[1];
                const int64_t area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
                if (area == 0)
                    continue;
                if (area < 0)
                {
                    std::swap(bx, cx);
                    std::swap(by, cy);
                }
                const std::array<std::array<int64_t, 4>, 3> edges{ { { ax, ay, bx, by }, { bx, by, cx, cy }, { cx, cy, ax, ay } } };
                const int64_t y0 = CeilDiv(std::min({ ay, by, cy }) - half, g), y1 = FloorDiv(std::max({ ay, by, cy }) - half, g);
                for (int64_t y = y0; y <= y1; ++y)
                {
                    const int64_t py = y * g + half;
                    bool hasLo = false, hasHi = false, inside = true;
                    int64_t lo = 0, hi = 0;
                    for (const auto& [xa, ya, xb, yb] : edges)
                    {
                        // (xb - xa)(py - ya) - (yb - ya)(px - xa) >= 0: A px + B >= 0
                        const int64_t ka = ya - yb, kb = (xb - xa) * (py - ya) + (yb - ya) * xa;
                        if (ka > 0)
                        {
                            const int64_t v = CeilDiv(-kb, ka);
                            lo = hasLo ? std::max(lo, v) : v;
                            hasLo = true;
                        }
                        else if (ka < 0)
                        {
                            const int64_t v = FloorDiv(kb, -ka);
                            hi = hasHi ? std::min(hi, v) : v;
                            hasHi = true;
                        }
                        else if (kb < 0)
                            inside = false;
                    }
                    if (!inside || !hasLo || !hasHi)
                        continue;
                    const int64_t x0 = CeilDiv(lo - half, g), x1 = FloorDiv(hi - half, g);
                    if (x0 > x1)
                        continue;
                    span(y, x0, x1 - x0 + 1);
                    n += x1 - x0 + 1;
                }
            }
            if (n == 0)
                for (const auto& [v, at] : grid)
                {
                    span(FloorDiv(at[1], g), FloorDiv(at[0], g), 1);
                    n += 1;
                }
            if (n == 0)
            {
                why = "it has no triangles";
                return false;
            }
            for (size_t c = 0; c < 3; ++c)
                colour[c] = 2.0 * double(total[c]) / (255.0 * double(n));
            return true;
        }

        // --- material 59's map drawn (analysis/doax2_swimsuits.md, Milestone 23; tnmodel.py's pattern_map says how: the
        // variant samples it at UV set 1's coordinates, which a geometry whose meshes' second stages are 1x1 textures carries
        // UV set 3 in) ---

        constexpr size_t kMapStages = 4; // a mapped mesh's stages, the map its fourth

        // A map: its source (0 the body, 1 the swimsuit) and its texture there, as a UsedTexture's key.
        using MapKey = std::pair<int, size_t>;

        // Whether a mesh's second stage leaves UV set 1 free (tnmodel.py's second_stage_free; `regions`, its model's
        // TextureRegions): none, none with a texture, or a 1x1 one that wraps, mirrors or clamps to its texel in x and y
        // (its fetch constant's clamp fields 3 or less: not a border colour), which reads alike at any coordinates.
        bool SecondStageFree(const Bytes& rec, const std::vector<Texture>& regions)
        {
            const std::vector<std::pair<size_t, uint32_t>> stages = MeshTextures(rec);
            if (stages.size() < 2 || stages[1].second == 0xFFFFFFFF)
                return true;
            const uint32_t t = stages[1].second;
            if (t >= regions.size())
                return false;
            const std::vector<uint32_t>& f = regions[t].fetch;
            return (f[2] & 0x3FFFFFF) == 0 && ((f[0] >> 10) & 7) <= 3 && ((f[0] >> 13) & 7) <= 3;
        }

        // Whether a material-59 mesh (`rec`, of geometry `d` of model `m`, whose Highlight could be had) can be drawn with its
        // map (material 60): its fourth stage's texture in `t` and the route in `uv1Place` (UV set 3 in UV set 1's place,
        // where the geometry's meshes leave it `free`; else UV set 3 must be UV set 1 at every vertex the mesh draws), or
        // false with why (tnmodel.py's pattern_map).
        bool PatternMap(const Model& m, const DeclInfo& d, const Bytes& rec, bool free, uint32_t& t, bool& uv1Place, std::string& why)
        {
            const std::vector<std::pair<size_t, uint32_t>> stages = MeshTextures(rec);
            const In r{ rec };
            for (size_t k = 0; k < stages.size() && k < kMapStages; ++k)
            {
                const size_t s = stages[k].first;
                if (r.F32(s + 48) != 0.0 || r.F32(s + 52) != 0.0 || r.U32(s + 56) != 0)
                {
                    why = "a stage scrolls";
                    return false;
                }
            }
            const Element *uv1 = nullptr, *uv3 = nullptr;
            for (const Element& e : d.elements)
                if (e.stream == 0 && e.usage == kTexCoord)
                {
                    if (!uv1 && e.index == 1)
                        uv1 = &e;
                    if (!uv3 && e.index == 3)
                        uv3 = &e;
                }
            if (!uv1)
            {
                why = "its geometry has no UV set 1";
                return false;
            }
            if (!uv3)
            {
                why = "its geometry has no UV set 3";
                return false;
            }
            const uint32_t format = uv1->type & 0x3F;
            if (format != 31 && format != 32 && format != 37 && format != 38)
            {
                why = "its UV set 1's format " + std::to_string(format) + " isn't read";
                return false;
            }
            if (free)
            {
                t = stages[3].second;
                uv1Place = true;
                return true;
            }
            const uint32_t st = Stride(d.elements, 0);
            const Bytes vb = m.DeclVbs(d)[0];
            const Bytes ib = m.Ib(d.words[2]);
            std::vector<uint16_t> idx(ib.size() / 2);
            for (size_t k = 0; k < idx.size(); ++k)
                idx[k] = uint16_t(ib[2 * k] << 8 | ib[2 * k + 1]);
            const uint32_t start = MeshWord(rec, 4), cnt = MeshWord(rec, 5);
            std::set<uint16_t> vertices;
            for (size_t k = start; k < size_t(start) + cnt && k < idx.size(); ++k)
                if (idx[k] != 0xFFFF)
                    vertices.insert(idx[k]);
            const In in{ vb };
            for (const uint16_t v : vertices)
            {
                const std::vector<double> a = Decode(uv1->type, in, size_t(v) * st + uv1->offset);
                const std::vector<double> b = Decode(uv3->type, in, size_t(v) * st + uv3->offset);
                if (a[0] != b[0] || a[1] != b[1])
                {
                    why = "a second stage reads UV set 1 and UV set 3 isn't UV set 1";
                    return false;
                }
            }
            t = stages[3].second;
            uv1Place = false;
            return true;
        }

        // --- DOAX2's fur swimsuits (analysis/doax2_swimsuits.md, Milestone 24; tnmodel.py's FUR_SWIMSUITS says how: their
        // material-59 meshes as material 60 with a black 1x1 fourth stage and word 1 = 1, every other DOAX2 mesh's word 1
        // 0, and the catalog's section 0x600 at DOAX2's length) ---

        struct FurSwimsuit
        {
            const char* entry; // its archive and entry on the DOAX2 disc
            int mm;            // DOAX2's length, from its executable's table for the item
        };
        constexpr FurSwimsuit kFurSwimsuits[] = {
            // The girls' own outfits (items 7, 47, 82, 113, 145, 183, 215, 245, 285): Raccoon, Shiba, Panther, White Cat,
            // Bear, Rabbit, Panda, Leopard, Black Cat.
            { "werone.afs:14", 10 }, { "werone.afs:104", 10 }, { "werone.afs:184", 10 }, { "werone.afs:236", 10 }, { "werone.afs:300", 10 },
            { "wertwo.afs:40", 10 }, { "wertwo.afs:120", 10 }, { "wertwo.afs:220", 10 }, { "wertwo.afs:290", 10 },
            // Sold (items 79-81): Zircon, Beryl, Serpentine. DOAX2 furs them to 4 cm in its 3D scenes, but DOA4's 8 fixed
            // shells over 4 cm stand 5 mm apart and speckle well past the trim, so 2 cm, DOAX2's own length for these items
            // in its minigames (tnmodel.py's FUR_SWIMSUITS).
            { "werone.afs:178", 20 }, { "werone.afs:180", 20 }, { "werone.afs:182", 20 },
            // Sold (items 105-109): Tanzanite, Nephrite, Variscite, Malachite, Howlite.
            { "wertwo.afs:304", 25 }, { "wertwo.afs:306", 25 }, { "wertwo.afs:308", 25 }, { "wertwo.afs:310", 25 }, { "wertwo.afs:312", 25 },
            // Sold (items 292-294): Alnile, Deneb, Scheat.
            { "wertwo.afs:314", 25 }, { "wertwo.afs:316", 25 }, { "wertwo.afs:318", 25 },
        };
        constexpr uint32_t kFurSpacing = 8;  // section 0x600's N: DOA4's shells (8, fixed in its code) at 1/8 to 8/8 of the length
        constexpr double kFurTiling = 8.0;   // section 0x600's tiling: DOA4's strand textures 8 times across UV set 0 (tnmodel.py's FUR_TILING)
        constexpr uint32_t kFurSection = 6;  // the catalog's section of type 0x600 (its type byte)
        // A black 1x1 texture: DOAX2's own 1x1 textures' fetch constant (DXT1, tiled, wrapping, 2D) and their tile, its one
        // block transparent black (both colours 0, every index 3), so that the variant's rgb and E3AA's alpha are both 0.
        constexpr uint32_t kBlackFetch[6] = { 0x81000002, 0x00000052, 0, 0x00000D10, 0, 0x00000200 };
        constexpr size_t kBlackSize = 0x2000;

        // A conversion's fur (tnmodel.py's fur_for): DOAX2's length (mm, 0 for a swimsuit without), and whether DOAX2's word 1
        // stays as it is (a fur swimsuit whose fur can't be had, as before: `why`).
        struct Fur
        {
            int mm = 0;
            bool keepWord1 = false;
            std::string why;
        };

        Fur FurFor(const std::string& swimsuit, const Bytes& suitBytes, const Bytes& cat)
        {
            Fur fur;
            std::string key = swimsuit;
            for (char& c : key)
                c = char(std::tolower(uint8_t(c)));
            int mm = 0;
            for (const FurSwimsuit& s : kFurSwimsuits)
                if (key == s.entry)
                    mm = s.mm;
            if (!mm)
                return fur;
            const auto none = [&](const char* why) {
                fur.keepWord1 = true;
                fur.why = why;
                return fur;
            };
            if (cat.size() < 8 || memcmp(cat.data(), "CAT\0", 4) != 0)
                return none("the frame's catalog isn't one");
            const uint64_t at = SectionOf(cat, kFurSection);
            if (!at || at + 24 > cat.size())
                return none("the frame's catalog has no section 0x600");
            const Model suit(suitBytes);
            for (const ObjectInfo& o : suit.objects)
                for (const Bytes& rec : o.meshes)
                    if (MeshWord(rec, 12) == kMaterialPattern && (MeshTextures(rec).size() < kMapStages || MeshWord(rec, 7) < kHighlightAt + 12))
                        return none("a material-59 mesh has no fourth stage");
            fur.mm = mm;
            return fur;
        }

        // The catalog with its section 0x600 giving kFurSpacing, `mm` (DOAX2's length) and kFurTiling: the three words DOA4
        // reads; the others stay (tnmodel.py's fur_catalog).
        Bytes FurCatalog(const Bytes& cat, int mm)
        {
            Bytes out = cat;
            const uint64_t at = SectionOf(out, kFurSection);
            SetU32(out, size_t(at + 4), kFurSpacing);
            PutF32At(out, at + 8, double(mm) / 1000.0);
            PutF32At(out, at + 20, kFurTiling);
            return out;
        }

        // The report's line for a fur swimsuit (tnmodel.py's fur_line).
        std::string FurLine(int mm, uint32_t furred, uint32_t cleared)
        {
            char tiling[32];
            snprintf(tiling, sizeof tiling, "%g", kFurTiling);
            return "fur: DOAX2's on " + std::to_string(furred) + " material-59 meshes (material 60, a black 1x1 fourth stage), word 1 set on them and cleared on " +
                std::to_string(cleared) + " other DOAX2 meshes; section 0x600: " + std::to_string(kFurSpacing) + " shells over " + std::to_string(mm) +
                " mm, tiling " + tiling;
        }

        // --- the skin under the cloth (analysis/doax2_swimsuits.md, Milestone 34; tnmodel.py's cover_hold and the comment
        // before it, which say why) ---

        // tnmodel.py's COVER_CELLS, COVER_REACH, COVER_MARGIN, COVER_THRESHOLD, COVER_FADE and COVER_EPS.
        constexpr double kCoverCells = 100.0, kCoverReach = 0.06, kCoverMargin = 0.001, kCoverThreshold = 0.001, kCoverFade = 0.02,
                         kCoverEps = 1e-6;

        // Each cell of 1 / kCoverCells m the box from `lo` to `hi` touches, in order, and with `reach` only those in it
        // (tnmodel.py's _cells_box).
        template <class F>
        void ForCellsBox(const Vec3& lo, const Vec3& hi, const F& f, const CellBox* reach = nullptr)
        {
            Cell a = CellOf(lo, kCoverCells), b = CellOf(hi, kCoverCells);
            if (reach)
                Within(a, b, *reach);
            for (int64_t x = a[0]; x <= b[0]; ++x)
                for (int64_t y = a[1]; y <= b[1]; ++y)
                    for (int64_t z = a[2]; z <= b[2]; ++z)
                        f(Cell{ x, y, z });
        }

        // The cells r cells from cell c (their largest offset r), in order (tnmodel.py's _ring).
        template <class F>
        void ForRing(const Cell& c, int64_t r, const F& f)
        {
            for (int64_t dx = -r; dx <= r; ++dx)
                for (int64_t dy = -r; dy <= r; ++dy)
                    for (int64_t dz = -r; dz <= r; ++dz)
                        if (std::max({ dx < 0 ? -dx : dx, dy < 0 ? -dy : dy, dz < 0 ? -dz : dz }) == r)
                            f(Cell{ c[0] + dx, c[1] + dy, c[2] + dz });
        }

        // Where the ray o + t d meets the triangle abc (Moller-Trumbore, its edges within kCoverEps): t and its corners'
        // weights there (tnmodel.py's _ray_triangle).
        bool RayTriangle(const Vec3& o, const Vec3& d, const Vec3& a, const Vec3& b, const Vec3& c, double& t, Vec3& w)
        {
            const double e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
            const double e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
            const double p[3] = { d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0] };
            const double det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
            if (det == 0.0)
                return false;
            const double inv = 1.0 / det;
            const double s[3] = { o[0] - a[0], o[1] - a[1], o[2] - a[2] };
            const double u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inv;
            if (u < -kCoverEps || u > 1.0 + kCoverEps)
                return false;
            const double q[3] = { s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0] };
            const double v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
            if (v < -kCoverEps || u + v > 1.0 + kCoverEps)
                return false;
            t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv;
            w = { 1.0 - u - v, u, v };
            return true;
        }

        // A vertex of a geometry the morph writes, as ListMotion lists it (one a target moves, the window above 0): its six
        // targets' displacements (down, up, then kSway's) at the chest's scales and the window, and its share of side A's
        // weights (tnmodel.py's _morphed).
        struct Morphed
        {
            bool listed = false;
            std::array<Vec3, 6> moves{};
            double share = 0.0;
        };
        std::vector<Morphed> MorphedOf(const Model& m, const DeclInfo& d, const Matrix& at, const double (&scales)[6],
            const std::map<Cell, std::vector<Vec3>>& seams)
        {
            const std::vector<Vec3> base = Positions(d, m.DeclVbs(d)[0]);
            const std::vector<MorphTarget> targets = TargetsOf(m, d);
            const std::vector<bool> mv = Moving(m, d);
            std::vector<Morphed> out(d.vertices);
            for (uint32_t v = 0; v < d.vertices; ++v)
            {
                const Vec3& b = base[v];
                const double f = mv[v] ? Window(seams, { b[0] + at[12], b[1] + at[13], b[2] + at[14] }) : 0.0;
                if (f == 0.0)
                    continue;
                Morphed& o = out[v];
                o.listed = true;
                for (size_t i = 0; i < 6; ++i)
                {
                    const Vec3 t = F3(targets[i].vb, size_t(v) * targets[i].stride);
                    const double fs = scales[i] * f;
                    o.moves[i] = { fs * (t[0] - b[0]), fs * (t[1] - b[1]), fs * (t[2] - b[2]) };
                }
                o.share = SideShare(b[0]);
            }
            return out;
        }

        // The skin the morph writes that lies under the swimsuit's cloth, held back where the blends would take it through,
        // by (part, geometry) and vertex: covered where its place's ray out along its vertices' mean normal meets the cloth,
        // its motion relative to the cloth's there times (d - kCoverMargin) / M where the farthest the blends take it, M,
        // is more than that (d its distance from the nearest cloth), faded to none toward the cloth's open edge; none where
        // no place goes through by more than kCoverThreshold at first order (tnmodel.py's cover_hold, which says why).
        HeldMap CoverHold(const std::vector<Part>& parts, uint32_t chestObject, const std::set<std::pair<size_t, size_t>>& aliased,
            const std::map<Cell, std::vector<Vec3>>& seams, const double (&scales)[6], CoverStats& stats)
        {
            stats = CoverStats();
            struct Skin
            {
                size_t pi, li;
                uint32_t v;
                Vec3 place, normal;
                std::array<Vec3, 6> moves;
                double share;
            };
            std::vector<Vec3> pts;
            std::vector<Morphed> cloth;
            std::vector<Triangle3> tris;
            std::vector<Skin> skin;
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (p.role == kRoleChain)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    const bool writes = d.streams.size() > kDown && (p.target == chestObject || aliased.count({ pi, li }));
                    const Bytes src = p.m->DeclVbs(d)[0];
                    std::vector<Vec3> world;
                    for (const Vec3& q : Positions(d, src))
                        world.push_back({ q[0] + p.at[12], q[1] + p.at[13], q[2] + p.at[14] });
                    const std::vector<Morphed> morph = writes ? MorphedOf(*p.m, d, p.at, scales, seams) : std::vector<Morphed>(d.vertices);
                    if (strcmp(p.label, "suit") == 0)
                    {
                        const size_t first = pts.size();
                        pts.insert(pts.end(), world.begin(), world.end());
                        cloth.insert(cloth.end(), morph.begin(), morph.end());
                        for (const Triangle3& t : DeclTriangles(*p.m, d, p.byDecl.at(uint32_t(li))))
                        {
                            const Vec3 nn = Normal(world[t[0]], world[t[1]], world[t[2]]);
                            if (nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2] > 0.0)
                                tris.push_back({ first + t[0], first + t[1], first + t[2] });
                        }
                        continue;
                    }
                    const Element* ne = nullptr;
                    for (const Element& e : d.elements)
                        if (!ne && e.stream == 0 && e.usage == kNormal && e.index == 0)
                            ne = &e;
                    if (!writes || !ne)
                        continue;
                    const In in{ src };
                    const uint32_t st = Stride(d.elements, 0);
                    for (uint32_t v = 0; v < d.vertices; ++v)
                        if (morph[v].listed)
                        {
                            const std::vector<double> q = Decode(ne->type, in, size_t(v) * st + ne->offset);
                            if (q.size() < 3)
                                Fail("a geometry's normals aren't three values");
                            skin.push_back({ pi, li, v, world[v], { q[0], q[1], q[2] }, morph[v].moves, morph[v].share });
                        }
                }
            }
            if (skin.empty() || tris.empty())
                return {};
            std::vector<Vec3> places;
            for (const Skin& s : skin)
                places.push_back(s.place);
            // Each cloth triangle in the cells it touches, of those a skin place's ray and nearest cloth can look in (its
            // kCoverReach, as many rings of cells) and a few more each way.
            const CellBox reach = Reach(places, kCoverCells, int64_t(kCoverReach * kCoverCells) + 3);
            std::map<Cell, std::vector<size_t>> cells;
            for (size_t k = 0; k < tris.size(); ++k)
            {
                const Vec3 &A = pts[tris[k][0]], &B = pts[tris[k][1]], &C = pts[tris[k][2]];
                ForCellsBox({ std::min({ A[0], B[0], C[0] }), std::min({ A[1], B[1], C[1] }), std::min({ A[2], B[2], C[2] }) },
                    { std::max({ A[0], B[0], C[0] }), std::max({ A[1], B[1], C[1] }), std::max({ A[2], B[2], C[2] }) },
                    [&](const Cell& c) { cells[c].push_back(k); }, &reach);
            }
            std::vector<size_t> stamp(tris.size(), 0);
            size_t query = 0;
            // The first cloth triangle the ray o + t d meets, t in (0, kCoverReach] (the lowest triangle among equals).
            const auto ray = [&](const Vec3& o, const Vec3& d, double& th, size_t& hk, Vec3& hw) {
                ++query;
                bool any = false;
                const int steps = int(kCoverReach * kCoverCells * 2.0) + 1;
                for (int i = 0; i < steps; ++i)
                {
                    const double t0 = kCoverReach * i / steps, t1 = kCoverReach * (i + 1) / steps;
                    const Vec3 p0{ o[0] + t0 * d[0], o[1] + t0 * d[1], o[2] + t0 * d[2] };
                    const Vec3 p1{ o[0] + t1 * d[0], o[1] + t1 * d[1], o[2] + t1 * d[2] };
                    ForCellsBox({ std::min(p0[0], p1[0]), std::min(p0[1], p1[1]), std::min(p0[2], p1[2]) },
                        { std::max(p0[0], p1[0]), std::max(p0[1], p1[1]), std::max(p0[2], p1[2]) }, [&](const Cell& c) {
                            const auto it = cells.find(c);
                            if (it == cells.end())
                                return;
                            for (const size_t k : it->second)
                            {
                                if (stamp[k] == query)
                                    continue;
                                stamp[k] = query;
                                double t;
                                Vec3 w;
                                if (RayTriangle(o, d, pts[tris[k][0]], pts[tris[k][1]], pts[tris[k][2]], t, w) && t > 0.0 && t <= kCoverReach &&
                                    (!any || t < th || (t == th && k < hk)))
                                {
                                    th = t;
                                    hk = k;
                                    hw = w;
                                    any = true;
                                }
                            }
                        });
                }
                return any;
            };
            // The distance from o to the nearest cloth, within kCoverReach (else that).
            const auto nearest = [&](const Vec3& o) {
                ++query;
                const Cell c = CellOf(o, kCoverCells);
                bool any = false;
                double best = 0.0;
                const int64_t rings = int64_t(kCoverReach * kCoverCells) + 1;
                for (int64_t r = 0; r < rings; ++r)
                {
                    ForRing(c, r, [&](const Cell& cell) {
                        const auto it = cells.find(cell);
                        if (it == cells.end())
                            return;
                        for (const size_t k : it->second)
                        {
                            if (stamp[k] == query)
                                continue;
                            stamp[k] = query;
                            Vec3 w;
                            const double d2 = NearestOn(o, pts[tris[k][0]], pts[tris[k][1]], pts[tris[k][2]], w);
                            if (!any || d2 < best)
                                best = d2;
                            any = true;
                        }
                    });
                    if (any && best <= (double(r) / kCoverCells) * (double(r) / kCoverCells))
                        break;
                }
                return !any || best > kCoverReach * kCoverReach ? kCoverReach : std::sqrt(best);
            };
            const std::vector<size_t> place = Weld(places);
            std::map<size_t, std::vector<size_t>> members;
            for (size_t i = 0; i < place.size(); ++i)
                members[place[i]].push_back(i);
            // A covered place: its group, place, normal, the hit's distance, the cloth's motion there, and how far each of
            // its vertices can go relative to it.
            struct Covered
            {
                size_t group;
                Vec3 place, normal;
                double th;
                std::array<Vec3, 6> cloth;
                std::vector<double> farthest;
            };
            std::vector<Covered> covered;
            for (const auto& [g, ms] : members)
            {
                stats.places++;
                double nsum[3] = { 0.0, 0.0, 0.0 };
                for (const size_t i : ms)
                    for (size_t k = 0; k < 3; ++k)
                        nsum[k] += skin[i].normal[k];
                const double ln = std::sqrt(nsum[0] * nsum[0] + nsum[1] * nsum[1] + nsum[2] * nsum[2]);
                if (ln == 0.0)
                    continue;
                const Vec3 n{ nsum[0] / ln, nsum[1] / ln, nsum[2] / ln };
                const Vec3& s = skin[g].place;
                double th = 0.0;
                size_t hk = 0;
                Vec3 w{};
                if (!ray(s, n, th, hk, w))
                    continue;
                stats.covered++;
                const Triangle3& corners = tris[hk];
                // The cloth's motion at the hit: its six targets, and side A's and B's down and up.
                std::array<Vec3, 6> whole;
                for (size_t ti = 0; ti < 6; ++ti)
                {
                    double q[3] = { 0.0, 0.0, 0.0 };
                    for (size_t j = 0; j < 3; ++j)
                        if (const Morphed& cj = cloth[corners[j]]; cj.listed)
                            for (size_t x = 0; x < 3; ++x)
                                q[x] += w[j] * cj.moves[ti][x];
                    whole[ti] = { q[0], q[1], q[2] };
                }
                Vec3 sides[2][2];
                for (size_t side = 0; side < 2; ++side)
                    for (size_t ti = 0; ti < 2; ++ti)
                    {
                        double q[3] = { 0.0, 0.0, 0.0 };
                        for (size_t j = 0; j < 3; ++j)
                            if (const Morphed& cj = cloth[corners[j]]; cj.listed)
                            {
                                const double share = side == 0 ? cj.share : 1.0 - cj.share;
                                for (size_t x = 0; x < 3; ++x)
                                    q[x] += w[j] * (share * cj.moves[ti][x]);
                            }
                        sides[side][ti] = { q[0], q[1], q[2] };
                    }
                const Vec3* over[4][2] = { { &sides[0][0], &sides[0][1] }, { &sides[1][0], &sides[1][1] }, { &whole[2], &whole[3] },
                    { &whole[4], &whole[5] } };
                std::vector<double> farthest;
                for (const size_t i : ms)
                {
                    const Skin& sk = skin[i];
                    const double r = sk.share;
                    const Vec3& down = sk.moves[0];
                    const Vec3& up = sk.moves[1];
                    const Vec3 own[4][2] = { { { r * down[0], r * down[1], r * down[2] }, { r * up[0], r * up[1], r * up[2] } },
                        { { (1.0 - r) * down[0], (1.0 - r) * down[1], (1.0 - r) * down[2] }, { (1.0 - r) * up[0], (1.0 - r) * up[1], (1.0 - r) * up[2] } },
                        { sk.moves[2], sk.moves[3] }, { sk.moves[4], sk.moves[5] } };
                    double most = 0.0, out = 0.0;
                    for (size_t c = 0; c < 4; ++c)
                    {
                        double longest = 0.0, outward = 0.0;
                        for (size_t j = 0; j < 2; ++j)
                        {
                            const Vec3& a = own[c][j];
                            const Vec3& b = *over[c][j];
                            const double rel[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
                            longest = std::max(longest, std::sqrt(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]));
                            outward = std::max(outward, n[0] * rel[0] + n[1] * rel[1] + n[2] * rel[2]);
                        }
                        most += longest;
                        out += outward;
                    }
                    stats.deepest = std::max(stats.deepest, out - th);
                    farthest.push_back(most);
                }
                covered.push_back({ g, s, n, th, whole, std::move(farthest) });
            }
            if (stats.deepest <= kCoverThreshold)
                return {};
            // Reached: each covered place's hold, by the nearest cloth.
            struct Hold
            {
                size_t group;
                double k;
                std::array<Vec3, 6> cloth;
                Vec3 at;
            };
            std::vector<Hold> holds;
            for (const Covered& c : covered)
            {
                const double d = nearest(c.place);
                double hold = 1.0;
                for (const double most : c.farthest)
                    hold = std::min(hold, CoverFactor(d, most));
                if (hold < 1.0)
                    holds.push_back({ c.group, hold, c.cloth,
                        { c.place[0] + c.th * c.normal[0], c.place[1] + c.th * c.normal[1], c.place[2] + c.th * c.normal[2] } });
            }
            if (holds.empty())
                return {};
            // The cloth's open edges, its places welded, for the fade.
            const std::vector<size_t> cplace = Weld(pts);
            std::map<std::pair<size_t, size_t>, int> count;
            std::set<Triangle3> seen;
            for (const Triangle3& t : tris)
            {
                Triangle3 key{ cplace[t[0]], cplace[t[1]], cplace[t[2]] };
                std::sort(key.begin(), key.end());
                if (key[0] == key[1] || key[1] == key[2] || !seen.insert(key).second)
                    continue;
                count[{ key[0], key[1] }]++;
                count[{ key[1], key[2] }]++;
                count[{ key[0], key[2] }]++;
            }
            // Each open edge in the cells it touches, of those a hold's nearest edge can look in (as many rings of cells as
            // kCoverFade) and a few more each way.
            std::vector<Vec3> ats;
            for (const Hold& h : holds)
                ats.push_back(h.at);
            const CellBox ereach = Reach(ats, kCoverCells, int64_t(kCoverFade * kCoverCells) + 3);
            std::vector<std::pair<Vec3, Vec3>> segs;
            std::map<Cell, std::vector<size_t>> ecells;
            for (const auto& [e, c] : count)
                if (c == 1)
                {
                    const Vec3 &A = pts[e.first], &B = pts[e.second];
                    ForCellsBox({ std::min(A[0], B[0]), std::min(A[1], B[1]), std::min(A[2], B[2]) },
                        { std::max(A[0], B[0]), std::max(A[1], B[1]), std::max(A[2], B[2]) }, [&](const Cell& cell) { ecells[cell].push_back(segs.size()); },
                        &ereach);
                    segs.push_back({ A, B });
                }
            std::vector<size_t> estamp(segs.size(), 0);
            size_t equery = 0;
            // The distance from o to the cloth's nearest open edge, kCoverFade where none is that near.
            const auto edge = [&](const Vec3& o) {
                ++equery;
                const Cell c = CellOf(o, kCoverCells);
                bool any = false;
                double best = 0.0;
                const int64_t rings = int64_t(kCoverFade * kCoverCells) + 2;
                for (int64_t r = 0; r < rings; ++r)
                {
                    ForRing(c, r, [&](const Cell& cell) {
                        const auto it = ecells.find(cell);
                        if (it == ecells.end())
                            return;
                        for (const size_t k : it->second)
                            if (estamp[k] != equery)
                            {
                                estamp[k] = equery;
                                const double d2 = Segment2(o, segs[k].first, segs[k].second);
                                if (!any || d2 < best)
                                    best = d2;
                                any = true;
                            }
                    });
                    if (any && best <= (double(r) / kCoverCells) * (double(r) / kCoverCells))
                        break;
                }
                return any ? std::sqrt(best) : kCoverFade;
            };
            HeldMap out;
            for (const Hold& h : holds)
            {
                const double k = CoverFade(edge(h.at), h.k);
                if (k >= 1.0)
                    continue;
                stats.held++;
                stats.least = std::min(stats.least, k);
                for (const size_t i : members.at(h.group))
                    out[{ skin[i].pi, skin[i].li }][skin[i].v] = { k, h.cloth };
            }
            return out;
        }

        // The report's line for the skin held back (tnmodel.py's cover_line).
        std::string CoverLine(const CoverStats& cover)
        {
            char numbers[96];
            snprintf(numbers, sizeof numbers, "%.3f", cover.least);
            char deepest[64];
            snprintf(deepest, sizeof deepest, "%.2f", 1000.0 * cover.deepest);
            return "breast motion: the skin under the swimsuit held back at " + std::to_string(cover.held) + " of its " + std::to_string(cover.covered) +
                " places under the cloth (each keeping " + numbers + " or more of its motion relative to the cloth there), where the blends took it " +
                "through by up to " + deepest + " mm at first order";
        }

        Bytes Assemble(const Model& base, std::vector<Obj>& objs, const std::vector<Node>& nodes, const std::set<uint32_t>& keptTextures,
            const std::vector<std::pair<const char*, const Model*>>& sources, const std::vector<Part>& parts,
            const std::map<std::pair<int, size_t>, int>& halved, std::vector<std::string>& report, std::vector<UsedTexture>& used,
            const Written* written = nullptr, ChestMotion* chest = nullptr, const Shifts* fit = nullptr, bool prePass = false,
            const Hands* donor = nullptr, const std::set<MapKey>* maps = nullptr, std::map<MapKey, size_t>* drawn = nullptr,
            const Fur* fur = nullptr);

        // Why a catalog doesn't fit the character's share with its cloth's work, or empty (tnmodel.py's _share).
        std::string Share(const Bytes& cat, uint64_t catalogShare)
        {
            if (!catalogShare)
                return {};
            const uint32_t mc = PU32(cat, 20);
            const uint64_t work = mc ? ClothWork(cat, mc) : 0;
            if (cat.size() + kClothWork > catalogShare || work > kClothWork)
                return "a catalog of " + Thousands(cat.size()) + " bytes and " + Thousands(work) + " of cloth work, over a share of " +
                    Thousands(catalogShare);
            return {};
        }

        bool CarriesHeadOf(const Bytes& catalog)
        {
            for (const Command& c : DrawProgram(catalog))
                if (c.op == 0x90 && int(c.joint) == kJointHead)
                    return true;
            return false;
        }

        // The catalog with its forearms twist-skinned (its draw program's 90 18 o and 90 19 o made 91 20 o and 91 21 o),
        // where the program, walked by length through every segment, draws each twist joint rigid exactly once, in its
        // first segment, on two objects no other command names, and skins no forearm on 32 or 33; else empty
        // (tnmodel.py's twist_program and TWIST_RIGID, which say why).
        Bytes TwistProgram(const Bytes& cat)
        {
            const In in{ cat };
            if (cat.size() < 8 || memcmp(cat.data(), "CAT\0", 4) != 0)
                Fail("not a catalog");
            size_t k = in.U32(4), off = 0;
            for (;; k += 8)
            {
                if (in.U8(k) == 0)
                    Fail("the catalog has no draw program");
                if (in.U8(k + 2) == 2)
                {
                    off = in.U32(k + 4);
                    break;
                }
            }
            struct Placed
            {
                size_t off;
                int segment;
                uint32_t op, joint, object;
            };
            std::vector<Placed> commands;
            int segment = 0;
            for (; off < cat.size() && cat[off]; off += size_t(cat[off] >> 6) + 1)
            {
                const uint32_t op = cat[off];
                if (op <= 4)
                    segment = int(op);
                else if ((op == 0x90 || op == 0x91) && off + 3 <= cat.size())
                    commands.push_back({ off, segment, op, cat[off + 1], cat[off + 2] });
            }
            std::vector<size_t> rigid;
            for (size_t i = 0; i < commands.size(); ++i)
            {
                const Placed& c = commands[i];
                if (c.op == 0x90 && (c.joint == 0x18 || c.joint == 0x19))
                    rigid.push_back(i);
                if (c.op == 0x91 && (c.joint == 0x20 || c.joint == 0x21))
                    return {};
            }
            if (rigid.size() != 2 || commands[rigid[0]].joint == commands[rigid[1]].joint || commands[rigid[0]].segment != 0 ||
                commands[rigid[1]].segment != 0 || commands[rigid[0]].object == commands[rigid[1]].object)
                return {};
            for (size_t i = 0; i < commands.size(); ++i)
                if (i != rigid[0] && i != rigid[1] &&
                    (commands[i].object == commands[rigid[0]].object || commands[i].object == commands[rigid[1]].object))
                    return {};
            Bytes out = cat;
            for (const size_t i : rigid)
            {
                out[commands[i].off] = 0x91;
                out[commands[i].off + 1] = uint8_t(commands[i].joint == 0x18 ? 0x20 : 0x21);
            }
            return out;
        }

        // Whether a DOAX2 body has both forearms' geometry, the parts the twist-skinned objects then take (tnmodel.py's
        // _forearms).
        bool Forearms(const Model& body)
        {
            const std::vector<size_t> rig = RigNodes(body, body.Root(0));
            for (const int side : { 0, 1 })
            {
                const ObjectInfo& obj = body.objects.at(body.hie.at(rig.at(size_t(Side(side, kForearm)))).a);
                std::set<uint32_t> drawn;
                for (const Bytes& rec : obj.meshes)
                    if (MeshWord(rec, 12) != kMaterialUntextured)
                        drawn.insert(MeshWord(rec, 2));
                bool any = false;
                for (size_t li = 0; li < obj.decls.size(); ++li)
                    any = any || (obj.decls[li].vertices > 3 && drawn.count(uint32_t(li)));
                if (!any)
                    return false;
            }
            return true;
        }

        // tnmodel.py's _convert: with `aliases`, the twins' but the `drop` costliest (AliasPlan); `aliased` says how many
        // aliases it made; with `donor`, its hands (HandPlan) instead of DOAX2's; with material 59's `maps` (Assemble;
        // `drawn` filled with the maps drawn and their bytes), and DOAX2's `fur` (FurFor's; Assemble).
        Bytes ConvertModel(const Bytes& costume, const Bytes& catalog, const Bytes& bodyBytes, const Bytes& suitBytes, const Options& options,
            const std::map<std::pair<int, size_t>, int>& halved, std::vector<std::string>& report, std::vector<UsedTexture>& used, Bytes& catalogOut,
            bool physics, bool motion, bool aliases, size_t drop, size_t& aliased, const Hands* donor, bool chains = true,
            const std::set<MapKey>* maps = nullptr, std::map<MapKey, size_t>* drawn = nullptr, const Fur* fur = nullptr)
        {
            catalogOut.clear();
            aliased = 0;
            const Model base(costume);
            std::vector<Obj> objs;
            for (size_t k = 0; k < base.objects.size(); ++k)
                objs.emplace_back(base, k);
            std::vector<Node> nodes = base.hie;
            const Model body(bodyBytes), suit(suitBytes);
            const size_t suitRoot = options.suitRoot < 0 ? FittingRoot(body, suit) : size_t(options.suitRoot);
            if (suitRoot >= suit.hie.size())
                Fail("the swimsuit has no root " + std::to_string(suitRoot));
            const Frame frame(base, catalog);

            // The physics that moves the swimsuit's skirt or dress, if DOA4 can run it: the geometry it writes stays
            // CPU-written.
            Physics plan;
            bool planned = false;
            if (physics && options.suitCatalog)
            {
                try
                {
                    planned = PhysicsPlan(suit, *options.suitCatalog, suitRoot, body, plan, chains);
                }
                catch (const PhysicsUnsupported& e)
                {
                    report.push_back(std::string("physics left out, the skirt rigid: ") + e.what());
                }
            }

            // The breast motion: the frame's chest morph, which DOA4's spring blends, names the converted chest instead.
            ChestMotion chest;
            bool moving = false;
            if (motion)
            {
                try
                {
                    chest = ChestMotionOf(frame, catalog, body);
                    moving = true;
                }
                catch (const MotionUnsupported& e)
                {
                    report.push_back(std::string("breast motion left out, the chest rigid: ") + e.what());
                }
            }

            // What of the costume stays: a head it carries and its eyes, and with `hands` its hands' skin; every other
            // mesh is hidden, and what's hidden and not written by the CPU (cloth) shrinks to one vertex. With a catalog of
            // its own in a frame with a head of its own, the frame's physics list goes, so what its rings wrote shrinks
            // too, and with the motion what its chest morph wrote.
            std::set<uint32_t> keptObjects, handObjects;
            for (const Command& c : frame.program)
                if ((c.op == 0x90 && int(c.joint) == kJointHead) || c.joint == uint32_t(kEyeJoints[0]) || c.joint == uint32_t(kEyeJoints[1]))
                    keptObjects.insert(c.object);
            if (options.hands)
            {
                for (const int j : { 5, 11 })
                    handObjects.insert(frame.rigid.at(j));
                bool skin = false;
                for (const uint32_t o : handObjects)
                    for (const Bytes& rec : objs[o].meshes)
                        skin = skin || MeshWord(rec, 12) == kMaterialHand;
                if (!skin)
                    Fail("the costume's hands have no skin (material 32) to keep");
            }
            std::set<std::pair<uint32_t, uint32_t>> shrink;
            if (planned)
            {
                // The chains' objects: each into one of the frame's objects free for it (ChainRoom), where the physics
                // code draws it at its chain's anchor, and those it has no room for after the frame's, each with a root
                // node of its own, as tin03's chain objects are (Obj(k)); else the chains go. A frame that carries its
                // head keeps its list, which may draw any object its program doesn't name: none is free (tnmodel.py's
                // _convert).
                if (!plan.chains.empty())
                {
                    std::string why;
                    if (plan.chainObjects.size() > kChainDraws)
                        why = "they write " + std::to_string(plan.chainObjects.size()) + " objects, over the " + std::to_string(kChainDraws) + " a fit draws";
                    else if (objs.size() + plan.chainObjects.size() > kObjectWord + 1)
                        why = std::to_string(objs.size()) + " objects and " + std::to_string(plan.chainObjects.size()) + " more, past an object word's " +
                            std::to_string(kObjectWord);
                    else
                    {
                        std::set<uint32_t> stays = keptObjects;
                        stays.insert(handObjects.begin(), handObjects.end());
                        if (donor)
                            for (const Hands::Object& o : donor->objects)
                                stays.insert(o.frameObject);
                        const std::vector<uint32_t> free = CarriesHeadOf(catalog) ? std::vector<uint32_t>() : ChainRoom(base, frame, catalog, stays, !plan.cloth);
                        size_t k = 0;
                        for (const auto& [o, joint] : plan.chainObjects)
                        {
                            if (k < free.size())
                                plan.chainTargets[o] = free[k];
                            else
                            {
                                plan.chainTargets[o] = uint32_t(objs.size());
                                objs.emplace_back(objs.size());
                                Node node;
                                node.m = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
                                node.a = plan.chainTargets[o];
                                node.parent = -1;
                                nodes.push_back(node);
                                ++plan.appended;
                            }
                            ++k;
                        }
                    }
                    if (!why.empty())
                        plan.DropChains(why);
                }
                if (plan.rings.empty() && !plan.cloth && plan.chains.empty())
                {
                    const std::vector<std::string> lines = ChainsLines(plan);
                    report.insert(report.end(), lines.begin(), lines.end());
                    planned = false;
                }
            }
            if ((planned || moving) && !CarriesHeadOf(catalog))
            {
                std::set<std::pair<uint32_t, uint32_t>> also;
                if (moving)
                    for (const uint32_t g : chest.geometries)
                        also.insert({ chest.object, g });
                shrink = FrameShrinkable(catalog, !(planned && plan.cloth), also);
            }
            const std::set<uint32_t> keptTextures = Hide(
                objs, [&](uint32_t k, const Bytes& rec) { return keptObjects.count(k) || (handObjects.count(k) && MeshWord(rec, 12) == kMaterialHand); },
                shrink);
            // The frame's objects whose own meshes aren't all hidden (a kept mesh, or the donor's hands).
            std::set<uint32_t> shown;
            for (size_t k = 0; k < base.objects.size(); ++k)
            {
                bool keep = keptObjects.count(uint32_t(k)) != 0;
                if (!keep && handObjects.count(uint32_t(k)))
                    for (const Bytes& rec : base.objects[k].meshes)
                        keep = keep || MeshWord(rec, 12) == kMaterialHand;
                if (keep)
                    shown.insert(uint32_t(k));
            }
            if (donor)
                for (const Hands::Object& o : donor->objects)
                    shown.insert(o.frameObject);

            // Where each part goes (tnmodel.py's convert says why): the costume's object for the joints its vertices
            // move with, weighted in its joint set's order; when none has them, the joint with the least of the part's
            // weight goes to the part's own, until one does.
            std::vector<Part> parts;
            Moves moves;
            for (const auto& [label, m, root] : { std::tuple<const char*, const Model*, size_t>{ "body", &body, body.Root(0) },
                     { "suit", &suit, suitRoot } })
            {
                std::vector<size_t> rig, extras;
                if (m == &suit)
                    FitRig(*m, root, body, rig, extras);
                else
                    rig = RigNodes(*m, root);
                std::map<size_t, int> roleOf;
                std::map<uint32_t, size_t> nodeOfObj;
                for (size_t k = 0; k < rig.size(); ++k)
                {
                    roleOf[rig[k]] = int(k);
                    nodeOfObj[m->hie[rig[k]].a] = rig[k]; // the last node carrying an object, as the Python's dict keeps
                }
                const std::vector<Matrix> wx = m->World();
                const std::array<Vec3, kRoles> off = RigOffsets(wx, rig, frame.at);
                if (m == &suit)
                {
                    // Where the fit's pelvis, chest and spine are, relative to DOA4's pelvis and chest joints, as the parts
                    // on them move: the physics' places in their joints' spaces move the same.
                    for (const auto& [move, role, joint] : { std::tuple<Vec3*, int, int>{ &moves.pelvis, kPelvis, kJointPelvis },
                             { &moves.chest, kChest, kJointChest }, { &moves.spine, kSpine2, kJointPelvis }, { &moves.head, kHead, kJointHead } })
                        for (size_t k = 0; k < 3; ++k)
                            (*move)[k] = wx[rig[size_t(role)]][12 + k] + off[size_t(role)][k] - frame.at.at(joint)[k];
                }
                for (const size_t n : rig)
                {
                    if (m->hie[n].a >= m->objects.size())
                        Fail(std::string(label) + " node " + std::to_string(n) + " carries an object the model doesn't have");
                    Part part{ label, strcmp(label, "suit") == 0, m, n, roleOf[n], &m->objects[m->hie[n].a], {}, {}, wx[n], {}, 0, 0, {}, {} };
                    const ObjectInfo& obj = *part.obj;
                    const int role = part.role;
                    for (const Bytes& rec : obj.meshes)
                        if (MeshWord(rec, 12) != kMaterialUntextured)
                            part.byDecl[MeshWord(rec, 2)].push_back(&rec);
                    for (size_t li = 0; li < obj.decls.size(); ++li)
                        if (obj.decls[li].vertices > 3 && part.byDecl.count(uint32_t(li)))
                            part.decls.push_back(li);
                    if (part.decls.empty() || ((options.hands || donor) && IsHand(role)))
                        continue;
                    std::vector<int> roles;
                    for (const uint32_t q : obj.palette)
                    {
                        const auto it = nodeOfObj.find(q);
                        if (it == nodeOfObj.end())
                            Fail(std::string(label) + " node " + std::to_string(n) + "'s palette names an object outside its rig");
                        roles.push_back(roleOf[it->second]);
                    }
                    if (roles.empty())
                        roles = { role };
                    const int own = Roles()[size_t(role)].joints[0].first;
                    if (IsTwist(role) && frame.skinned.count(TwistSkin(own)))
                    {
                        // The elbow end moves as the forearm's joint, the wrist end as the hand's.
                        const int side = SideOf(role);
                        part.target = frame.skinned.at(TwistSkin(own));
                        part.joint = own;
                        const Vec3& elbow = off[size_t(Side(side, kForearm))];
                        const Vec3& wrist = off[size_t(Side(side, kHand))];
                        for (const int r : roles)
                        {
                            const int kind = SideOf(r) == side ? SideRoleOf(r) : -1;
                            const double a = kind == kHand ? 1.0 : kind == kUpperArm ? 0.0 : 0.5, b = kind == kHand ? 0.0 : kind == kUpperArm ? 1.0 : 0.5;
                            if (kind != kHand && kind != kUpperArm && kind != kForearm)
                                Fail(std::string(label) + " node " + std::to_string(n) + ": a twist palette with a " + RoleName(r));
                            std::vector<std::pair<size_t, double>> slot;
                            if (a != 0.0)
                                slot.push_back({ 0, a });
                            if (b != 0.0)
                                slot.push_back({ 1, b });
                            part.slots.push_back(std::move(slot));
                            Vec3 o;
                            for (size_t k = 0; k < 3; ++k)
                                o[k] = elbow[k] * a + wrist[k] * b;
                            part.offs.push_back(o);
                        }
                    }
                    else
                    {
                        if (IsTwist(role))
                            roles = { role };
                        std::map<int, double> totals;
                        for (const size_t li : part.decls)
                        {
                            const DeclInfo& d = obj.decls[li];
                            const Element* blend = nullptr;
                            for (const Element& e : d.elements)
                                if (!blend && e.stream == 0 && e.usage == kBlendWeight && e.index == 0)
                                    blend = &e;
                            const Bytes srcBytes = m->DeclVbs(d)[0];
                            const In src{ srcBytes };
                            const uint32_t st = Stride(d.elements, 0);
                            for (uint32_t v = 0; v < d.vertices; ++v)
                            {
                                const std::vector<double> w = roles.size() > 1 && blend ? Decode(blend->type, src, size_t(v) * st + blend->offset) : std::vector<double>{ 1.0 };
                                for (size_t j = 0; j < std::min(roles.size(), w.size()); ++j)
                                    for (const auto& [jt, share] : Roles()[size_t(roles[j])].joints)
                                        totals[jt] += w[j] * share;
                            }
                        }
                        std::set<int> needSet;
                        for (const int r : roles)
                            for (const auto& [jt, share] : Roles()[size_t(r)].joints)
                                needSet.insert(jt);
                        std::vector<int> need(needSet.begin(), needSet.end());
                        while (!frame.Target(need, part.target, part.joint))
                        {
                            int least = -1;
                            double leastTotal = 0;
                            for (const int q : need)
                            {
                                if (q == own)
                                    continue;
                                const auto t = totals.find(q);
                                const double total = t == totals.end() ? 0.0 : t->second;
                                if (least < 0 || total < leastTotal)
                                    least = q, leastTotal = total;
                            }
                            if (least < 0)
                                Fail(std::string(label) + " node " + std::to_string(n) + ": the costume draws nothing for joint " + std::to_string(own));
                            part.folded.insert(least);
                            needSet.erase(least);
                            needSet.insert(own);
                            need.assign(needSet.begin(), needSet.end());
                        }
                        const int order[2] = { part.joint, Parent(part.joint) };
                        for (const int r : roles)
                        {
                            std::vector<std::pair<size_t, double>> slot;
                            for (const auto& [jt, share] : Roles()[size_t(r)].joints)
                            {
                                const int q = part.folded.count(jt) ? own : jt;
                                slot.push_back({ q == order[0] ? 0 : 1, share });
                            }
                            part.slots.push_back(std::move(slot));
                            part.offs.push_back(off[size_t(OffsetRole(r, part.joint, frame))]);
                        }
                    }
                    const auto rigid = frame.rigid.find(part.joint);
                    part.count = rigid != frame.rigid.end() && rigid->second == part.target ? 0 : std::max(WeightCount(base.objects[part.target]), 2u);
                    part.origin = frame.at.at(part.joint);
                    parts.push_back(std::move(part));
                }
                // A fit's extra nodes (FitRig): those whose objects the swimsuit's rings or sheets write go rigid into their
                // role's joint's object, moved by the role's offset; the others draw objects the chains move, or their
                // copies, which their nodes' places put elsewhere than DOAX2 draws them: left out (tnmodel.py's _convert).
                const std::set<int64_t> writes = extras.empty() ? std::set<int64_t>{} : SuitWrites(options.suitCatalog);
                for (const size_t n : extras)
                {
                    const int role = ExtraRole(*m, n, rig);
                    const uint32_t o = m->hie[n].a;
                    if (o >= m->objects.size())
                        Fail(std::string(label) + " node " + std::to_string(n) + " carries an object the model doesn't have");
                    Part part{ label, strcmp(label, "suit") == 0, m, n, role, &m->objects[o], {}, {}, wx[n], {}, 0, 0, {}, {} };
                    const ObjectInfo& obj = *part.obj;
                    for (const Bytes& rec : obj.meshes)
                        if (MeshWord(rec, 12) != kMaterialUntextured)
                            part.byDecl[MeshWord(rec, 2)].push_back(&rec);
                    for (size_t li = 0; li < obj.decls.size(); ++li)
                        if (obj.decls[li].vertices > 3 && part.byDecl.count(uint32_t(li)))
                            part.decls.push_back(li);
                    if (part.decls.empty())
                        continue;
                    if (!writes.count(int64_t(o)))
                    {
                        report.push_back(std::string(label) + " node " + std::to_string(n) + " (extra, on the " + RoleName(role) + "): left out, its object " +
                            std::to_string(o) + " written by none of the swimsuit's rings and sheets");
                        continue;
                    }
                    if (!obj.palette.empty())
                    {
                        report.push_back(std::string(label) + " node " + std::to_string(n) + " (extra, on the " + RoleName(role) + "): left out, its object " +
                            std::to_string(o) + " skinned");
                        continue;
                    }
                    const int own = Roles()[size_t(role)].joints[0].first;
                    if (!frame.Target({ own }, part.target, part.joint))
                        Fail(std::string(label) + " node " + std::to_string(n) + ": the costume draws nothing for joint " + std::to_string(own));
                    part.slots = { { { 0, 1.0 } } };
                    part.offs = { off[size_t(role)] };
                    const auto rigid = frame.rigid.find(part.joint);
                    part.count = rigid != frame.rigid.end() && rigid->second == part.target ? 0 : std::max(WeightCount(base.objects[part.target]), 2u);
                    part.origin = frame.at.at(part.joint);
                    parts.push_back(std::move(part));
                }
            }
            // The chains' objects, each whole into its frame object (ChainRoom's, or one appended after the frame's
            // objects): as it is, relative to its chain's anchor, rigid; the geometries the chains write CPU-written
            // (tnmodel.py's _convert).
            if (planned && !plan.chains.empty())
            {
                Matrix ident{};
                ident[0] = ident[5] = ident[10] = ident[15] = 1.0;
                for (const auto& [o, joint] : plan.chainObjects)
                {
                    Part part{ "suit", 1, &suit, kChainKey + o, kRoleChain, &suit.objects[o], {}, {}, ident, { Vec3{} }, plan.chainTargets.at(o), joint,
                        { { { 0, 1.0 } } }, {} };
                    for (const Bytes& rec : part.obj->meshes)
                        if (MeshWord(rec, 12) != kMaterialUntextured)
                            part.byDecl[MeshWord(rec, 2)].push_back(&rec);
                    for (const auto& [n, li] : plan.written)
                        if (n == kChainKey + o)
                            part.byDecl[uint32_t(li)];
                    for (const auto& [li, recs] : part.byDecl)
                        if (li < part.obj->decls.size())
                            part.decls.push_back(li);
                    part.count = 0;
                    part.origin = Vec3{};
                    parts.push_back(std::move(part));
                }
            }
            PlacedMap placed;
            AnchoredMap anchored;
            std::set<std::pair<size_t, size_t>> anchorDecls;
            for (const auto& [r, aref] : plan.anchorRefs)
                anchorDecls.insert({ aref[0], aref[1] });
            const Written written{ suitRoot, &plan.written, &placed, &anchorDecls, &anchored };
            if (moving)
            {
                // The twins the morph moves too, through aliases, then where the motion must stop: both before any geometry
                // is converted, since the window fades every listed vertex by the seams.
                if (aliases)
                    AliasPlan(chest, parts, objs, planned ? &written : nullptr, drop);
                chest.seams = SeamPoints(parts, chest.object, chest.aliased);
                // The skin under the swimsuit's cloth held back where the blends would take it through (CoverHold).
                const double scales[6] = { chest.down, chest.up, chest.sway, chest.sway, chest.sway, chest.sway };
                chest.held = CoverHold(parts, chest.object, chest.aliased, chest.seams, scales, chest.cover);
            }
            // The neck's top onto the rim DOA4's heads meet (NeckFit).
            std::string neckLine;
            const Shifts fit = NeckFit(frame, base, parts, neckLine);
            // A fallback converts again without what couldn't be taken, its report after why.
            const auto again = [&](const std::string& why, bool withPhysics, bool withMotion, bool withAliases, bool withChains) {
                std::vector<std::string> lines;
                used.clear();
                if (drawn)
                    drawn->clear();
                Bytes model = ConvertModel(costume, catalog, bodyBytes, suitBytes, options, halved, lines, used, catalogOut, withPhysics, withMotion,
                    withAliases, drop, aliased, donor, withChains, maps, drawn, fur);
                report = { why };
                report.insert(report.end(), lines.begin(), lines.end());
                return model;
            };
            Bytes out;
            try
            {
                out = Assemble(base, objs, nodes, keptTextures, { { "body", &body }, { "suit", &suit } }, parts, halved, report, used,
                    planned ? &written : nullptr, moving ? &chest : nullptr, &fit, true, donor, maps, drawn, fur);
            }
            catch (const MotionUnsupported& e)
            {
                return again(std::string("breast motion left out, the chest rigid: ") + e.what(), physics, false, aliases, chains);
            }
            report.push_back(fit.empty() ? "neck: as converted: " + neckLine : neckLine);
            catalogOut.clear();
            if (planned)
            {
                try
                {
                    std::set<std::pair<size_t, size_t>> placedDecls, placedPlain, writtenPlain;
                    std::set<uint32_t> targets, chainTargets;
                    bool rigid = true;
                    for (const auto& [key, p] : placed)
                    {
                        placedDecls.insert(key);
                        if (key.first < kChainKey)
                            placedPlain.insert(key);
                        targets.insert(p.object);
                        rigid = rigid && (p.joint == kJointPelvis || p.joint == kJointChest) && !p.count;
                    }
                    for (const auto& key : plan.written)
                        if (key.first < kChainKey)
                            writtenPlain.insert(key);
                    for (const auto& [o, t] : plan.chainTargets)
                        chainTargets.insert(t);
                    if (placedPlain != writtenPlain || !rigid)
                        Unsupported("the written geometry isn't on the frame's pelvis or chest, rigid");
                    if (placedDecls != plan.written)
                        NoChains("the geometry the chains write isn't all placed");
                    for (const uint32_t target : targets)
                        if (objs[target].decls.size() > kObjectStreams)
                        {
                            const std::string why = std::to_string(objs[target].decls.size()) + " geometries in object " + std::to_string(target) +
                                ", over " + std::to_string(kObjectStreams);
                            if (chainTargets.count(target))
                                NoChains(why);
                            Unsupported(why);
                        }
                    Bytes cat = PhysicsCatalog(catalog, CarriesHeadOf(catalog), options.headRings, suit, *options.suitCatalog, suitRoot, plan, placed, moves,
                        shown, options.headChains, &anchored, options.headPieces);
                    if (const std::string why = Share(cat, options.catalogShare); !why.empty())
                    {
                        if (!plan.chains.empty())
                            NoChains(why);
                        Unsupported(why);
                    }
                    catalogOut = std::move(cat);
                }
                catch (const ChainsUnsupported& e)
                {
                    return again(std::string("chains left out: ") + e.what(), physics, motion, aliases, false);
                }
                catch (const PhysicsUnsupported& e)
                {
                    return again(std::string("physics left out, the skirt rigid: ") + e.what(), false, motion, aliases, chains);
                }
                // The rings in the slot, the head's with them: past its array (the room of no swinging piece, Milestone 27).
                const int64_t inSlot = int64_t(plan.rings.size()) + options.headRings;
                report.push_back("physics: " + std::to_string(plan.rings.size()) + " ring(s), " + std::to_string(plan.cloth ? plan.sheets.size() : 0) +
                    " cloth sheet(s), writing " + WrittenText(plan, suitRoot) + "; the catalog " + Thousands(catalogOut.size()) + " bytes" +
                    (plan.copiesLeftOut ? "; " + std::to_string(plan.copiesLeftOut) +
                                              " of the frame's vertex copies (type 250) between objects it hides left out, for room"
                                        : std::string()) +
                    (plan.frameChainsLeftOut ? "; " + std::to_string(plan.frameChainsLeftOut) +
                                                   " of the frame's chains (type 1), which move only what it hides, left out for room"
                                             : std::string()) +
                    (plan.mergedFrom ? "; DOAX2's " + std::to_string(plan.mergedFrom) + " side by side in " + std::to_string(plan.rings.size()) +
                                           ", for the slot's room beside the head's " + std::to_string(options.headRings)
                                     : std::string()) +
                    (inSlot > int64_t(kRingSlots) ? "; " + std::to_string(inSlot) + " rings in the slot" +
                                                        (options.headRings ? " with the head's " + std::to_string(options.headRings) : std::string()) +
                                                        ", " + std::to_string(inSlot - int64_t(kRingSlots)) + " past its array of " +
                                                        std::to_string(kRingSlots) + " (no list that can share it has a swinging piece)"
                                                  : std::string()));
                if (!plan.chains.empty())
                {
                    std::string objects, targets;
                    for (const auto& [o, joint] : plan.chainObjects)
                    {
                        objects += (objects.empty() ? "" : ", ") + std::to_string(o);
                        targets += (targets.empty() ? "" : ", ") + std::to_string(plan.chainTargets.at(o));
                    }
                    report.push_back("chains: " + std::to_string(plan.chains.size()) + " (" + std::to_string(plan.chainNodes) + " nodes) writing DOAX2's objects [" +
                        objects + "] into the frame's [" + targets + "], drawn at their anchors" +
                        (plan.anchors.empty() ? std::string() : "; " + std::to_string(plan.anchors.size()) + " anchor(s) from vertices, " +
                            (!plan.live ? std::string("baked") : plan.live == plan.anchors.size() ? std::string("live on the chest's") :
                                std::to_string(plan.live) + " live on the chest's, " + std::to_string(plan.anchors.size() - plan.live) + " baked")) +
                        (plan.appended ? "; " + std::to_string(plan.appended) + " of those objects after the frame's " + std::to_string(base.objects.size()) :
                                         std::string()) +
                        (plan.frameChains ? "; beside " + std::to_string(plan.frameChains) + " of the frame's own" : std::string()));
                }
                const std::vector<std::string> lines = ChainsLines(plan);
                report.insert(report.end(), lines.begin(), lines.end());
            }
            if (moving)
            {
                Bytes withMotion;
                try
                {
                    if (objs[chest.object].decls.size() > kObjectStreams)
                        NoMotion(std::to_string(objs[chest.object].decls.size()) + " geometries in the chest's object, over " +
                            std::to_string(kObjectStreams));
                    Bytes frameCat = catalogOut;
                    if (!planned)
                    {
                        // The frame's catalog, its physics list gone in a frame with a head model (it moved only the
                        // frame's hidden geometry, which shrinks), as with the swimsuit's physics.
                        frameCat = catalog;
                        if (!CarriesHeadOf(catalog))
                            SetU32(frameCat, 8, 0);
                    }
                    withMotion = MotionCatalog(frameCat, chest);
                    if (const std::string why = Share(withMotion, options.catalogShare); !why.empty())
                    {
                        // The chains go before the aliases and the motion.
                        if (planned && !plan.chains.empty())
                            return again("chains left out: " + why, physics, motion, aliases, false);
                        // The aliases' entries go before the motion: without them, the window holds the twins' seams.
                        if (!chest.twins.empty())
                            return again("breast motion: no aliases, the window holding the twins' seams: " + why, physics, motion, false, chains);
                        NoMotion(why);
                    }
                }
                catch (const MotionUnsupported& e)
                {
                    return again(std::string("breast motion left out, the chest rigid: ") + e.what(), physics, false, aliases, chains);
                }
                catalogOut = std::move(withMotion);
                report.insert(report.end(), chest.refused.begin(), chest.refused.end());
                std::string geometries;
                for (const uint32_t li : chest.written)
                    geometries += (geometries.empty() ? "" : ", ") + std::to_string(li);
                const std::string scale = Scales(chest);
                if (!chest.twins.empty())
                {
                    size_t through = 0;
                    std::string twins;
                    for (const Twin& twin : chest.twins)
                    {
                        through += twin.listed.size();
                        twins += (twins.empty() ? "object " : ", object ") + std::to_string(twin.object) + "'s geometry " + std::to_string(twin.local) + ": " +
                            std::to_string(twin.listed.size());
                    }
                    report.push_back("breast motion: " + std::to_string(chest.entries.size()) + " vertices, " + std::to_string(chest.entries.size() - through) +
                        " of the chest's object (geometries [" + geometries + "]) and " + std::to_string(through) + " of its twins' through " +
                        std::to_string(chest.twins.size()) + " alias(es) (" + twins + "), " + scale + "; the catalog " +
                        Thousands(catalogOut.size()) + " bytes");
                    aliased = chest.twins.size();
                }
                else
                    report.push_back("breast motion: " + std::to_string(chest.entries.size()) + " vertices of the chest's object (geometries [" +
                        geometries + "]), " + scale + "; the catalog " + Thousands(catalogOut.size()) + " bytes");
                if (!chest.held.empty())
                    report.push_back(CoverLine(chest.cover));
            }
            return out;
        }

        // The model: the frame's objects (hidden but for what's kept, with `keptTextures`) with the parts added, each
        // geometry's vertices moved by its shifts in `fit` (NeckFit), and the textures they draw from their sources, those
        // `halved` halved (tnmodel.py's assemble). With `prePass`, a mesh drawn late is also drawn in the pass before the
        // late one with its depth writes off where DOAX2's own record for it asks for that (its info record's +16; the
        // object's info word 8 then set). A material-59 mesh whose map can be drawn (PatternMap) is drawn with it (material
        // 60) where `maps` has the map, or `maps` is null; the maps drawn go into `drawn` (key: the map's bytes), and the
        // other material-59 meshes are drawn as 52 with the map's mean (Highlight). With `fur` (FurFor's, a fur swimsuit's),
        // the swimsuit's material-59 meshes are drawn as material 60 with a black 1x1 fourth stage and word 1 = 1, and every
        // other DOAX2 mesh's word 1 is 0; that's 0 on every DOAX2 mesh without, or DOAX2's own where `fur` keeps it.
        Bytes Assemble(const Model& base, std::vector<Obj>& objs, const std::vector<Node>& nodes, const std::set<uint32_t>& keptTextures,
            const std::vector<std::pair<const char*, const Model*>>& sources, const std::vector<Part>& parts,
            const std::map<std::pair<int, size_t>, int>& halved, std::vector<std::string>& report, std::vector<UsedTexture>& used,
            const Written* written, ChestMotion* chest, const Shifts* fit, bool prePass, const Hands* donor, const std::set<MapKey>* maps,
            std::map<MapKey, size_t>* drawn, const Fur* fur)
        {
            const bool furred = fur && fur->mm;
            const bool keepWord1 = fur && fur->keepWord1;
            // Material 59's meshes, before the textures (which keep the maps drawn): each one's highlight colour or why it
            // has none, and the map it's drawn with or why it isn't (by part, geometry and the mesh's place among the
            // geometry's). A fur swimsuit's are none of these: they're drawn with the black 1x1.
            struct Pattern
            {
                bool coloured = false;
                std::array<double, 3> colour{};
                std::string why;
                bool mapped = false;
                uint32_t map = 0;
                std::string unmapped;
            };
            std::map<int, Highlights> highlights;
            std::map<std::tuple<size_t, size_t, size_t>, Pattern> pattern;
            std::map<int, std::vector<Texture>> regions;
            std::set<std::pair<size_t, size_t>> uv1Place; // the geometries whose UV set 3 goes in UV set 1's place
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                if (furred && strcmp(p.label, "suit") == 0)
                    continue;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    const std::vector<const Bytes*>& recs = p.byDecl.at(uint32_t(li));
                    if (std::none_of(recs.begin(), recs.end(), [](const Bytes* rec) { return MeshWord(*rec, 12) == kMaterialPattern; }))
                        continue;
                    if (!regions.count(p.source))
                        regions[p.source] = TextureRegions(*p.m);
                    const std::vector<Texture>& texs = regions.at(p.source);
                    const bool free = std::all_of(recs.begin(), recs.end(), [&](const Bytes* rec) { return SecondStageFree(*rec, texs); });
                    for (size_t k = 0; k < recs.size(); ++k)
                    {
                        if (MeshWord(*recs[k], 12) != kMaterialPattern)
                            continue;
                        Pattern& pat = pattern[{ pi, li, k }];
                        pat.coloured = Highlight(*p.m, d, *recs[k], highlights.try_emplace(p.source, *p.m).first->second, pat.colour, pat.why);
                        bool route = false;
                        if (pat.coloured)
                        {
                            pat.mapped = PatternMap(*p.m, d, *recs[k], free, pat.map, route, pat.unmapped);
                            if (pat.mapped && maps && !maps->count({ p.source, size_t(pat.map) }))
                            {
                                pat.mapped = false;
                                pat.unmapped = "its map left out for the budget";
                            }
                        }
                        if (pat.mapped && route)
                            uv1Place.insert({ pi, li });
                    }
                }
            }
            // Textures: the frame's that are still drawn, then those of the sources' that the parts draw, with DOA4's
            // headers (the frame's others keep their headers, pointing at the first kept one's data).
            Bytes data;
            std::vector<Bytes> texHeaders;
            const std::vector<Texture> old = TextureRegions(base);
            std::map<size_t, std::vector<uint32_t>> placed;
            for (size_t t = 0; t < old.size(); ++t)
                if (keptTextures.count(uint32_t(t)))
                    placed[t] = PlaceTexture(data, old[t]);
            uint32_t fallback = 0;
            if (!placed.empty())
            {
                fallback = UINT32_MAX;
                for (const auto& [t, f] : placed)
                    fallback = std::min(fallback, f[1] & 0xFFFFF000);
            }
            for (size_t t = 0; t < old.size(); ++t)
            {
                std::vector<uint32_t> f = old[t].fetch;
                if (const auto it = placed.find(t); it != placed.end())
                    f = it->second;
                else
                {
                    f[1] = (f[1] & 0xFFF) | fallback;
                    f[5] &= 0xFFF;
                }
                const Resource& r = base.tex[t];
                Bytes h = base.in.Slice(r.offset, r.offset + r.size - 24);
                for (const uint32_t v : f)
                    PutU32(h, v);
                texHeaders.push_back(std::move(h));
            }
            if (donor)
            {
                // The donor's hand skin: its textures (DOA4's own, with their headers), then its geometry, meshes and info
                // records in the frame's hand objects, after their own geometries (the hand poses' blocks name them there).
                const std::vector<Texture> regions = TextureRegions(*donor->model);
                std::map<uint32_t, uint32_t> donorIndex;
                for (const uint32_t t : donor->textures)
                {
                    if (t >= regions.size() || t >= donor->model->tex.size())
                        Fail("a donor's mesh names a texture its model doesn't have");
                    donorIndex[t] = uint32_t(texHeaders.size());
                    const Resource& r = donor->model->tex[t];
                    Bytes h = donor->model->in.Slice(r.offset, r.offset + r.size - 24);
                    for (const uint32_t v : PlaceTexture(data, regions[t]))
                        PutU32(h, v);
                    texHeaders.push_back(std::move(h));
                }
                for (const Hands::Object& o : donor->objects)
                {
                    Obj& tobj = objs.at(o.frameObject);
                    tobj.changed = true;
                    const uint32_t first = uint32_t(tobj.decls.size());
                    uint32_t least = UINT32_MAX;
                    for (const Hands::Mesh& m : o.meshes)
                        least = std::min(least, m.decl);
                    if (first != least)
                        Fail("the hand object's geometries changed before the donor's");
                    for (const Decl& d : o.decls)
                        tobj.decls.push_back(d);
                    for (const Hands::Mesh& m : o.meshes)
                    {
                        if (m.decl < first || m.decl >= tobj.decls.size())
                            Fail("a donor's mesh names a geometry it didn't bring");
                        Bytes r = m.rec;
                        SetU32(r, 0, uint32_t(tobj.meshes.size()));
                        SetU32(r, 8, m.decl);
                        for (const auto& [s, ti] : MeshTextures(r))
                            if (ti != 0xFFFFFFFF)
                                SetU32(r, s + 8, donorIndex.at(ti));
                        Bytes n = m.info;
                        SetU32(n, 0, uint32_t(tobj.meshes.size()));
                        tobj.info.push_back(std::move(n));
                        tobj.meshes.push_back(std::move(r));
                    }
                }
            }
            std::map<std::pair<int, size_t>, uint32_t> newIndex;
            std::set<MapKey> mapped;
            std::map<MapKey, size_t> mapBytes;
            for (int label = 0; label < int(sources.size()); ++label)
            {
                const char* name = sources[size_t(label)].first;
                std::set<uint32_t> usedHere;
                for (size_t pi = 0; pi < parts.size(); ++pi)
                {
                    const Part& p = parts[pi];
                    if (p.source == label)
                        for (const size_t li : p.decls)
                        {
                            const std::vector<const Bytes*>& recs = p.byDecl.at(uint32_t(li));
                            for (size_t k = 0; k < recs.size(); ++k)
                            {
                                const Bytes* rec = recs[k];
                                auto stages = MeshTextures(*rec);
                                if (MeshWord(*rec, 12) == kMaterialPattern && stages.size() > 3)
                                    stages.resize(3);
                                for (const auto& [s, ti] : stages)
                                    if (ti != 0xFFFFFFFF)
                                        usedHere.insert(ti);
                                if (const auto it = pattern.find({ pi, li, k }); it != pattern.end() && it->second.mapped)
                                {
                                    usedHere.insert(it->second.map);
                                    mapped.insert({ label, size_t(it->second.map) });
                                }
                            }
                        }
                }
                std::vector<Texture> textures = TextureRegions(*sources[size_t(label)].second);
                for (size_t t = 0; t < textures.size(); ++t)
                {
                    if (!usedHere.count(uint32_t(t)))
                        continue;
                    Texture& tex = textures[t];
                    const auto times = halved.find({ label, t });
                    if (times != halved.end())
                    {
                        for (int k = 0; k < times->second; ++k)
                            Halve(tex);
                        report.push_back(std::string(name) + " texture " + std::to_string(t) + " halved " + std::to_string(times->second) +
                            " time(s), to fit the budget");
                    }
                    used.push_back({ { label, t }, tex.base.size() + tex.mips.size(), Halvable(tex) });
                    if (mapped.count({ label, t }))
                        mapBytes[{ label, t }] = tex.base.size() + tex.mips.size();
                    newIndex[{ label, t }] = uint32_t(texHeaders.size());
                    Bytes h;
                    for (const uint32_t v : { 0x00030001u, 0u, 0xFFFF0000u, 0xFFFF0000u })
                        PutU32(h, v);
                    for (const uint32_t v : PlaceTexture(data, tex))
                        PutU32(h, v);
                    texHeaders.push_back(std::move(h));
                }
            }
            if (drawn)
                for (const auto& [key, bytes] : mapBytes)
                    (*drawn)[key] = bytes;
            // A fur swimsuit's black 1x1, after every other texture: its material-59 meshes' fourth stage.
            uint32_t black = 0;
            bool anyFurred = false;
            if (furred)
                for (const Part& p : parts)
                    if (strcmp(p.label, "suit") == 0)
                        for (const size_t li : p.decls)
                            for (const Bytes* rec : p.byDecl.at(uint32_t(li)))
                                anyFurred = anyFurred || MeshWord(*rec, 12) == kMaterialPattern;
            if (anyFurred)
            {
                black = uint32_t(texHeaders.size());
                Texture t;
                t.fetch.assign(std::begin(kBlackFetch), std::end(kBlackFetch));
                t.base.assign(kBlackSize, 0);
                for (size_t k = 4; k < 8; ++k)
                    t.base[k] = 0xFF;
                Bytes h;
                for (const uint32_t v : { 0x00030001u, 0u, 0xFFFF0000u, 0xFFFF0000u })
                    PutU32(h, v);
                for (const uint32_t v : PlaceTexture(data, t))
                    PutU32(h, v);
                texHeaders.push_back(std::move(h));
            }

            // Material 59's meshes: all, given their map's colour, black, drawn with their map; why the others aren't. A fur
            // swimsuit's furred, and the DOAX2 meshes whose word 1 is cleared.
            std::array<uint32_t, 4> lit{};
            std::map<std::string, uint32_t> unmappedWhy;
            std::array<uint32_t, 2> furs{};
            for (size_t pi = 0; pi < parts.size(); ++pi)
            {
                const Part& p = parts[pi];
                Obj& tobj = objs.at(p.target);
                tobj.changed = true;
                const uint32_t count = p.count;
                const int label = p.source;
                for (const size_t li : p.decls)
                {
                    const DeclInfo& d = p.obj->decls[li];
                    std::vector<Vec3> pts;
                    const std::vector<Vec3>* shift = nullptr;
                    if (fit)
                        if (const auto it = fit->find({ pi, li }); it != fit->end())
                            shift = &it->second;
                    const Element* uv3 = nullptr;
                    if (uv1Place.count({ pi, li }))
                        for (const Element& e : d.elements)
                            if (!uv3 && e.stream == 0 && e.usage == kTexCoord && e.index == 3)
                                uv3 = &e;
                    Decl nd = ConvertDecl(*p.m, d, p.at, p.origin, p.offs, p.slots, count, pts, shift, uv3);
                    const uint32_t local = uint32_t(tobj.decls.size());
                    // The geometries made of this one, from `local` on: each with its points and, for each of its meshes,
                    // its strips in its own numbering, or the geometry whole (each mesh's own strips).
                    struct Piece
                    {
                        Decl decl;
                        std::vector<Vec3> points;
                        std::vector<Strips> strips;
                        bool whole = true;
                    };
                    std::vector<Piece> pieces;
                    std::string cut;
                    if (written && strcmp(p.label, "suit") == 0 && written->decls->count({ p.node, li }))
                    {
                        // Written by the physics: CPU-written, three copies of its vertices, as DOA4's own cloth.
                        nd.words[8] = 1;
                        nd.vbs = { nd.vbs[0], nd.vbs[0], nd.vbs[0] };
                        (*written->placed)[{ p.node, li }] = { p.target, local, Stride(nd.elements), Stride(d.elements, 0), d.vertices, count, p.joint };
                    }
                    else if (const std::pair<size_t, size_t> key{ pi, li };
                             chest && p.target == chest->object && d.streams.size() > kDown && ListMotion(*chest, *p.m, d, p.at, nd, pts, local, nullptr, nullptr, &key))
                    {
                        // Written by the chest morph: CPU-written, three copies of its vertices, as DOA4's own chest.
                        nd.words[8] = 1;
                        nd.vbs = { nd.vbs[0], nd.vbs[0], nd.vbs[0] };
                        chest->written.push_back(local);
                    }
                    else if (chest && chest->aliased.count({ pi, li }))
                    {
                        // A twin, cut in two (SplitTwin): its moving part CPU-written (its three copies at rest, as the
                        // draw takes buffers 1 and 2 by turns) and named by its alias, its entries for it; the rest once, as
                        // any geometry. Where nothing of it is listed, it stays whole, as any geometry.
                        const TwinSplit split = SplitTwin(*p.m, d, p.byDecl.at(uint32_t(li)), Moving(*p.m, d));
                        const std::vector<uint32_t>& moves = split.vertices[0];
                        std::vector<int64_t> place(d.vertices, -1);
                        for (size_t k = 0; k < moves.size(); ++k)
                            place[moves[k]] = int64_t(k);
                        Twin twin{ p.target, local, Stride(nd.elements), uint32_t(moves.size()), {} };
                        if (!moves.empty() && ListMotion(*chest, *p.m, d, p.at, nd, pts, local, &twin.listed, &place, &key))
                        {
                            const size_t st = twin.stride;
                            for (size_t part = 0; part < 2; ++part)
                            {
                                const std::vector<uint32_t>& vs = split.vertices[part];
                                if (vs.empty())
                                    continue;
                                std::vector<int64_t> at(d.vertices, -1);
                                for (size_t k = 0; k < vs.size(); ++k)
                                    at[vs[k]] = int64_t(k);
                                Piece piece;
                                piece.whole = false;
                                piece.decl.words = nd.words;
                                piece.decl.elements = nd.elements;
                                piece.decl.words[5] = uint32_t(vs.size());
                                Bytes vb;
                                for (const uint32_t v : vs)
                                {
                                    if ((size_t(v) + 1) * st > nd.vbs[0].size())
                                        Fail("a twin's vertex past its buffer");
                                    vb.insert(vb.end(), nd.vbs[0].begin() + ptrdiff_t(v * st), nd.vbs[0].begin() + ptrdiff_t((v + 1) * st));
                                    piece.points.push_back(pts[v]);
                                }
                                PadTo(vb, Align(vb.size(), 32));
                                if (part == 0)
                                {
                                    piece.decl.words[8] = 1;
                                    piece.decl.vbs = { vb, vb, vb };
                                    piece.decl.packed = true;
                                }
                                else
                                    piece.decl.vbs = { vb };
                                for (const auto& ms : split.meshes)
                                {
                                    Strips strips;
                                    for (const auto& s : ms[part])
                                    {
                                        std::vector<uint16_t> renumbered;
                                        for (const uint16_t v : s)
                                            renumbered.push_back(uint16_t(at[v]));
                                        strips.push_back(std::move(renumbered));
                                    }
                                    piece.strips.push_back(std::move(strips));
                                }
                                pieces.push_back(std::move(piece));
                            }
                            cut = ", for its alias: " + std::to_string(moves.size()) + " in geometry " + std::to_string(local) + " (moving, CPU-written)";
                            if (!split.vertices[1].empty())
                                cut += " and " + std::to_string(split.vertices[1].size()) + " in " + std::to_string(local + 1);
                            chest->twins.push_back(std::move(twin));
                        }
                    }
                    if (pieces.empty())
                        pieces.push_back({ std::move(nd), std::move(pts), {}, true });
                    if (written && written->anchorDecls && strcmp(p.label, "suit") == 0 && written->anchorDecls->count({ p.node, li }) && pieces.size() == 1 &&
                        pieces[0].whole)
                    {
                        // An anchor vertex's geometry (LiveAnchor): where it went, and its first copy.
                        const Decl& ad = pieces[0].decl;
                        (*written->anchored)[{ p.node, li }] = { p.target, uint32_t(local), Stride(ad.elements), ad.words[8], uint32_t(count), p.joint,
                            ad.vbs[0], ad.elements };
                    }
                    // Each mesh in its order, a copy for each piece that has triangles of it: a cut twin's rest first, then
                    // its moving part (tnmodel.py's assemble says why).
                    const std::vector<const Bytes*>& recs = p.byDecl.at(uint32_t(li));
                    for (size_t k = 0; k < recs.size(); ++k)
                    {
                        Bytes r = *recs[k];
                        const bool furMesh = furred && strcmp(p.label, "suit") == 0 && MeshWord(r, 12) == kMaterialPattern;
                        if (!keepWord1)
                        {
                            // Word 1, DOA4's shell fur (tnmodel.py's assemble): 1 on a fur swimsuit's material-59 meshes, 0
                            // on every other DOAX2 mesh.
                            if (furMesh)
                                ++furs[0];
                            else if (MeshWord(r, 1))
                                ++furs[1];
                            SetU32(r, 4, furMesh ? 1 : 0);
                        }
                        std::optional<size_t> stage3;
                        if (furMesh)
                        {
                            // As DOAX2 draws a fur swimsuit's: a black 1x1 in the map's place (no glitter), as material 60,
                            // the record's colour kept; the black's index set after the remap.
                            SetU32(r, 48, kMaterialMap);
                            SetU32(r, 24, uint32_t(kMapStages));
                            r.resize(std::min<size_t>(r.size(), size_t(MeshWord(r, 7)) + kMapStages * 64));
                            stage3 = MeshTextures(r).at(3).first;
                            SetU32(r, *stage3 + 8, 0xFFFFFFFF);
                        }
                        else if (MeshWord(r, 12) == kMaterialPattern)
                        {
                            // DOAX2's 52 with its highlight's colour in a fourth stage's texture on UV set 3: drawn with that
                            // map as material 60 where it can be (PatternMap), its record's colour kept; else as 52, its
                            // record's colour the map's mean (Highlight).
                            const Pattern& pat = pattern.at({ pi, li, k });
                            ++lit[0];
                            if (pat.mapped)
                            {
                                SetU32(r, 48, kMaterialMap);
                                SetU32(r, 24, uint32_t(kMapStages));
                                r.resize(std::min<size_t>(r.size(), size_t(MeshWord(r, 7)) + kMapStages * 64));
                                ++lit[3];
                            }
                            else
                            {
                                if (!pat.coloured)
                                    report.push_back(std::string(p.label) + " node " + std::to_string(p.node) + "'s mesh " +
                                        std::to_string(MeshWord(*recs[k], 0)) + " (material 59) keeps its record's highlight: " + pat.why);
                                else
                                {
                                    Bytes words;
                                    for (const double v : pat.colour)
                                        PutF32(words, v);
                                    std::copy(words.begin(), words.end(), r.begin() + ptrdiff_t(kHighlightAt));
                                    ++lit[1];
                                    lit[2] += pat.colour[0] == 0.0 && pat.colour[1] == 0.0 && pat.colour[2] == 0.0;
                                    ++unmappedWhy[pat.unmapped];
                                }
                                SetU32(r, 48, kMaterialSkin);
                                SetU32(r, 24, 3);
                                r.resize(std::min<size_t>(r.size(), size_t(MeshWord(r, 7)) + 3 * 64));
                            }
                        }
                        for (const auto& [s, ti] : MeshTextures(r))
                            if (ti != 0xFFFFFFFF)
                            {
                                const auto it = newIndex.find({ label, ti });
                                if (it == newIndex.end())
                                    Fail("a mesh names a texture its model doesn't have");
                                SetU32(r, s + 8, it->second);
                            }
                        if (stage3)
                            SetU32(r, *stage3 + 8, black);
                        const uint32_t start = MeshWord(r, 4), cnt = MeshWord(r, 5);
                        // DOAX2's own record for the mesh (its info record's index is the mesh's): whether it asks for the
                        // pass with the depth writes off.
                        const uint32_t own = MeshWord(*recs[k], 0);
                        const bool pre = prePass && own < p.obj->info.size() && p.obj->info[own].size() >= 20 && GetU32(p.obj->info[own], 16) != 0;
                        for (size_t g = pieces.size(); g-- > 0;)
                        {
                            Piece& piece = pieces[g];
                            std::vector<uint16_t> idx;
                            if (piece.whole)
                            {
                                if (size_t(start) + cnt > piece.decl.sourceIndices.size())
                                    Fail("a mesh's indices outside its geometry's");
                                idx = Stitch(piece.decl.sourceIndices.data() + start, cnt);
                            }
                            else
                            {
                                idx = JoinStrips(piece.strips.at(k));
                                if (idx.empty())
                                    continue;
                            }
                            Bytes pr = r;
                            SetU32(pr, 0, uint32_t(tobj.meshes.size()));
                            SetU32(pr, 8, local + uint32_t(g));
                            SetU32(pr, 16, uint32_t(piece.decl.indices.size()));
                            SetU32(pr, 20, uint32_t(idx.size()));
                            piece.decl.indices.insert(piece.decl.indices.end(), idx.begin(), idx.end());
                            std::vector<Vec3> usedPoints;
                            for (const uint16_t v : std::set<uint16_t>(idx.begin(), idx.end()))
                            {
                                if (v >= piece.points.size())
                                    Fail("a mesh's index past its geometry's vertices");
                                usedPoints.push_back(piece.points[v]);
                            }
                            tobj.info.push_back(InfoRecord(uint32_t(tobj.meshes.size()), usedPoints.empty() ? piece.points : usedPoints, pr, pre));
                            tobj.meshes.push_back(std::move(pr));
                        }
                    }
                    for (Piece& piece : pieces)
                    {
                        piece.decl.ib.clear();
                        for (const uint16_t v : piece.decl.indices)
                            PutU16(piece.decl.ib, v);
                        PadTo(piece.decl.ib, Align(piece.decl.ib.size(), 16));
                        piece.decl.words[3] = uint32_t(piece.decl.indices.size());
                        tobj.decls.push_back(std::move(piece.decl));
                    }
                    std::string folded;
                    for (const int q : p.folded)
                        folded += (folded.empty() ? ", folded " : " ") + std::to_string(q);
                    if (p.role == kRoleChain)
                        report.push_back(std::string(p.label) + " object " + std::to_string(p.node - kChainKey) + "'s geometry " + std::to_string(li) +
                            " (a chain's) -> object " + std::to_string(p.target) + " (joint " + std::to_string(p.joint) + ", anchor-relative): " +
                            std::to_string(d.vertices) + " vertices");
                    else
                        report.push_back(std::string(p.label) + " node " + std::to_string(p.node) + " (" + RoleName(p.role) + ") -> object " +
                            std::to_string(p.target) + " (joint " + std::to_string(p.joint) + ", " + std::to_string(count) + " weights)" + folded + ": " +
                            std::to_string(d.vertices) + " vertices" + cut);
                }
            }
            if (lit[0])
            {
                uint64_t total = 0;
                for (const auto& [key, bytes] : mapBytes)
                    total += bytes;
                std::string line = "material 59: " + std::to_string(lit[3]) + " of " + std::to_string(lit[0]) + " meshes drawn with their map (" +
                    std::to_string(mapBytes.size()) + " maps, " + Thousands(total) + " bytes; UV set 3 in UV set 1's place in " +
                    std::to_string(uv1Place.size()) + " geometries), " + std::to_string(lit[1]) + " in their map's mean colour (" + std::to_string(lit[2]) +
                    " black)";
                for (const auto& [why, n] : unmappedWhy)
                    line += "; " + why + ": " + std::to_string(n);
                report.push_back(line);
            }
            if (furred)
                report.push_back(FurLine(fur->mm, furs[0], furs[1]));
            else if (furs[1])
                report.push_back("word 1 (DOA4's shell fur) cleared on " + std::to_string(furs[1]) + " DOAX2 meshes");
            if (chest)
            {
                // The aliases, after the chest's object's own geometries (which its earlier entries name): each a record of
                // positions alone, no meshes, a three-index buffer of its own, its stream naming its twin's first vertex
                // buffer at the twin's stride; its entries name it and the twin's vertices (tnmodel.py's assemble).
                Obj& target = objs.at(chest->object);
                for (const Twin& twin : chest->twins)
                {
                    const uint32_t index = uint32_t(target.decls.size());
                    Decl alias;
                    alias.words = { 0, 1, 0, 3, 0, twin.vertices, 0, 0, 1, 0, 0, 0 };
                    alias.elements = { { 0, 0, kFloat3, kPosition, 0 } };
                    alias.ib = Bytes(16, 0);
                    alias.aliasObject = twin.object;
                    alias.aliasDecl = twin.local;
                    alias.aliasStride = twin.stride;
                    alias.packed = true;
                    target.decls.push_back(std::move(alias));
                    for (const auto& [off, value] : twin.listed)
                    {
                        chest->entries.push_back((chest->entries.empty() ? 0u : 0x80000000u) | index << 24 | off);
                        chest->values.push_back(value);
                    }
                }
            }
            for (Obj& o : objs)
            {
                if (!o.changed)
                    continue;
                std::vector<Vec3> corners;
                uint32_t lists = 0;
                bool pre = false;
                for (const Bytes& rec : o.info)
                {
                    const In in{ rec };
                    const Vec3 c{ in.F32(32), in.F32(36), in.F32(40) }, e{ in.F32(64), in.F32(68), in.F32(72) };
                    for (const double x : { -1.0, 1.0 })
                        for (const double y : { -1.0, 1.0 })
                            for (const double z : { -1.0, 1.0 })
                                corners.push_back({ c[0] + x * e[0], c[1] + y * e[1], c[2] + z * e[2] });
                    lists |= in.U32(8);
                    pre = pre || in.U32(16) != 0;
                }
                Bytes head(o.infoHead.begin(), o.infoHead.begin() + 48);
                // Word 7: the lists the object is queued in (sub_82782130), each drawing only its meshes of that list's
                // bit. The frame's object may lack the late list (kas02's object 29 and limbs have 2), so each of its
                // meshes' lists is added, or a mesh of a list the object isn't in is never drawn.
                SetU32(head, 28, GetU32(head, 28) | lists);
                // Word 8: the object's meshes with +16 are drawn in the pass before the late one with their depth writes
                // off (list +96). DOA4's own models set it on exactly the objects with such a mesh.
                if (pre && !GetU32(head, 32))
                    SetU32(head, 32, 1);
                PutVolume(head, VolumeOf(corners));
                o.infoHead = std::move(head);
            }
            return WriteTpr(objs, HieChunk(nodes), texHeaders, data);
        }
    }

    namespace
    {
        // tnmodel.py's _convert_head: a DOAX2 head's geometry, in DOA4's head space, into the frame head's objects drawn
        // on the head and eye joints.
        Bytes ConvertHeadModel(const Bytes& headBytes, const Bytes& catalog, const Bytes& doax2Bytes, const std::map<std::pair<int, size_t>, int>& halved,
            std::vector<std::string>& report, std::vector<UsedTexture>& used)
        {
            const Model base(headBytes);
            std::vector<Obj> objs;
            for (size_t k = 0; k < base.objects.size(); ++k)
                objs.emplace_back(base, k);
            const std::vector<Node> nodes = base.hie;
            std::map<int, uint32_t> rigid;
            for (const Command& c : DrawProgram(catalog))
                if (c.segment == 0 && c.op == 0x90)
                    rigid.emplace(int(c.joint), c.object);
            const std::vector<Matrix> w = base.World();
            std::map<uint32_t, size_t> objNode;
            for (size_t i = 0; i < base.hie.size(); ++i)
                objNode.emplace(base.hie[i].a, i);
            std::map<int, Vec3> at;
            for (const int j : { kJointHead, kEyeJoints[0], kEyeJoints[1] })
            {
                const auto o = rigid.find(j);
                const auto node = o == rigid.end() ? objNode.end() : objNode.find(o->second);
                if (node == objNode.end() || o->second >= base.objects.size())
                    Fail("the head's program draws no head or no eyes");
                at[j] = { w[node->second][12], w[node->second][13], w[node->second][14] };
            }
            if ((at[kEyeJoints[0]][0] > 0) == (at[kEyeJoints[1]][0] > 0))
                Fail("the head's eyes aren't on either side");
            const std::set<uint32_t> keptTextures = Hide(objs, [](uint32_t, const Bytes&) { return false; });

            // DOAX2's head: a root, the head, and its eyes, one on each side.
            const Model head(doax2Bytes);
            const std::vector<Matrix> wh = head.World();
            std::vector<size_t> roots;
            for (size_t i = 0; i < head.hie.size(); ++i)
                if (head.hie[i].parent == -1)
                    roots.push_back(i);
            if (roots.size() != 1 || head.hie[roots[0]].children.size() != 2)
                Fail("not a DOAX2 head: a root with two eyes");
            std::vector<size_t> order = { roots[0] };
            std::vector<uint32_t> eyes = head.hie[roots[0]].children;
            std::sort(eyes.begin(), eyes.end());
            for (const uint32_t e : eyes)
            {
                if (e >= head.hie.size())
                    Fail("a head's eye node isn't in the model");
                order.push_back(e);
            }
            std::vector<Part> parts;
            for (const size_t n : order)
            {
                int joint = kJointHead, role = kHead;
                if (n != roots[0])
                {
                    const bool a = wh[n][12] > 0;
                    joint = (at[kEyeJoints[0]][0] > 0) == a ? kEyeJoints[0] : kEyeJoints[1];
                    role = Side(a ? 0 : 1, kEye);
                }
                if (head.hie[n].a >= head.objects.size())
                    Fail("head node " + std::to_string(n) + " carries an object the model doesn't have");
                Part part{ "head", 0, &head, n, role, &head.objects[head.hie[n].a], {}, {}, wh[n], { Vec3{ 0.0, 0.0, 0.0 } }, rigid.at(joint), joint,
                    { {} }, {} };
                if (!part.obj->palette.empty())
                    Fail("head node " + std::to_string(n) + " is skinned");
                for (const Bytes& rec : part.obj->meshes)
                    if (MeshWord(rec, 12) != kMaterialUntextured)
                        part.byDecl[MeshWord(rec, 2)].push_back(&rec);
                for (size_t li = 0; li < part.obj->decls.size(); ++li)
                    if (part.obj->decls[li].vertices > 3 && part.byDecl.count(uint32_t(li)))
                        part.decls.push_back(li);
                part.count = 0;
                part.origin = at[joint];
                if (!part.decls.empty())
                    parts.push_back(std::move(part));
            }
            return Assemble(base, objs, nodes, keptTextures, { { "head", &head } }, parts, halved, report, used);
        }

        // Why material 59's map `key`, left out for the budget, can't come back after the fitting (Convert's second pass),
        // or empty (tnmodel.py's map_back). The conversion with it (`model`, `report`, `used`, `catalog`, `aliased`)
        // against the one without it (`nowReport`, `nowUsed`, `nowCatalog`, `nowAliased`): it comes back only where the
        // model with it is within the budget and nothing but its own meshes and texture changes: the same catalog, aliases
        // and other textures (their sizes after halving), and every line of the report but material 59's the same (each
        // geometry's place and vertex count, the cuts, the twins, the chains, the physics and the breast motion), so that
        // the fitting's decisions stand.
        std::string MapBack(const Bytes& model, const std::vector<std::string>& report, const std::vector<UsedTexture>& used, const Bytes& catalog,
            size_t aliased, const std::vector<std::string>& nowReport, const std::vector<UsedTexture>& nowUsed, const Bytes& nowCatalog,
            size_t nowAliased, const MapKey& key, uint64_t budget)
        {
            if (model.size() > budget)
                return Thousands(model.size() - budget) + " bytes over the budget with it";
            if (catalog != nowCatalog)
                return "it would change the catalog";
            if (aliased != nowAliased)
                return "it would change the aliases, " + std::to_string(nowAliased) + " to " + std::to_string(aliased);
            const auto others = [&](const std::vector<UsedTexture>& textures) {
                std::vector<std::tuple<MapKey, size_t, bool>> out;
                for (const UsedTexture& t : textures)
                    if (t.key != key)
                        out.emplace_back(t.key, t.size, t.halvable);
                return out;
            };
            if (others(used) != others(nowUsed))
                return "it would change another texture";
            const auto lines = [](const std::vector<std::string>& r) {
                std::vector<std::string> out;
                for (const std::string& line : r)
                    if (line.rfind("material 59: ", 0) != 0)
                        out.push_back(line);
                return out;
            };
            if (lines(report) != lines(nowReport))
                return "it would change the geometries";
            return {};
        }

        // The end of the maps' line (Convert): of the maps left out for the budget, those back after the fitting (the
        // smallest first), those still out and why, and the budget's room left (tnmodel.py's maps_back_line).
        std::string MapsBackLine(const std::vector<MapKey>& back, const std::vector<std::pair<MapKey, std::string>>& still, uint64_t room)
        {
            const auto name = [](const MapKey& k) { return std::string(k.first == 0 ? "body" : "suit") + " texture " + std::to_string(k.second); };
            std::string line = "; back after the fitting where they fit, the smallest first: " + std::to_string(back.size()) + " of " +
                std::to_string(back.size() + still.size());
            if (!back.empty())
            {
                line += " (";
                for (size_t k = 0; k < back.size(); ++k)
                    line += std::string(k ? ", " : "") + name(back[k]);
                line += ")";
            }
            if (!still.empty())
            {
                line += "; still out: ";
                for (size_t k = 0; k < still.size(); ++k)
                    line += std::string(k ? ", " : "") + name(still[k].first) + " (" + still[k].second + ")";
            }
            return line + "; " + Thousands(room) + " bytes of the budget left";
        }

        // Over the budget, the largest uncompressed DOAX2 texture is halved (the first among equals), again until the
        // model fits.
        template <typename Make>
        Result FitBudget(uint64_t budget, const Make& make)
        {
            Result result;
            try
            {
                std::map<std::pair<int, size_t>, int> halved;
                for (;;)
                {
                    std::vector<std::string> report;
                    std::vector<UsedTexture> used;
                    Bytes model = make(halved, report, used);
                    if (!budget || model.size() <= budget)
                    {
                        result.model = std::move(model);
                        result.report = std::move(report);
                        break;
                    }
                    const UsedTexture* best = nullptr;
                    for (const UsedTexture& t : used)
                        if (t.halvable && (!best || t.size > best->size))
                            best = &t;
                    if (!best)
                        Fail(std::to_string(model.size()) + " bytes, over the budget of " + std::to_string(budget) + ", with no texture left to halve");
                    ++halved[best->key];
                }
            }
            catch (const std::exception& e)
            {
                result.model.clear();
                result.report.clear();
                result.error = e.what();
            }
            return result;
        }
    }

    Result ConvertHead(const std::vector<uint8_t>& head, const std::vector<uint8_t>& catalog, const std::vector<uint8_t>& doax2Head, uint64_t budget)
    {
        return FitBudget(budget, [&](const auto& halved, auto& report, auto& used) { return ConvertHeadModel(head, catalog, doax2Head, halved, report, used); });
    }

    Result Convert(const std::vector<uint8_t>& costume, const std::vector<uint8_t>& catalog, const std::vector<uint8_t>& body,
        const std::vector<uint8_t>& swimsuit, const Options& options)
    {
        Bytes catalogOut, twisted, withHands;
        std::unique_ptr<Hands> donor;
        std::string handsWhy, chainsOver;
        bool planned = false, chains = true, tried = false;
        // Material 59's maps drawn (every one that can be, until the first conversion says which), and those left out for
        // the budget, with the model's size with every map.
        bool mapsKnown = false;
        std::set<MapKey> maps;
        std::vector<std::pair<MapKey, size_t>> leftOut;
        uint64_t full = 0;
        // DOAX2's fur, decided once (FurFor): the meshes, word 1 and the section together, or none; the frame's catalog with
        // the section, before any catalog derives from it.
        bool furKnown = false;
        Fur fur;
        Bytes furred;
        Result result = FitBudget(options.budget, [&](const auto& halved, auto& report, auto& used) {
            if (!furKnown)
            {
                furKnown = true;
                fur = FurFor(options.swimsuit, swimsuit, catalog);
                if (fur.mm)
                    furred = FurCatalog(catalog, fur.mm);
            }
            const Bytes& frameIn = fur.mm ? furred : catalog;
            // A frame that draws its twist joints' objects rigid has them skinned on the forearms' twist instead, DOAX2's
            // forearms on them (TwistProgram), and then always a catalog (tnmodel.py's convert).
            twisted = TwistProgram(frameIn);
            if (!twisted.empty() && !Forearms(Model(body)))
                twisted.clear();
            const Bytes* frameCatalogOf = twisted.empty() ? &frameIn : &twisted;
            // Hands from another costume (HandPlan), once: the donor's hand skin in the frame's hand objects, posed by its
            // MPV slots 0 and 1, then always a catalog (tnmodel.py's convert).
            if (options.handsModel && options.handsCatalog && !planned)
            {
                planned = true;
                try
                {
                    const Model base(costume);
                    donor = HandPlan(base, Frame(base, *frameCatalogOf), *frameCatalogOf, *options.handsModel, *options.handsCatalog);
                    withHands = HandsCatalog(*frameCatalogOf, *donor);
                }
                catch (const HandsUnsupported& e)
                {
                    donor.reset();
                    handsWhy = e.what();
                }
            }
            if (donor)
                frameCatalogOf = &withHands;
            const Bytes& frameCatalog = *frameCatalogOf;
            // The aliases never cost a texture: while the model with them is over the budget, the costliest twin goes
            // without one (the window holds its seams), and only a model over it without any has a texture halved. The
            // chains cost neither: a model over the budget with them is fitted without them, and keeps them only if they
            // fit there. Material 59's maps cost none of those: a model over the budget with them leaves them out first,
            // the largest first, and they come back after the fitting where they fit, the smallest first (tnmodel.py's
            // convert).
            size_t drop = 0, aliased = 0, size = 0;
            Bytes model;
            for (;;)
            {
                report.clear();
                used.clear();
                std::map<MapKey, size_t> drawn;
                model = ConvertModel(costume, frameCatalog, body, swimsuit, options, halved, report, used, catalogOut, true, options.motion, true, drop,
                    aliased, donor.get(), chains, mapsKnown ? &maps : nullptr, &drawn, &fur);
                if (!mapsKnown)
                {
                    mapsKnown = true;
                    for (const auto& [key, bytes] : drawn)
                        maps.insert(key);
                }
                if (drop == 0)
                    size = model.size();
                if (!options.budget || model.size() <= options.budget)
                    break;
                if (!maps.empty())
                {
                    // The largest first, the first by key among equals.
                    MapKey largest = *maps.begin();
                    for (const MapKey& key : maps)
                        if (drawn.at(key) > drawn.at(largest))
                            largest = key;
                    if (leftOut.empty())
                        full = model.size();
                    leftOut.push_back({ largest, drawn.at(largest) });
                    maps.erase(largest);
                    continue;
                }
                const auto carried = std::find_if(report.begin(), report.end(), [](const std::string& line) { return line.rfind("chains: ", 0) == 0; });
                if (carried != report.end())
                {
                    chains = false;
                    chainsOver = "chains left out: all " + carried->substr(8, carried->find(' ', 8) - 8) + ": " + Thousands(model.size()) +
                        " bytes with them, over the budget of " + Thousands(options.budget);
                    continue;
                }
                if (!aliased)
                    break;
                ++drop;
            }
            if (!chainsOver.empty() && !tried && model.size() <= options.budget)
            {
                tried = true;
                std::vector<std::string> again;
                std::vector<UsedTexture> againUsed;
                Bytes againCatalog;
                size_t againAliased = 0;
                std::map<MapKey, size_t> againDrawn;
                Bytes withChains = ConvertModel(costume, frameCatalog, body, swimsuit, options, halved, again, againUsed, againCatalog, true, options.motion,
                    true, drop, againAliased, donor.get(), true, &maps, &againDrawn, &fur);
                if (withChains.size() <= options.budget &&
                    std::any_of(again.begin(), again.end(), [](const std::string& line) { return line.rfind("chains: ", 0) == 0; }))
                {
                    model = std::move(withChains);
                    report = std::move(again);
                    used = std::move(againUsed);
                    catalogOut = std::move(againCatalog);
                    aliased = againAliased;
                    chainsOver.clear();
                }
            }
            // The second pass: the maps left out, back where they fit in the room the fitting left, the smallest first (the
            // first by key among equals), each with every decision of the fitting as it stands (the textures halved, the
            // twins and the chains left out: chainsOver says whether the chains are kept), so that the model is the one a
            // conversion that kept it from the start would make with those decisions. One comes back for every mesh that
            // draws it if the model with it, measured as the fitting measures it, is within the budget and nothing else
            // changes (MapBack; tnmodel.py's convert).
            std::vector<MapKey> back;
            std::vector<std::pair<MapKey, std::string>> still;
            const bool fits = !options.budget || model.size() <= options.budget;
            if (!leftOut.empty() && fits)
            {
                std::vector<std::pair<MapKey, size_t>> order = leftOut;
                std::sort(order.begin(), order.end(),
                    [](const auto& a, const auto& b) { return a.second != b.second ? a.second < b.second : a.first < b.first; });
                for (const auto& [key, bytes] : order)
                {
                    std::set<MapKey> with = maps;
                    with.insert(back.begin(), back.end());
                    with.insert(key);
                    std::vector<std::string> trialReport;
                    std::vector<UsedTexture> trialUsed;
                    Bytes trialCatalog;
                    size_t trialAliased = 0;
                    std::map<MapKey, size_t> trialDrawn;
                    Bytes trial = ConvertModel(costume, frameCatalog, body, swimsuit, options, halved, trialReport, trialUsed, trialCatalog, true,
                        options.motion, true, drop, trialAliased, donor.get(), chainsOver.empty(), &with, &trialDrawn, &fur);
                    const std::string why = MapBack(trial, trialReport, trialUsed, trialCatalog, trialAliased, report, used, catalogOut, aliased, key,
                        options.budget);
                    if (why.empty())
                    {
                        model = std::move(trial);
                        report = std::move(trialReport);
                        used = std::move(trialUsed);
                        catalogOut = std::move(trialCatalog);
                        aliased = trialAliased;
                        back.push_back(key);
                    }
                    else
                        still.push_back({ key, why });
                }
            }
            if (drop)
                report.insert(report.begin(), "breast motion: " + Thousands(size) + " bytes with every alias, over the budget of " +
                    Thousands(options.budget) + ": the costliest " + std::to_string(drop) + " twin(s) left out");
            if (!chainsOver.empty())
                report.insert(report.begin(), chainsOver);
            if (!leftOut.empty())
            {
                std::string line = "material 59's maps: " + std::to_string(leftOut.size()) + " of " + std::to_string(leftOut.size() + maps.size()) +
                    " left out, the largest first: " + Thousands(full) + " bytes with every map, over the budget of " + Thousands(options.budget) + ": ";
                for (size_t k = 0; k < leftOut.size(); ++k)
                    line += std::string(k ? ", " : "") + (leftOut[k].first.first == 0 ? "body" : "suit") + " texture " +
                        std::to_string(leftOut[k].first.second) + " (" + Thousands(leftOut[k].second) + " bytes)";
                if (fits)
                    line += MapsBackLine(back, still, options.budget - model.size());
                report.insert(report.begin(), line);
            }
            return model;
        });
        if (result.error.empty())
        {
            result.catalog = std::move(catalogOut);
            if (!twisted.empty())
            {
                const bool alone = result.catalog.empty();
                result.report.push_back(std::string("forearms: the frame's twist joints' objects skinned on 32 and 33 (91 20/21 for 90 18/19), ") +
                    "DOAX2's forearms on them" + (alone ? "; the frame's catalog with that alone" : ""));
                if (alone && !donor)
                    result.catalog = std::move(twisted);
            }
            if (donor)
            {
                std::string objects;
                for (const Hands::Object& o : donor->objects)
                {
                    uint64_t vertices = 0;
                    for (const Decl& d : o.decls)
                        vertices += d.words[5];
                    objects += (objects.empty() ? "object " : ", object ") + std::to_string(o.frameObject) + ": " + std::to_string(vertices) + " vertices";
                }
                const bool alone = result.catalog.empty();
                result.report.push_back("hands: the donor's (" + objects + "), posed by its MPV slots 0 and 1, DOAX2's left out" +
                    (alone ? "; the frame's catalog with that alone" : ""));
                if (alone)
                    result.catalog = withHands;
            }
            else if (!handsWhy.empty())
                result.report.push_back("hands: the donor's can't be taken, DOAX2's: " + handsWhy);
            if (fur.mm)
            {
                // The frame's catalog with its section 0x600 alone.
                if (result.catalog.empty())
                    result.catalog = furred;
            }
            else if (!fur.why.empty())
                result.report.push_back("fur left out, the swimsuit as before: " + fur.why);
        }
        return result;
    }

    uint64_t HeaderSize(const std::vector<uint8_t>& first)
    {
        if (first.size() < 16 || memcmp(first.data(), "XPR2", 4) != 0)
            return 0;
        return 12 + (uint64_t(first[4]) << 24 | uint64_t(first[5]) << 16 | uint64_t(first[6]) << 8 | first[7]);
    }

    std::vector<bool> Fits(const std::vector<std::vector<uint8_t>>& bodies, const std::vector<uint8_t>& swimsuit)
    {
        std::vector<bool> fits(bodies.size(), false);
        try
        {
            const Model suit(swimsuit);
            for (size_t i = 0; i < bodies.size(); ++i)
            {
                try
                {
                    FittingRoot(Model(bodies[i]), suit);
                    fits[i] = true;
                }
                catch (const std::exception&)
                {
                }
            }
        }
        catch (const std::exception&)
        {
        }
        return fits;
    }

    double SideShare(double x)
    {
        return std::min(1.0, std::max(0.0, (x + kSide) / (2.0 * kSide)));
    }

    double CoverFactor(double distance, double most)
    {
        const double room = distance - kCoverMargin;
        return most <= room || most == 0.0 ? 1.0 : std::max(0.0, room / most);
    }

    double CoverFade(double edge, double factor)
    {
        const double t = edge >= kCoverFade ? 1.0 : edge / kCoverFade;
        return 1.0 - t * t * (3.0 - 2.0 * t) * (1.0 - factor);
    }

    int Rings(const std::vector<uint8_t>& catalog)
    {
        try
        {
            if (catalog.size() < 24 || memcmp(catalog.data(), "CAT\0", 4) != 0)
                return 0;
            std::vector<std::pair<uint8_t, uint32_t>> entries;
            PhysicsList(catalog, entries);
            return int(std::count_if(entries.begin(), entries.end(), [](const auto& e) { return e.first == 2; }));
        }
        catch (const std::exception&)
        {
            return 0;
        }
    }

    int Chains(const std::vector<uint8_t>& catalog)
    {
        try
        {
            if (catalog.size() < 24 || memcmp(catalog.data(), "CAT\0", 4) != 0)
                return 0;
            std::vector<std::pair<uint8_t, uint32_t>> entries;
            PhysicsList(catalog, entries);
            return int(std::count_if(entries.begin(), entries.end(), [](const auto& e) { return e.first == 1; }));
        }
        catch (const std::exception&)
        {
            return 0;
        }
    }

    int Pieces(const std::vector<uint8_t>& catalog)
    {
        try
        {
            if (catalog.size() < 24 || memcmp(catalog.data(), "CAT\0", 4) != 0)
                return 0;
            std::vector<std::pair<uint8_t, uint32_t>> entries;
            PhysicsList(catalog, entries);
            return int(std::count_if(entries.begin(), entries.end(), [](const auto& e) { return e.first == 0; }));
        }
        catch (const std::exception&)
        {
            return 0;
        }
    }

    bool CarriesHead(const std::vector<uint8_t>& catalog)
    {
        try
        {
            const std::vector<Command> program = DrawProgram(catalog);
            return std::any_of(program.begin(), program.end(), [](const Command& c) { return c.op == 0x90 && int(c.joint) == kJointHead; });
        }
        catch (const std::exception&)
        {
            return false;
        }
    }

    // --- thumbnails: tools/swimthumb.py's render ---------------------------------------------------------------------

    namespace
    {
        // A triangle to draw: its corners' places (in the bind pose's world), normals and texture coordinates, its
        // texture (none: plain), whether its texture's alpha cuts it out, and whether its object is a forearm's or a
        // hand's alone.
        struct Triangle
        {
            std::array<std::array<float, 3>, 3> p{}, n{};
            std::array<std::array<float, 2>, 3> uv{};
            bool normals = false, coordinates = false, alphaTest = true, lowerArm = false;
            const Image* texture = nullptr;
        };

        // A model's decoded textures, decoded as they're first drawn.
        struct Textures
        {
            explicit Textures(const Model& m) : regions(TextureRegions(m)), images(regions.size()), decoded(regions.size(), false) {}
            const Image* Get(uint32_t index)
            {
                if (index >= regions.size())
                    return nullptr;
                if (!decoded[index])
                {
                    decoded[index] = true;
                    if (!DecodeTexture(regions[index], images[index]))
                        images[index] = {};
                }
                return images[index].rgba.empty() ? nullptr : &images[index];
            }
            std::vector<Texture> regions;
            std::vector<Image> images;
            std::vector<bool> decoded;
        };

        // swimthumb.py's triangles: each triangle of the nodes whose root is `root` (all if SIZE_MAX; of those, only the
        // nodes `only` holds, if any), of meshes with a texture (the untextured material, 7, left out), in their bind pose
        // (DOAX2's nodes aren't rotated: each node's world translation added). A mesh record's word 20 is its alpha test: 0
        // draws it opaque, its texture's alpha being shading or gloss (the skin's and most fabrics'); the cut-outs (DXT5's
        // lace and straps) have 1. `lowerArm` marks the nodes whose objects are a forearm's or a hand's alone (by node index).
        void ObjectTriangles(const Model& m, uint32_t object, const float (&t)[3], bool lower, Textures& textures, std::vector<Triangle>& out);

        void Triangles(const Model& m, size_t root, Textures& textures, std::vector<Triangle>& out, const std::vector<bool>& lowerArm = {},
            const std::set<size_t>* only = nullptr, const std::vector<std::pair<uint32_t, Vec3>>& placed = {})
        {
            const std::vector<Matrix> w = m.World();
            for (size_t i = 0; i < m.hie.size(); ++i)
            {
                if (root != SIZE_MAX && m.Root(i) != root)
                    continue;
                if (only && !only->count(i))
                    continue;
                const float t[3] = { float(w[i][12]), float(w[i][13]), float(w[i][14]) };
                ObjectTriangles(m, m.hie[i].a, t, i < lowerArm.size() && lowerArm[i], textures, out);
            }
            // The objects `placed` (the chains', at rest: ChainRest) at their places.
            for (const auto& [object, place] : placed)
            {
                const float t[3] = { float(place[0]), float(place[1]), float(place[2]) };
                ObjectTriangles(m, object, t, false, textures, out);
            }
        }

        // The triangles of the model's object `object`, translated by t (swimthumb.py's object_triangles).
        void ObjectTriangles(const Model& m, uint32_t object, const float (&t)[3], bool lower, Textures& textures, std::vector<Triangle>& out)
        {
            if (object >= m.objects.size())
                return;
            const ObjectInfo& o = m.objects[object];
            // Each decl's vertices, decoded once: positions, normals, texture coordinates.
            std::map<uint32_t, std::array<std::vector<float>, 3>> decoded;
            for (const Bytes& rec : o.meshes)
            {
                const uint32_t start = MeshWord(rec, 4), count = MeshWord(rec, 5), declIndex = MeshWord(rec, 2);
                if (count < 3 || MeshWord(rec, 12) == kMaterialUntextured || declIndex >= o.decls.size())
                    continue;
                const DeclInfo& d = o.decls[declIndex];
                auto found = decoded.find(declIndex);
                if (found == decoded.end())
                {
                    std::array<std::vector<float>, 3> v;
                    const Bytes vb = m.DeclVbs(d)[0];
                    const In raw{ vb };
                    const uint32_t stride = Stride(d.elements, 0);
                    const uint32_t usages[3] = { kPosition, kNormal, kTexCoord }, sizes[3] = { 3, 3, 2 };
                    for (size_t u = 0; u < 3; ++u)
                        for (const Element& e : d.elements)
                            if (e.stream == 0 && e.usage == usages[u] && e.index == 0)
                            {
                                v[u].reserve(size_t(d.vertices) * sizes[u]);
                                for (uint32_t k = 0; k < d.vertices; ++k)
                                {
                                    const std::vector<double> value = Decode(e.type, raw, size_t(k) * stride + e.offset);
                                    for (uint32_t c = 0; c < sizes[u]; ++c)
                                        v[u].push_back(c < value.size() ? float(value[c]) : 0.0f);
                                }
                                break;
                            }
                    found = decoded.emplace(declIndex, std::move(v)).first;
                }
                const auto& [pos, nrm, uv] = found->second;
                if (pos.empty())
                    continue;
                const std::vector<std::pair<size_t, uint32_t>> stages = MeshTextures(rec);
                const Image* texture = stages.empty() ? nullptr : textures.Get(stages[0].second);
                const bool alphaTest = rec.size() < 4 * 21 || MeshWord(rec, 20) != 0;
                const Bytes ib = m.Ib(d.words[2]);
                const In indices{ ib };
                const uint32_t vertices = d.vertices;
                uint32_t a = indices.U16(size_t(start) * 2), b = indices.U16(size_t(start) * 2 + 2);
                for (uint32_t k = 2; k < count; ++k)
                {
                    const uint32_t c = indices.U16((size_t(start) + k) * 2);
                    const uint32_t tri[3] = { a, b, c };
                    a = b;
                    b = c;
                    if (tri[0] == tri[1] || tri[1] == tri[2] || tri[0] == tri[2] || std::max({ tri[0], tri[1], tri[2] }) >= vertices)
                        continue; // a degenerate joint, or a restart (0xFFFF)
                    Triangle triangle;
                    triangle.texture = texture;
                    triangle.alphaTest = alphaTest;
                    triangle.lowerArm = lower;
                    triangle.normals = !nrm.empty();
                    triangle.coordinates = !uv.empty();
                    for (size_t j = 0; j < 3; ++j)
                    {
                        for (size_t axis = 0; axis < 3; ++axis)
                        {
                            triangle.p[j][axis] = pos[size_t(tri[j]) * 3 + axis] + t[axis];
                            if (triangle.normals)
                                triangle.n[j][axis] = nrm[size_t(tri[j]) * 3 + axis];
                        }
                        if (triangle.coordinates)
                            triangle.uv[j] = { uv[size_t(tri[j]) * 2], uv[size_t(tri[j]) * 2 + 1] };
                    }
                    out.push_back(triangle);
                }
            }
        }

        // swimthumb.py's render: the triangles, looking down -z (the model faces +z), in an orthographic window (x0, y0)
        // to (x1, y1), with a depth buffer, textured (nearest texel, alpha-tested at half where the mesh says) and lit by
        // the normals, into
        // `width` x `height` pixels of `samples` x `samples` samples each, averaged: straight RGBA, transparent where
        // nothing is drawn.
        Picture Rasterize(const std::vector<Triangle>& triangles, float x0, float y0, float x1, float y1, uint32_t width, uint32_t height, uint32_t samples)
        {
            const uint32_t W = width * samples, H = height * samples;
            const float sx = float(W) / (x1 - x0), sy = float(H) / (y1 - y0);
            std::vector<float> depth(size_t(W) * H, -FLT_MAX);
            std::vector<uint8_t> color(size_t(W) * H * 4, 0);
            const float light[3] = { -0.35f, 0.45f, 0.82f };
            const float lightLength = std::sqrt(light[0] * light[0] + light[1] * light[1] + light[2] * light[2]);
            const float L[3] = { light[0] / lightLength, light[1] / lightLength, light[2] / lightLength };
            for (const Triangle& tri : triangles)
            {
                float q[3][3];
                for (size_t j = 0; j < 3; ++j)
                {
                    q[j][0] = (tri.p[j][0] - x0) * sx;
                    q[j][1] = (y1 - tri.p[j][1]) * sy;
                    q[j][2] = tri.p[j][2];
                }
                const int minX = std::max(int(std::min({ q[0][0], q[1][0], q[2][0] })), 0);
                const int maxX = std::min(int(std::max({ q[0][0], q[1][0], q[2][0] })) + 1, int(W) - 1);
                const int minY = std::max(int(std::min({ q[0][1], q[1][1], q[2][1] })), 0);
                const int maxY = std::min(int(std::max({ q[0][1], q[1][1], q[2][1] })) + 1, int(H) - 1);
                if (minX > maxX || minY > maxY)
                    continue;
                const float ax = q[0][0], ay = q[0][1], bx = q[1][0], by = q[1][1], cx = q[2][0], cy = q[2][1];
                const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
                if (std::fabs(area) < 1e-12f)
                    continue;
                std::array<std::array<float, 3>, 3> n = tri.n;
                if (!tri.normals)
                {
                    const float u[3] = { tri.p[1][0] - tri.p[0][0], tri.p[1][1] - tri.p[0][1], tri.p[1][2] - tri.p[0][2] };
                    const float v[3] = { tri.p[2][0] - tri.p[0][0], tri.p[2][1] - tri.p[0][1], tri.p[2][2] - tri.p[0][2] };
                    const std::array<float, 3> face = { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
                    n = { face, face, face };
                }
                for (int py = minY; py <= maxY; ++py)
                {
                    const float fy = float(py) + 0.5f;
                    for (int px = minX; px <= maxX; ++px)
                    {
                        const float fx = float(px) + 0.5f;
                        const float w0 = ((bx - fx) * (cy - fy) - (by - fy) * (cx - fx)) / area;
                        const float w1 = ((cx - fx) * (ay - fy) - (cy - fy) * (ax - fx)) / area;
                        const float w2 = 1.0f - w0 - w1;
                        if (w0 < 0 || w1 < 0 || w2 < 0)
                            continue;
                        const float z = w0 * q[0][2] + w1 * q[1][2] + w2 * q[2][2];
                        const size_t k = size_t(py) * W + size_t(px);
                        if (z <= depth[k])
                            continue;
                        uint32_t r = 200, g = 200, b = 205;
                        if (tri.texture && tri.coordinates)
                        {
                            const Image& t = *tri.texture;
                            const float u = w0 * tri.uv[0][0] + w1 * tri.uv[1][0] + w2 * tri.uv[2][0];
                            const float v = w0 * tri.uv[0][1] + w1 * tri.uv[1][1] + w2 * tri.uv[2][1];
                            // As Python's int(u * width) % width: truncated, then wrapped.
                            int64_t tx = int64_t(u * float(t.w)) % int64_t(t.w), ty = int64_t(v * float(t.h)) % int64_t(t.h);
                            tx += tx < 0 ? t.w : 0;
                            ty += ty < 0 ? t.h : 0;
                            const uint8_t* texel = &t.rgba[(size_t(ty) * t.w + size_t(tx)) * 4];
                            if (tri.alphaTest && texel[3] < 128)
                                continue;
                            r = texel[0];
                            g = texel[1];
                            b = texel[2];
                        }
                        float nn[3];
                        for (size_t c = 0; c < 3; ++c)
                            nn[c] = w0 * n[0][c] + w1 * n[1][c] + w2 * n[2][c];
                        float nl = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                        if (nl == 0)
                            nl = 1;
                        const float d = std::fabs((nn[0] * L[0] + nn[1] * L[1] + nn[2] * L[2]) / nl);
                        const float s = 0.42f + 0.58f * d;
                        depth[k] = z;
                        uint8_t* out = &color[k * 4];
                        out[0] = uint8_t(std::min(255.0f, float(r) * s));
                        out[1] = uint8_t(std::min(255.0f, float(g) * s));
                        out[2] = uint8_t(std::min(255.0f, float(b) * s));
                        out[3] = 255;
                    }
                }
            }
            // Each pixel its samples' average: the color of those drawn, and how many were as alpha.
            Picture picture;
            picture.width = width;
            picture.height = height;
            picture.rgba.assign(size_t(width) * height * 4, 0);
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {
                    uint32_t sum[3] = {}, drawn = 0;
                    for (uint32_t j = 0; j < samples; ++j)
                        for (uint32_t i = 0; i < samples; ++i)
                        {
                            const uint8_t* s = &color[((size_t(y) * samples + j) * W + size_t(x) * samples + i) * 4];
                            if (!s[3])
                                continue;
                            drawn++;
                            for (size_t c = 0; c < 3; ++c)
                                sum[c] += s[c];
                        }
                    if (!drawn)
                        continue;
                    uint8_t* p = &picture.rgba[(size_t(y) * width + x) * 4];
                    for (size_t c = 0; c < 3; ++c)
                        p[c] = uint8_t((sum[c] + drawn / 2) / drawn);
                    p[3] = uint8_t((drawn * 255 + samples * samples / 2) / (samples * samples));
                }
            return picture;
        }
    }

    namespace
    {
        // Where the fit's chains' objects hang at rest, for the thumbnails: each object and its place in DOAX2's bind pose,
        // its first chain's joint's rig node plus its anchor (tnmodel.py's chain_rest, which says why).
        std::vector<std::pair<uint32_t, Vec3>> ChainRest(const Model& suit, const Bytes* suitCat, size_t root, const Model& body)
        {
            std::vector<std::pair<uint32_t, Vec3>> out;
            if (!suitCat)
                return out;
            Physics plan;
            try
            {
                if (!PhysicsPlan(suit, *suitCat, root, body, plan, true) || plan.chains.empty())
                    return out;
            }
            catch (const PhysicsUnsupported&)
            {
                return out;
            }
            std::vector<size_t> rig, extras;
            FitRig(suit, root, body, rig, extras);
            const std::vector<Matrix> w = suit.World();
            std::set<uint32_t> seen;
            for (const uint64_t r : plan.chains)
            {
                const uint32_t at = PU32(plan.blob, r + 76);
                const uint32_t o = uint32_t(plan.blob[at + 2] << 8 | plan.blob[at + 3]) & 0x7FF;
                if (!seen.insert(o).second)
                    continue;
                const auto a = plan.anchors.find(r);
                const Vec3 anchor = a != plan.anchors.end() ? a->second : Vec3{ PF32(plan.blob, r + 20), PF32(plan.blob, r + 24), PF32(plan.blob, r + 28) };
                const size_t jn = plan.blob[r + 1] == kJointChest ? rig[size_t(kChest)] : rig[size_t(kPelvis)];
                out.push_back({ o, { w[jn][12] + anchor[0], w[jn][13] + anchor[1], w[jn][14] + anchor[2] } });
            }
            return out;
        }

        // The nodes of a swimsuit's fit for `body` whose objects are a forearm's or a hand's alone (their elbow and wrist
        // skins too), by node index: the object's palette's roles, or the node's own when it has none.
        std::vector<bool> LowerArmNodes(const Model& suit, size_t fit, const Model& body)
        {
            std::vector<size_t> rig, extras;
            FitRig(suit, fit, body, rig, extras);
            std::map<size_t, int> roleOf;
            std::map<uint32_t, size_t> nodeOfObj;
            for (size_t k = 0; k < rig.size(); ++k)
            {
                roleOf[rig[k]] = int(k);
                nodeOfObj[suit.hie[rig[k]].a] = rig[k]; // the last node carrying an object, as the converter's
            }
            const auto lower = [](int r) {
                const int role = r >= 0 && SideOf(r) >= 0 ? SideRoleOf(r) : -1;
                return role == kForearm || role == kHand || role == kElbowSkin || role == kWristSkin;
            };
            std::vector<bool> out(suit.hie.size(), false);
            for (const size_t n : rig)
            {
                if (suit.hie[n].a >= suit.objects.size())
                    continue;
                std::vector<int> roles;
                for (const uint32_t q : suit.objects[suit.hie[n].a].palette)
                {
                    const auto it = nodeOfObj.find(q);
                    roles.push_back(it == nodeOfObj.end() ? -1 : roleOf[it->second]);
                }
                if (roles.empty())
                    roles = { roleOf[n] };
                out[n] = std::all_of(roles.begin(), roles.end(), lower);
            }
            return out;
        }
    }

    struct Thumbnailer::Body
    {
        explicit Body(std::vector<uint8_t> blob) : bytes(std::move(blob)), model(bytes)
        {
            RigNodes(model, model.Root(0)); // a body's rig, or refused now
        }
        const Bytes bytes;
        const Model model;
    };

    Thumbnailer::Thumbnailer(std::vector<uint8_t> body)
    {
        try
        {
            m_body = std::make_unique<Body>(std::move(body));
        }
        catch (const std::exception& e)
        {
            m_error = e.what();
        }
    }

    Thumbnailer::~Thumbnailer() = default;

    Picture Thumbnailer::Render(const std::vector<uint8_t>& swimsuit, const std::vector<uint8_t>& catalog, uint32_t width, uint32_t height) const
    {
        Picture picture;
        if (!m_body)
        {
            picture.error = m_error;
            return picture;
        }
        if (!width || !height || width > 2048 || height > 2048)
        {
            picture.error = "a thumbnail's size out of range";
            return picture;
        }
        try
        {
            const Model suit(swimsuit);
            const size_t fit = FittingRoot(m_body->model, suit);
            // The fit's rig's nodes, and of its extra nodes those the conversion takes (TakenExtras: the swimsuit's
            // catalog says which).
            std::vector<size_t> rig, extras;
            FitRig(suit, fit, m_body->model, rig, extras);
            std::set<size_t> only(rig.begin(), rig.end());
            for (const size_t n : TakenExtras(suit, fit, m_body->model, catalog.empty() ? nullptr : &catalog))
                only.insert(n);
            Textures textures(suit);
            std::vector<Triangle> triangles;
            // The chains' objects at rest, at their anchors (ChainRest).
            Triangles(suit, fit, textures, triangles, LowerArmNodes(suit, fit, m_body->model), &only,
                ChainRest(suit, catalog.empty() ? nullptr : &catalog, fit, m_body->model));
            if (triangles.empty())
                Fail("the swimsuit's fit draws nothing");
            // Turned 20 degrees about the vertical through its middle, to show its sides as DOAX2's lists do (they spin
            // it), lit as before.
            float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
            for (const Triangle& tri : triangles)
                for (const auto& p : tri.p)
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        lo[axis] = std::min(lo[axis], p[axis]);
                        hi[axis] = std::max(hi[axis], p[axis]);
                    }
            const float cx = (lo[0] + hi[0]) * 0.5f, cz = (lo[2] + hi[2]) * 0.5f;
            const float turn = 20.0f * 3.14159265f / 180.0f, c = std::cos(turn), s = std::sin(turn);
            for (Triangle& tri : triangles)
                for (size_t j = 0; j < 3; ++j)
                {
                    const float dx = tri.p[j][0] - cx, dz = tri.p[j][2] - cz;
                    tri.p[j][0] = c * dx + s * dz + cx;
                    tri.p[j][2] = -s * dx + c * dz + cz;
                    const float nx = tri.n[j][0], nz = tri.n[j][2];
                    tri.n[j][0] = c * nx + s * nz;
                    tri.n[j][2] = -s * nx + c * nz;
                }
            // Framed to the swimsuit, with a margin of 6% each side, in the picture's shape. A sleeve's or a cuff's pieces
            // (a forearm's or a hand's alone) are drawn but left out of the framing, which they'd stretch sideways (the
            // arms are out), unless they're all there is.
            const bool anyOther = std::any_of(triangles.begin(), triangles.end(), [](const Triangle& t) { return !t.lowerArm; });
            float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
            for (const Triangle& tri : triangles)
                if (!anyOther || !tri.lowerArm)
                    for (const auto& p : tri.p)
                    {
                        x0 = std::min(x0, p[0]);
                        x1 = std::max(x1, p[0]);
                        y0 = std::min(y0, p[1]);
                        y1 = std::max(y1, p[1]);
                    }
            float w = (x1 - x0) * 1.12f, h = (y1 - y0) * 1.12f;
            const float aspect = float(width) / float(height);
            if (!(w > 0) && !(h > 0))
                Fail("the swimsuit's fit has no size");
            if (!(h > 0) || w / h > aspect)
                h = w / aspect;
            else
                w = h * aspect;
            const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
            picture = Rasterize(triangles, mx - w * 0.5f, my - h * 0.5f, mx + w * 0.5f, my + h * 0.5f, width, height, 2);
        }
        catch (const std::exception& e)
        {
            picture = {};
            picture.error = e.what();
        }
        return picture;
    }

    Picture DecodeTextureLevel(const std::vector<uint32_t>& fetch, const std::vector<uint8_t>& data)
    {
        Picture picture;
        Image image;
        if (fetch.size() != 6)
            picture.error = "a texture's fetch constant is six words";
        else if (!DecodeTexture(Texture{ fetch, data, {}, false }, image))
            picture.error = "a texture format the thumbnails don't read";
        else
        {
            picture.width = image.w;
            picture.height = image.h;
            picture.rgba = std::move(image.rgba);
        }
        return picture;
    }

    Result Rebuild(const std::vector<uint8_t>& costume)
    {
        Result result;
        try
        {
            const Model base(costume);
            std::vector<Obj> objs;
            for (size_t k = 0; k < base.objects.size(); ++k)
                objs.emplace_back(base, k);
            std::vector<Bytes> headers;
            for (const Resource& r : base.tex)
                headers.push_back(base.in.Slice(r.offset, r.offset + r.size));
            result.model = WriteTpr(objs, HieChunk(base.hie), headers, base.in.Slice(base.dataBase, base.dataBase + base.FirstVb()));
        }
        catch (const std::exception& e)
        {
            result.model.clear();
            result.error = e.what();
        }
        return result;
    }
}
