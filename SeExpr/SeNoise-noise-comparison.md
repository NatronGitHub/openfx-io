# SeNoise and the reference host's Noise

How SeNoise ([`SeNoise.cpp`](SeNoise.cpp)) differs from the Noise node of the reference host, a Perlin-noise
compositor, and how to convert a setup between them. They can't match pixel for pixel, only statistically.

## What differs

| | SeNoise (SeExpr 2.11 `Noise`, `FBM`) | reference host |
|---|---|---|
| gradients | a table of 514 random unit gradients | Perlin's 12 edge vectors, of length √2 |
| fade curve | quintic, `6t⁵ − 15t⁴ + 10t³` | cubic, `3t² − 2t³` |
| fBm octaves | each octave's point is the previous one × lacunarity + 1234 | the previous one × lacunarity |

Only the integer lattice is shared: no offset or permutation makes the patterns match.
Both sum the octaves unnormalized: fBm is `Σ gainⁱ n(…)` and turbulence is `Σ gainⁱ |n(…)|`, for i from 0 to
octaves − 1. SeNoise computes `0.5 + 0.5·fbm` for Noise and FBM, and the raw sum for Turbulence. It writes that value
`n` as `src·(1 − n) + rampColor·n`, so the output is `n` only with Source empty or Replace on, Ramp Type None,
Color 1 white, Mix 1 and no mask (the defaults, without a Source). The corrections below assume these settings: do
any colouring or merging after them.

## Converting the parameters

| SeNoise (script name, default) | reference host | notes |
|---|---|---|
| Noise Type (`noiseType`, FBM): Noise / FBM / Turbulence | type fBm with octaves 1 / fBm / turbulence | Cell Noise, Voronoi and Colored Noise (`noiseColored`) have no equivalent |
| Noise Size (`noiseSize`, 350 × 350) | size | same value |
| Z0 (`noiseZ`, 0) and Z Slope (`noiseZSlope`, 0) | zoffset | the expression `z0 + frame*slope` |
| Octaves (`fbmOctaves`, 6), Lacunarity (`fbmLacunarity`, 2), Gain (`fbmGain`, 0.5) | octaves, lacunarity, gain | same values, with **nyquist off** |
| X Rotate (`XRotate`, 27), Y Rotate (`YRotate`, 27) | xrotate, yrotate | same values; not both 0 (see below) |
| Transform tab: translate, rotate, scale, skew, center | the same transform parameters | same values |
| Gamma (`gamma`) | gamma 1 | hidden and unused in SeNoise |

## Matching the variance at each scale

No change inside SeNoise is needed. The parameters above map 1:1: the octaves are uncorrelated on both hosts, and
the std ratio of fBm to one octave is 0.998–1.000 over 45 octave, gain and lacunarity settings. Only the amplitude
differs, and no SeNoise parameter scales the noise about its mean (Gain sets the ratio between octaves, Color 1 also
scales the mean), so one Grade after the noise corrects it.

For Noise and FBM, the reference host's noise is SeNoise's scaled by **k = 1.2099** about 0.5. Turbulence needs an
affine map per octave, `|n| → 1.2866·|n| − 0.0180`, because one factor can't match both its mean and its std; the
map matches both within 0.5 %. The inverses are derived from these maps. With S = Σ gainⁱ (i = 0 … octaves − 1;
1.96875 for 6 octaves at gain 0.5):

| noise type | Grade after SeNoise, to imitate the reference host | Grade after the reference host's Noise, to imitate SeNoise |
|---|---|---|
| Noise, FBM | multiply 1.2099, offset −0.10495 | multiply 0.8265, offset 0.0867 |
| Turbulence | multiply 1.2866, offset −0.0180·S | multiply 0.7772, offset 0.0140·S |

In every Grade:

- turn **Clamp Black off** (on by default): imitating the reference host, the scaled noise goes below 0, and the
  turbulence offset makes its darkest values slightly negative (an artefact of the fit);
- SeNoise also writes the noise into alpha, and Grade's Process A is off by default: turn it on if alpha is used.

**Output depth:** SeNoise doesn't clamp a float output, so the Grade recovers the whole range. Render SeNoise in
float: an 8- or 16-bit output is clamped to [0, 1], which both the unnormalized fBm sum and turbulence (up to S,
1.97 at the defaults) can leave. In 8 bits, the Grade also enlarges the quantization steps by the same factor, which
shows as banding.

**Where it doesn't hold:**

- **X and Y Rotate both 0:** the image plane is then a lattice plane, and k depends on z: 1.426 at z = 0, 1.193 at
  z = 0.25, 1.031 at z = 0.5. The plug-in's hint also warns against 0 and multiples of 90.
- **The reference host's nyquist on:** it drops the octaves above the pixel Nyquist frequency, and k falls to 1.138
  at size 5 (8 octaves, gain 0.7).
- **Histogram shape:** the scale matches the std, not the shape: the Kolmogorov–Smirnov distance after scaling is
  0.035 at 1 octave and 0.009 at 8 octaves (gain 0.7). An exact match needs a quantile transfer, not given here.

**Why 1.21:** the reference host's hash correlates the gradients of z-neighbours, which lowers its amplitude, so 1.21
is specific to that host, not to Perlin noise in general.

## How it was measured

Both hosts rendered 150 configurations (octaves, gain, lacunarity, size, z, 2D transforms, X/Y Rotate, nyquist) as
1920 × 1080 float images, 1,843 frames each. Pooled over 13 independent lattice samples, with block-bootstrap
intervals, **k = 1.2099 ± 0.0006 (95 %)**.
