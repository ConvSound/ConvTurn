# How ConvTurn moves a voice

ConvTurn models one pitched voice in a mono waveform. It subtracts the
estimated source harmonics and adds a shifted harmonic waveform. Breath,
consonants and other energy outside the model stay in the input path.
Separation errors can leave some original pitch audible.

```mermaid
flowchart TD
    X[Input block] --> A[Spacing and phase analysis]
    X --> M[Subtract source and add shifted target]
    A --> S[Source oscillator bank]
    A --> P[Cycle projection and modulation]
    S -->|Source| M
    S -->|Fallback| P
    A --> N[Auto note correction]
    N --> R[Pitch ratio]
    U[Manual control] --> R
    R --> C[Displacement clock]
    A --> C
    R --> G[Envelope gains]
    P --> G
    G --> T[Rotate target harmonics]
    C --> T
    T --> M
    M --> Y[Output block]
```

## Timing and control

Each call to [Stream.process](../src/convturn/streaming.py) or
[Engine::process](../cpp/src/engine.cpp) consumes 256 samples at 48 kHz and
returns the same time interval. Analysis can use the **entire current block**
and up to 1,792 earlier samples. No later block is needed. At phrase onset,
reliable detection can take several cycles.

Manual control is causal within the block. With identical audio, changing the
ratio from sample 100 onward must leave samples 0 through 99 unchanged. The
engine measures power on the uncolored target and advances the gain filters
and phase clock in sample order.

The block period is 5.33 ms. Execution time and buffering are separate.
The [VST3 adapter](vst3.md#timing-and-automation) queues one block per
channel and can split synthesis across host callbacks. At 48 kHz this
adds 256 samples of latency. At 44.1, 88.2 and 96 kHz the adapter also
accounts for the delay of the sample rate converters.

## Two estimates of the harmonics

The [analyzer](../src/convturn/_engine/_analysis.py) looks for repeatable
cycles and fits a time-varying spacing $f[n]$ in Hz. Integrating this spacing
gives a cycle coordinate. As pitch rises, a turn still spans one cycle but
occupies fewer samples.

The [source bank](../src/convturn/_engine/_bank.py) tracks complex harmonic
contributions $Z_k[n]$ with oscillators at integer multiples of the spacing.
It updates their coefficients from the prediction error. A smoothed estimate
also provides a fallback while the target model is acquiring the voice.

The [target estimator](../src/convturn/_engine/_pressure.py) compares
observations one cycle apart. At 16 anchors per block, it samples 768 phase
positions per turn and projects the resulting waveform onto harmonic orders. A
short prediction can close the right edge of the interpolation grid. Predicted
samples never enter the output directly. The
[native implementation](../cpp/src/pressure_kernels.hpp) expands each visited
quintic spline interval once per block. Overlapping blocks can revise both the
phase coordinates and the spline coefficients.

## Recovering modulation

With more than three cycles available, the
[modulation estimator](../src/convturn/_engine/_joint.py) uses two successive
differences of three observed turns. Each difference contributes 25 complex
Fourier coefficients. Given observations $b$, a difference model $M$ and
diagonal weights $V$ from measured power and a symmetric prior, the sideband
estimate is

$$
h = V M^{*} (M V M^{*} + 0.015 I)^{-1} b.
$$

The model uses 19 frequency offsets at each of 33 harmonic orders. The 50
observations alone cannot uniquely determine all 627 coefficients. The
measured power and the prior guide the estimate.

Real audio gives conjugate frequency pairs. After removing a common phase from
each model column, even and odd combinations decouple the equations into two
real systems of size 25. The estimator subtracts the estimated sideband
contribution from the measured carriers before adding the time-varying
sidebands back to the lowest eight orders.

## Moving pitch while retaining vocal color

For ratio $r[n]$, the common displacement clock advances by

$$
\theta[n+1] = \theta[n] + 2\pi f[n]\,(r[n]-1)/48000.
$$

Manual mode accepts a scalar or one ratio per sample. Speech correction
follows the observed pitch.
[Singing correction](../src/convturn/_engine/_center.py) estimates a note
center when the observations support vibrato. Both produce a ratio for the
current block.

Let $D_k[n]$ denote the target after envelope adjustment. Away from
transitions and support gates, the
[renderer](../src/convturn/_engine/_processor.py) computes

$$
y[n] = x[n] + \operatorname{Re}\sum_k
\left(D_k[n] e^{i k \theta[n]} - Z_k[n]\right).
$$

When $r[n] = 1$, the clock stops advancing. The accumulated phase
displacement $\theta[n]$ stays in effect, so returning Pitch to 0 st
after a shift can leave the harmonics out of phase with the original.
Bypass returns the input while the engine continues tracking the voice.

The [envelope stage](../src/convturn/_engine/_envelope.py) adjusts target gains to
keep broad spectral peaks near their original frequencies. It uses neighboring
harmonic evidence and constrains changes in the distribution of upper-band
energy within a cycle.

## Transitions and scope

At attacks and releases, local energy and cycle agreement limit the shifted
contribution. When spacing changes, matching orders can carry state across the
transition. Sparse harmonics, abrupt onsets and overlapping voices can still
confuse the estimator.

The [Python clip API](../src/convturn/__init__.py) uses this engine for Auto
and pitch ratios from 0.8 to 1.2 at 44.1 or 48 kHz, resampling 44.1 kHz
internally. Wider shifts and other supported rates use a separate
[frame-based renderer](../src/convturn/_hybrid.py). Singing mode requires 44.1
or 48 kHz.
