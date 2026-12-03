#include "swimsuit/breasts.h"

#include "swimsuit/tnmodel.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace swimsuits::breasts
{
    static_assert(kStateSize <= tnmodel::kMotionStateSize, "the springs' state is past the converted morph's room for it");

    namespace
    {
        // sub_82489E58's constants in DOAX2's parameter set 0 (its default; scripts change it only in event scenes), each
        // axis's, x, y and z, the same for every block (doax2_breast_ppc.md's table, read from its static initializers;
        // milestone 11's x2model.py, which reproduced DOAX2's own logged springs within 2e-5).
        constexpr double kStiffness[3] = { -0.04, -0.08, -0.03 }; // A
        constexpr double kGain[3] = { -7.0, -8.0, -3.0 };         // B, against the change in the anchor's motion a step
        constexpr double kKept[3] = { 0.9, 0.97, 0.5 };           // C, the velocity kept a step
        constexpr double kGravity[3] = { -0.2, 0.01, 0.03 };      // against gravity's direction in the joint's frame
        constexpr double kDown[3] = { 0.0, -1.0, 0.0 };           // gravity's direction, G
        // Each block's anchor in its joint's frame (0x83C0A7E0): 10 cm inward of each upper arm, and 1 m before the chest
        // at head height.
        constexpr double kOffsets[3][3] = { { -0.1, 0.0, 0.0 }, { 0.1, 0.0, 0.0 }, { 0.0, 0.3, 1.0 } };
        constexpr double kVelocity = 0.2, kPosition = 1.0; // the clamps a step
        // The coupling (0x82D63A00 at its default index, 0): the first block pulled toward the second, by a factor that
        // settles at 3% a step, except while its counter runs: a change in its anchor's speed of over kJolt m a step holds
        // the coupling off for kHold steps.
        constexpr double kCoupling = 0.03, kJolt = 0.01;
        constexpr int32_t kHold = 10;
        // DOA4's frame is half of DOAX2's (its game draws at 30 fps and steps its springs once a frame, at dt 1).
        constexpr double kDt = 0.5;

        void AnchorOf(const Joint& j, const double o[3], double out[3])
        {
            for (int c = 0; c < 3; c++)
                out[c] = o[0] * j.r[0][c] + o[1] * j.r[1][c] + o[2] * j.r[2][c] + j.t[c];
        }

        // A world place in the joint's frame, along its axis `r` (the joint's rotation orthonormal, as both games' are).
        double LocalOf(const Joint& j, const double w[3], int r)
        {
            const double q[3] = { w[0] - j.t[0], w[1] - j.t[1], w[2] - j.t[2] };
            return q[0] * j.r[r][0] + q[1] * j.r[r][1] + q[2] * j.r[r][2];
        }

        double Norm(const double a[3])
        {
            return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        }

        // One of DOAX2's steps (sub_82489E58, all three blocks, as milestone 11's x2model.py has it): each block's d is
        // where its anchor was at the last step, in its joint's frame now, less the offset (the anchor's motion over the
        // step, the other way); the spring takes the change in that motion, its own stiffness, and gravity's direction in
        // the joint's frame against upright, the first block also the coupling toward the second's place before the step;
        // the place and the velocity clamped, the velocity zeroed where the place reaches its bound.
        void Step(Springs& s, const Joint joints[3])
        {
            double other[3];
            std::copy(std::begin(s.block[1].pos), std::end(s.block[1].pos), other);
            for (int k = 0; k < 3; k++)
            {
                Block& b = s.block[k];
                const Joint& j = joints[k];
                double d[3];
                for (int q = 0; q < 3; q++)
                    d[q] = LocalOf(j, b.anchor, q) - kOffsets[k][q];
                const double delta = Norm(d) - Norm(b.d);
                double g[3];
                for (int q = 0; q < 3; q++)
                    g[q] = (-j.r[q][1] - kDown[q]) * kGravity[q]; // (G R^-1 - G)[q]
                if (std::fabs(delta) > kJolt && b.counter < kHold)
                    b.counter = kHold;
                if (b.counter > 0)
                {
                    b.counter--;
                    b.c = 0.0;
                }
                else if (k == 0)
                {
                    b.c = (kCoupling + b.c) * 0.5;
                    for (int q = 0; q < 3; q++)
                        g[q] = g[q] + b.c * (other[q] - b.pos[q]);
                }
                for (int q = 0; q < 3; q++)
                {
                    const double acc = kStiffness[q] * b.pos[q] + kGain[q] * (d[q] - b.d[q]);
                    const double v = b.vel[q] + acc;
                    const double next = b.pos[q] + v + g[q];
                    double vel = std::min(kVelocity, std::max(-kVelocity, kKept[q] * v));
                    const double pos = std::min(kPosition, std::max(-kPosition, next));
                    if (!(kPosition > next && pos > -kPosition))
                        vel = 0.0;
                    b.prev[q] = b.pos[q];
                    b.pos[q] = pos;
                    b.vel[q] = vel;
                    b.d[q] = d[q];
                }
                AnchorOf(j, kOffsets[k], b.anchor);
            }
        }

        uint32_t GetU32(const uint8_t* b)
        {
            return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3];
        }
        float GetF32(const uint8_t* b)
        {
            return std::bit_cast<float>(GetU32(b));
        }
        void PutU32(uint8_t* b, uint32_t v)
        {
            b[0] = uint8_t(v >> 24);
            b[1] = uint8_t(v >> 16);
            b[2] = uint8_t(v >> 8);
            b[3] = uint8_t(v);
        }
        void PutF32(uint8_t* b, double v)
        {
            PutU32(b, std::bit_cast<uint32_t>(float(v)));
        }

        // The state's bytes: +0 running (a word), +4 the accumulator, +8 the output (Ya, Yb, X, Z), then from +24 each
        // block's 68 bytes: +0 the anchor, +12 the place, +24 the place a step before, +36 the velocity, +48 the last
        // step's d (each x, y, z), +60 the counter (a word), +64 the coupling factor; floats big-endian; +228 unused.
        constexpr uint32_t kBlocksAt = 24, kBlockSize = 68;
        static_assert(kBlocksAt + 3 * kBlockSize <= kStateSize, "the blocks fit the state");
    }

    Joint Compose(const float joint[16], const float world[16])
    {
        double m[16];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
            {
                double sum = 0.0;
                for (int k = 0; k < 4; k++)
                    sum += double(joint[r * 4 + k]) * double(world[k * 4 + c]);
                m[r * 4 + c] = sum;
            }
        Joint j;
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                j.r[r][c] = m[r * 4 + c];
        for (int c = 0; c < 3; c++)
            j.t[c] = m[12 + c];
        return j;
    }

    void Load(Springs& s, const uint8_t* b)
    {
        s.running = GetU32(b) != 0;
        s.acc = GetF32(b + 4);
        for (int i = 0; i < 4; i++)
            s.out[i] = GetF32(b + 8 + 4 * i);
        for (int k = 0; k < 3; k++)
        {
            const uint8_t* at = b + kBlocksAt + kBlockSize * k;
            Block& block = s.block[k];
            for (int q = 0; q < 3; q++)
            {
                block.anchor[q] = GetF32(at + 4 * q);
                block.pos[q] = GetF32(at + 12 + 4 * q);
                block.prev[q] = GetF32(at + 24 + 4 * q);
                block.vel[q] = GetF32(at + 36 + 4 * q);
                block.d[q] = GetF32(at + 48 + 4 * q);
            }
            block.counter = int32_t(GetU32(at + 60));
            block.c = GetF32(at + 64);
        }
    }

    void Store(const Springs& s, uint8_t* b)
    {
        PutU32(b, s.running ? 1 : 0);
        PutF32(b + 4, s.acc);
        for (int i = 0; i < 4; i++)
            PutF32(b + 8 + 4 * i, s.out[i]);
        for (int k = 0; k < 3; k++)
        {
            uint8_t* at = b + kBlocksAt + kBlockSize * k;
            const Block& block = s.block[k];
            for (int q = 0; q < 3; q++)
            {
                PutF32(at + 4 * q, block.anchor[q]);
                PutF32(at + 12 + 4 * q, block.pos[q]);
                PutF32(at + 24 + 4 * q, block.prev[q]);
                PutF32(at + 36 + 4 * q, block.vel[q]);
                PutF32(at + 48 + 4 * q, block.d[q]);
            }
            PutU32(at + 60, uint32_t(block.counter));
            PutF32(at + 64, block.c);
        }
        for (uint32_t o = kBlocksAt + 3 * kBlockSize; o < kStateSize; o += 4)
            PutU32(b + o, 0);
    }

    // sub_8248A730 at dt 0.5: a reset (sub_82489D30: the blocks zeroed, each anchor's place taken, the accumulator at 1)
    // where asked, the accumulator's whole steps, and the output between the last two steps by what it has left (0 or a
    // half: the place one step back, or halfway on).
    void Frame(Springs& s, const Joint joints[3])
    {
        bool ours = s.running && s.acc >= 0.0 && s.acc < 2.0;
        for (const Block& b : s.block)
            ours = ours && b.counter >= 0 && b.counter <= kHold;
        if (!ours)
        {
            s = Springs();
            for (int k = 0; k < 3; k++)
                AnchorOf(joints[k], kOffsets[k], s.block[k].anchor);
            s.acc = 1.0;
            s.running = true;
        }
        s.acc += kDt;
        const int steps = int(s.acc);
        s.acc -= steps;
        for (int i = 0; i < steps; i++)
            Step(s, joints);
        const auto between = [&](const Block& b, int q) { return b.prev[q] + s.acc * (b.pos[q] - b.prev[q]); };
        s.out[0] = between(s.block[0], 1);
        s.out[1] = between(s.block[1], 1);
        s.out[2] = between(s.block[2], 0);
        s.out[3] = between(s.block[2], 2);
        // A joint that isn't finite (the clamps would take a NaN for a bound, and its d and anchor would stay).
        bool finite = true;
        for (const double o : s.out)
            finite = finite && std::isfinite(o);
        for (const Block& b : s.block)
        {
            finite = finite && std::isfinite(b.c);
            for (int q = 0; q < 3; q++)
                finite = finite && std::isfinite(b.anchor[q]) && std::isfinite(b.pos[q]) && std::isfinite(b.prev[q]) && std::isfinite(b.vel[q]) &&
                    std::isfinite(b.d[q]);
        }
        if (!finite)
        {
            s = Springs();
            s.running = false;
        }
    }

    Blend Weights(double ya, double yb, double x, double z)
    {
        const double aa = std::fabs(ya), ab = std::fabs(yb), ax = std::fabs(x), az = std::fabs(z);
        Blend b;
        b.pattern[0] = tnmodel::kMotionRest;
        // Side A's down and up, then side B's: up where its spring is below 0 (a body dropping), as DOAX2 picks stream 5.
        b.pattern[1] = tnmodel::kMotionSides + (ya < 0.0 ? 1 : 0);
        b.pattern[2] = tnmodel::kMotionSides + 2 + (yb < 0.0 ? 1 : 0);
        b.pattern[3] = tnmodel::kMotionSway + (x >= 0.0 ? 0 : 1);
        b.pattern[4] = tnmodel::kMotionSway + (z > 0.0 ? 2 : 3);
        b.weight[0] = float(1.0 - aa - ab - ax - az);
        b.weight[1] = float(aa);
        b.weight[2] = float(ab);
        b.weight[3] = float(ax);
        b.weight[4] = float(az);
        return b;
    }
}
