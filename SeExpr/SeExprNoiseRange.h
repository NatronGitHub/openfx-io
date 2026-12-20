/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2026 The Natron Developers
 *
 * openfx-io is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * openfx-io is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with openfx-io.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

/*
 * The coordinates at which SeExpr's noise functions don't overflow their integer lattice index, for SeGrain and
 * SeNoise (SeExpr 2.11, src/SeExpr/SeNoise.cpp).
 *
 * - Noise (and so FBM and turbulence) converts the floor of each coordinate to an int and also uses that index + 1
 *   (:109-110, :126): defined for -2^31 <= x < 2^31 - 1. FBM samples the next octave at lacunarity * p + 1234
 *   (:207-210), and the 3-output noise the next output at p + 1000 (:168).
 * - Cell noise converts the floor of each coordinate to a uint32_t (:93): defined for 0 <= x < 2^32. For a negative
 *   coordinate this conversion is undefined behaviour ([conv.fpint]) inside libSeExpr, which the plug-ins can't avoid
 *   without changing the output of every negative cell (an upstream bug); the bounds below don't make it defined.
 *
 * Outside these bounds the plug-ins don't call the noise, and its value is 0 (as SupportExt's noise beyond kMaxCoord,
 * ofxsNoise.h). The bounds are the exact ones less one unit, kept against a fused multiply-add that would round
 * libSeExpr's arithmetic (FBM's octaves) differently from the plug-in's: every value that changes was undefined, or
 * within that unit of it.
 */

#ifndef IO_SeExprNoiseRange_h
#define IO_SeExprNoiseRange_h

namespace OFX::IO {

// The coordinates x at which an index is defined: lo <= x and x < hi (half-open)
struct SeExprNoiseBounds {
    double lo;
    double hi;
};

// Noise's int lattice index and index + 1: -2^31 <= x < 2^31 - 1, less one unit
inline constexpr SeExprNoiseBounds kSeExprLatticeBounds { -2147483648. + 1., 2147483647. - 1. };
// Cell noise's uint32_t index: x < 2^32, less one unit (a negative x stays undefined in libSeExpr: see above; the lower
// bound is the lattice's)
inline constexpr SeExprNoiseBounds kSeExprCellBounds { -2147483648. + 1., 4294967296. - 1. };

// Whether every coordinate of p is within bounds, with margin on both sides (false for NaN)
inline bool
seexprNoiseInRange(const double (&p)[3],
                   double margin = 0.,
                   const SeExprNoiseBounds& bounds = kSeExprLatticeBounds)
{
    for (const double x : p) {
        if (!((x - margin >= bounds.lo) && (x + margin < bounds.hi))) {
            return false;
        }
    }

    return true;
}

// The number of the first octaves of SeExpr's FBM (and turbulence) at p, at most octaves, whose coordinates are within
// the lattice bounds (seexprNoiseInRange(), with margin): 0 if p is not. The octave k + 1 is sampled at
// lacunarity * p_k + 1234, computed as FBM computes it (SeExpr 2.11, src/SeExpr/SeNoise.cpp:207-210).
inline int
seexprFBMOctavesInRange(const double (&p)[3],
                        int octaves,
                        double lacunarity,
                        double margin = 0.)
{
    double q[3] = { p[0], p[1], p[2] };
    for (int octave = 0; octave < octaves; ++octave) {
        if (!seexprNoiseInRange(q, margin)) {
            return octave;
        }
        for (double& v : q) {
            v *= lacunarity;
            v += 1234.;
        }
    }

    return octaves;
}

} // namespace OFX::IO

#endif // IO_SeExprNoiseRange_h
