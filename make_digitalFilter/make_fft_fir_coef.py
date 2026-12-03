import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING

import matplotlib as mpl
import matplotlib.pyplot as plt
import numpy as np
from scipy import signal

if TYPE_CHECKING:
    import numpy.typing as npt
    from matplotlib.figure import Figure

type FloatArray = npt.NDArray[np.float64]
type Float32Array = npt.NDArray[np.float32]


# Input samples per block. Each phase is convolved by overlap-add with one FFT
# of FFT_LEN = 2 * BLOCK_LEN points, so a phase can have at most BLOCK_LEN taps.
# A longer filter needs a larger BLOCK_LEN (more latency and larger buffers).
# The filters below need about 140 taps per phase.
BLOCK_LEN = 256
FFT_LEN = 2 * BLOCK_LEN

# Passband edge as a fraction of the input Nyquist frequency (see Spec)
PASS_EDGE_RATIO = 0.9
# Stopband attenuation target of the float64 design (see remez_design). Rounding
# the coefficients to float32 makes it smaller, and how much depends on the
# input position in the block (see implemented_taps). The worst over the
# positions is only measured, and written to the generated source.
# The firmware convolves with float32 FFTs, whose rounding error makes the
# stopband of the output smaller still. With an impulse at each input position
# in the block, the stop attenuation of the output (the block and the next one)
# was 134.0-137.8 dB for the x8 filters and 132.9-136.8 dB for the x4 filters
# (measured by running the firmware's convolution with the CMSIS-DSP FFT on an
# emulated Cortex-M33). The design goes beyond that so that it adds little to
# it.
DEFAULT_ATTEN_DB = 145.0

FREQZ_POINTS = 65536

# Passband ripple target: +-PASS_RIPPLE_DB around the center gain (see
# pass_ripple_db). The tap count of an equiripple design depends on the product
# of the passband and stopband deviations, so allowing this ripple needs fewer
# taps than making the passband deviation as small as the stopband one. The
# ripple appears as pre/post echoes of at most about 20 * log10(deviation / 2):
# -85 dB for 0.001 dB.
PASS_RIPPLE_DB = 0.001


@dataclass(frozen=True)
class Spec:
    fs_out: float
    up_ratio: int
    atten_db: float = DEFAULT_ATTEN_DB

    @property
    def fs_in(self) -> float:
        return self.fs_out / self.up_ratio

    # The stopband starts at the input Nyquist frequency, so that every image of
    # the input band is rejected
    @property
    def f_stop(self) -> float:
        return self.fs_in / 2.0

    @property
    def f_pass(self) -> float:
        return PASS_EDGE_RATIO * self.f_stop

    @property
    def name(self) -> str:
        return f"in{round(self.fs_in)}_to_{int(self.fs_out)}_u{self.up_ratio}"


@dataclass(frozen=True, eq=False)
class FftProfile:
    spec: Spec
    # The input position in the block with the worst stop attenuation, and the
    # response to an input sample there with the float32 coefficients (see
    # implemented_taps)
    position: int
    implemented_taps: FloatArray
    taps_count: int
    phase_len: int
    # Measured with the float64 design
    design_stop_att: float
    # Measured with the float32 coefficients, at the worst input position
    stop_att: float
    h_fft: Float32Array


# A filter drawn in one figure
@dataclass(frozen=True, eq=False)
class PlotGroup:
    label: str
    fs_in: float
    fs_out: float
    f_pass: float
    f_stop: float
    up_ratio: int
    # The response to an input sample at `position` in the block (see
    # implemented_taps): the filter's taps are the taps_count samples from
    # position * up_ratio, the rest is rounding noise
    position: int
    taps: FloatArray
    taps_count: int


# Core0 upsampling filters from the USB input rates (44.1/48/88.2/96 kHz) to
# 352.8/384 kHz.
# The filter name (and thus the exported C symbol fft_fir_profile_<name>,
# referenced from src/fft_fir_core0.c) is derived from the filter *type* only:
#   in<fs_in>_to_<fs_out>_u<up_ratio>
# so changing pass/stop bands or attenuation never breaks the firmware sources.
#   fs_out    : output sample rate [Hz]
#   up_ratio  : interpolation factor
# The band edges follow from the input rate (see Spec).
CORE0_SPECS = [
    Spec(fs_out=352800.0, up_ratio=8),
    Spec(fs_out=352800.0, up_ratio=4),
    Spec(fs_out=384000.0, up_ratio=8),
    Spec(fs_out=384000.0, up_ratio=4),
]


def align_to_multiple(value: int, step: int) -> int:
    if value % step == 0:
        return value
    return value + (step - (value % step))


# The magnitude response over the band from f_from to f_to: at the freqz grid
# points in the band, and at both ends.
# An equiripple design reaches its ripple at the band edges themselves, but the
# grid holds an edge only if the edge happens to lie on it, and stops short of
# the output Nyquist frequency, so the ends are evaluated as points of their
# own. Their values are added without comparing the frequencies freqz returns,
# which are converted from radians and may miss the ends by a rounding error.
def band_magnitude(
    taps: FloatArray, fs_out: float, f_from: float, f_to: float
) -> FloatArray:
    w, h = signal.freqz(taps, worN=FREQZ_POINTS, fs=fs_out)
    _, h_ends = signal.freqz(taps, worN=np.array([f_from, f_to]), fs=fs_out)
    in_band = (w >= f_from) & (w <= f_to)
    return np.abs(np.concatenate([h[in_band], h_ends]))


def stop_atten_db(taps: FloatArray, fs_out: float, f_stop: float) -> float:
    stop_mag = np.max(band_magnitude(taps, fs_out, f_stop, fs_out / 2.0))
    dc_gain = abs(np.sum(taps))
    if stop_mag <= 0:
        return 999.0
    return float(20.0 * np.log10(dc_gain / stop_mag))


def pass_ripple_db(taps: FloatArray, fs_out: float, f_pass: float) -> float:
    # The +- ripple around the center gain: half the peak-to-peak ripple.
    # The DC gain lies on a ripple peak or dip, but the firmware normalizes the
    # gain, so only the peak-to-peak ripple matters.
    pass_mag = band_magnitude(taps, fs_out, 0.0, f_pass)
    if np.min(pass_mag) <= 0:
        return 999.0
    return float(10.0 * np.log10(np.max(pass_mag) / np.min(pass_mag)))


def find_half_gain_freq_db(
    taps: FloatArray, fs_out: float, f_from: float, f_to: float
) -> float | None:
    w, h = signal.freqz(taps, worN=FREQZ_POINTS, fs=fs_out)
    mask = (w >= f_from) & (w <= f_to)
    wm = w[mask]
    hm = np.abs(h[mask])
    half = 0.5 * abs(np.sum(taps))
    below = np.nonzero(hm <= half)[0]
    if below.size == 0:
        return None
    i = int(below[0])
    if i == 0:
        return float(wm[0])
    h0, h1 = hm[i - 1], hm[i]
    if h0 == h1:
        return float(wm[i])
    frac = (h0 - half) / (h0 - h1)
    return float(wm[i - 1] + frac * (wm[i] - wm[i - 1]))


def design_meets_spec(taps: FloatArray, spec: Spec) -> bool:
    # The float64 design, not the float32 coefficients (see remez_design)
    return meets_spec(
        stop_atten_db(taps, spec.fs_out, spec.f_stop),
        pass_ripple_db(taps, spec.fs_out, spec.f_pass),
        spec,
    )


def measure_implemented(h_fft: Float32Array, spec: Spec) -> tuple[float, int]:
    # The worst stop attenuation with the float32 FFT coefficients over the input
    # positions in the block (see implemented_taps), and its position. The
    # rounding error of the firmware's FFTs is not included (see
    # DEFAULT_ATTEN_DB).
    stop_atts = [
        stop_atten_db(implemented_taps(h_fft, position), spec.fs_out, spec.f_stop)
        for position in range(BLOCK_LEN)
    ]
    position = int(np.argmin(stop_atts))
    return stop_atts[position], position


def normalize_dc_gain(taps: FloatArray, up_ratio: int) -> FloatArray:
    # Scale so that the DC gain is up_ratio, i.e. the phases average unity DC
    # gain, so that the firmware needs no gain correction
    return taps * (up_ratio / np.sum(taps))


def meets_spec(stop_att: float, ripple_db: float, spec: Spec) -> bool:
    return stop_att >= spec.atten_db and ripple_db <= PASS_RIPPLE_DB


def pass_deviation() -> float:
    # The deviation d whose ripple (1 + d) / (1 - d) is +-PASS_RIPPLE_DB
    ratio = float(10.0 ** (PASS_RIPPLE_DB / 10.0))
    return (ratio - 1.0) / (ratio + 1.0)


def stop_deviation(spec: Spec) -> float:
    return float(10.0 ** (-spec.atten_db / 20.0))


def estimate_phase_len(spec: Spec) -> int:
    # Kaiser's estimate of the equiripple filter length
    width = (spec.f_stop - spec.f_pass) / spec.fs_out
    deviations = pass_deviation() * stop_deviation(spec)
    taps = (-10.0 * np.log10(deviations) - 13.0) / (14.6 * width) + 1.0
    return int(np.ceil(taps / spec.up_ratio))


def remez_taps(spec: Spec, phase_len: int) -> FloatArray | None:
    # Parks-McClellan optimal design: band edges are taken from the spec
    # exactly, so the transition band lands where it was configured.
    # The weights make the passband deviation pass_deviation() when the stopband
    # deviation is stop_deviation(spec).
    try:
        taps = signal.remez(
            phase_len * spec.up_ratio,
            [0.0, spec.f_pass, spec.f_stop, spec.fs_out / 2.0],
            [1.0, 0.0],
            weight=[1.0, pass_deviation() / stop_deviation(spec)],
            fs=spec.fs_out,
        )
    except ValueError:
        # remez failed to converge
        return None
    return normalize_dc_gain(taps, spec.up_ratio)


def remez_design(spec: Spec, max_phase_len: int) -> FloatArray | None:
    # The smallest phase length that meets the spec: from the estimate, step one
    # tap per phase up until the spec is met, then down while it is met.
    # A longer optimal filter is never worse, since a shorter one padded with
    # zeros is one of its candidates, so once a design misses the spec, every
    # shorter one does too. This holds for the float64 design, which is what the
    # search measures, but not for the float32 coefficients: the rounding error
    # varies from one length to another, so a longer filter may be worse after
    # the rounding. A length where remez fails to converge tells nothing,
    # though, so it is skipped in either direction instead of ending the
    # search. remez fails to converge for a filter much longer than needed, so
    # the search does not start from max_phase_len.
    # None if remez does not converge, else the taps and whether they meet the
    # spec
    def evaluate(phase_len: int) -> tuple[FloatArray, bool] | None:
        taps = remez_taps(spec, phase_len)
        if taps is None:
            return None
        return taps, design_meets_spec(taps, spec)

    start = min(max(1, estimate_phase_len(spec)), max_phase_len)
    found = None
    for phase_len in range(start, max_phase_len + 1):
        result = evaluate(phase_len)
        if result is not None and result[1]:
            found = phase_len, result[0]
            break
    if found is None:
        return None
    found_len, taps = found
    for phase_len in range(found_len - 1, 0, -1):
        result = evaluate(phase_len)
        if result is None:
            continue
        if not result[1]:
            break
        taps = result[0]
    return taps


def prewarp_firwin(
    taps_count: int, fs_out: float, f_pass: float, f_stop: float, beta: float
) -> FloatArray:
    # The firwin cutoff is the -6 dB point of the response, i.e. the center of
    # the transition band, while the spec defines the passband/stopband edges.
    # Pre-warp the cutoff with a bisection so that the measured half-gain
    # frequency matches the transition-band center.
    center = 0.5 * (f_pass + f_stop)
    lo, hi = f_pass, f_stop
    c = center
    taps = signal.firwin(taps_count, c, window=("kaiser", beta), fs=fs_out)
    for _ in range(12):
        f6 = find_half_gain_freq_db(
            taps, fs_out, max(1.0, f_pass * 0.5), min(f_stop * 2.0, fs_out / 2.0)
        )
        if f6 is None:
            break
        if abs(f6 - center) <= fs_out / FREQZ_POINTS:
            break
        if f6 < center:
            lo = c
        else:
            hi = c
        c = 0.5 * (lo + hi)
        taps = signal.firwin(taps_count, c, window=("kaiser", beta), fs=fs_out)
    return taps


def window_design(spec: Spec, max_phase_len: int) -> FloatArray | None:
    # Fallback design path: Kaiser window method with pre-warped cutoff,
    # scanning the tap count up to the block-length budget.
    # The stopband attenuation of a Kaiser window design is set mainly by beta,
    # so with a fixed beta more taps soon stop adding attenuation. For each tap
    # count, beta is taken for the attenuation that the count reaches over the
    # transition band, so that more taps keep adding attenuation.
    fs_out, f_pass, f_stop, up_ratio = (
        spec.fs_out,
        spec.f_pass,
        spec.f_stop,
        spec.up_ratio,
    )
    max_taps = up_ratio * max_phase_len
    norm_width = (f_stop - f_pass) / (fs_out / 2.0)
    taps_guess, _ = signal.kaiserord(spec.atten_db, norm_width)
    taps_guess = align_to_multiple(max(2, int(taps_guess)), up_ratio)
    taps_guess = min(taps_guess, max_taps)

    for taps_count in range(taps_guess, max_taps + 1, up_ratio):
        beta = signal.kaiser_beta(signal.kaiser_atten(taps_count, norm_width))
        taps = normalize_dc_gain(
            prewarp_firwin(taps_count, fs_out, f_pass, f_stop, beta), up_ratio
        )
        if design_meets_spec(taps, spec):
            return taps
    return None


def design_filter(spec: Spec) -> FloatArray | None:
    # Each phase has to fit in one FFT (see BLOCK_LEN)
    result = remez_design(spec, BLOCK_LEN)
    if result is None:
        result = window_design(spec, BLOCK_LEN)
    return result


def pack_rfft(spectrum: npt.NDArray[np.complex128]) -> Float32Array:
    # The layout of arm_rfft_fast_f32: Re[0], Re[N/2], then Re[k], Im[k] for
    # k = 1 .. N/2 - 1
    half = spectrum.shape[0] - 1
    packed = np.zeros(2 * half, dtype=np.float32)
    packed[0] = spectrum[0].real
    packed[1] = spectrum[half].real
    packed[2::2] = spectrum[1:half].real
    packed[3::2] = spectrum[1:half].imag
    return packed


def unpack_rfft(packed: Float32Array) -> npt.NDArray[np.complex128]:
    # Inverse of pack_rfft
    half = packed.shape[0] // 2
    spectrum = np.zeros(half + 1, dtype=np.complex128)
    spectrum[0] = packed[0]
    spectrum[half] = packed[1]
    spectrum[1:half] = packed[2::2].astype(np.float64) + 1j * packed[3::2].astype(
        np.float64
    )
    return spectrum


def build_phase_fft(taps: FloatArray, up_ratio: int) -> Float32Array:
    # Each phase's taps zero-padded to FFT_LEN and transformed. The FFT is
    # computed in float64 and rounded to float32 only once at the end.
    phase_len = taps.shape[0] // up_ratio
    if taps.shape[0] % up_ratio != 0 or not 0 < phase_len <= BLOCK_LEN:
        raise ValueError("each phase must have 1 to BLOCK_LEN taps")
    h_fft = np.zeros((up_ratio, FFT_LEN), dtype=np.float32)
    for phase in range(up_ratio):
        padded = np.zeros(FFT_LEN)
        padded[:phase_len] = taps[phase::up_ratio]
        h_fft[phase] = pack_rfft(np.fft.rfft(padded))
    return h_fft


def implemented_taps(h_fft: Float32Array, position: int = 0) -> FloatArray:
    # The response of the float32 spectra the firmware uses to an input sample at
    # `position` in the block: the output of the block and the next one, from the
    # start of the block. The spectra are transformed back in float64, so without
    # the rounding error of the firmware's FFTs.
    # Rounding the spectra to float32 spreads small errors over the whole FFT
    # length, so each phase keeps all FFT_LEN samples. The firmware's FFTs
    # convolve circularly, so the last `position` samples of each phase wrap
    # around to the start of the block, before the sample's own output at
    # position * up_ratio. The response, and with it the stop attenuation,
    # therefore depends on the position: only at position 0 is it the impulse
    # response of the spectra.
    up_ratio = h_fft.shape[0]
    taps = np.zeros(up_ratio * FFT_LEN)
    for phase in range(up_ratio):
        impulse = np.fft.irfft(unpack_rfft(h_fft[phase]), FFT_LEN)
        taps[phase::up_ratio] = np.roll(impulse, position)
    return taps


def format_c_array(
    values: Float32Array, indent: str = "    ", per_line: int = 4
) -> str:
    flat = values.flatten()
    lines = []
    for i in range(0, flat.shape[0], per_line):
        chunk = flat[i : i + per_line]
        line = indent + ", ".join(f"{v:.9e}f" for v in chunk)
        lines.append(line)
    return ",\n".join(lines)


def add_profiles(specs: list[Spec]) -> list[FftProfile]:
    profiles = []
    for spec in specs:
        taps = design_filter(spec)
        if taps is None:
            raise RuntimeError(
                f"{spec.name}: {spec.atten_db} dB is not reached within "
                f"{BLOCK_LEN} taps per phase"
            )
        h_fft = build_phase_fft(taps, spec.up_ratio)
        # The phases average unity DC gain (bin 0 of each spectrum) after the
        # rounding to float32 too
        dc_gain = float(np.mean(h_fft[:, 0]))
        if abs(dc_gain - 1.0) > 1e-6:
            raise RuntimeError(f"{spec.name}: DC gain {dc_gain} is not 1")
        stop_att, position = measure_implemented(h_fft, spec)
        profiles.append(
            FftProfile(
                spec=spec,
                position=position,
                implemented_taps=implemented_taps(h_fft, position),
                taps_count=taps.shape[0],
                phase_len=taps.shape[0] // spec.up_ratio,
                design_stop_att=stop_atten_db(taps, spec.fs_out, spec.f_stop),
                stop_att=stop_att,
                h_fft=h_fft,
            )
        )
    return profiles


# ---------------------------------------------------------------------------
# Frequency response plots / CSV export
# ---------------------------------------------------------------------------


def collect_plot_groups(profiles: list[FftProfile]) -> list[PlotGroup]:
    return [
        PlotGroup(
            label=p.spec.name,
            fs_in=p.spec.fs_in,
            fs_out=p.spec.fs_out,
            f_pass=p.spec.f_pass,
            f_stop=p.spec.f_stop,
            up_ratio=p.spec.up_ratio,
            position=p.position,
            taps=p.implemented_taps,
            taps_count=p.taps_count,
        )
        for p in profiles
    ]


def filter_plot_groups(groups: list[PlotGroup], patterns: list[str]) -> list[PlotGroup]:
    if not patterns:
        return groups
    return [g for g in groups if any(pat in g.label for pat in patterns)]


# zoom_stop_hz in the CSV metadata
def group_zoom_stop_hz(group: PlotGroup) -> float:
    return min(group.fs_out / 2.0, max(group.f_stop * 3.0, group.f_pass * 3.0))


# The range of the zoomed gain plot: the transition band and the lower edge of
# the first image of the passband, with one transition width on each side
def group_zoom_range_hz(group: PlotGroup) -> tuple[float, float]:
    width = group.f_stop - group.f_pass
    return group.f_pass - width, group.fs_in - group.f_pass + width


def compute_response(
    group: PlotGroup,
) -> tuple[FloatArray, FloatArray, FloatArray]:
    w, h = signal.freqz(group.taps, worN=FREQZ_POINTS, fs=group.fs_out)
    pass_mask = w <= group.f_pass
    ref = np.max(np.abs(h[pass_mask])) if np.any(pass_mask) else 1.0
    ref = ref if ref > 0 else 1.0
    gain_db = 20.0 * np.log10(np.maximum(np.abs(h) / ref, 1e-12))
    phase_deg = np.degrees(np.unwrap(np.angle(h)))
    return w, gain_db, phase_deg


def plot_response_group(group: PlotGroup) -> Figure:
    # Gain and its zoom on the top row, the impulse response across the bottom
    fig = plt.figure(figsize=(12, 7), tight_layout=True)
    grid = fig.add_gridspec(2, 2)
    ax_gain = fig.add_subplot(grid[0, 0])
    ax_gain_zoom = fig.add_subplot(grid[0, 1])
    ax_impulse = fig.add_subplot(grid[1, :])
    fs = group.fs_out
    zoom_start, zoom_stop = group_zoom_range_hz(group)

    # The stopband edge has to be at or above the input Nyquist frequency, and
    # at or below the lower edge of the first image of the passband. The stop
    # line is drawn last to stay visible where it coincides with either.
    references = [
        (group.f_pass, "g", ":", "pass"),
        (group.fs_in / 2.0, "k", "--", "input Nyquist"),
        (group.fs_in - group.f_pass, "m", "--", "first image"),
        (group.f_stop, "r", ":", "stop"),
    ]
    for ax in (ax_gain, ax_gain_zoom):
        for freq, color, style, name in references:
            ax.axvline(
                freq, color=color, lw=0.8, ls=style, label=f"{name} {int(freq)} Hz"
            )

    w, gain_db, _ = compute_response(group)
    ax_gain.plot(w, gain_db, color="C0")
    zoom_mask = (w >= zoom_start) & (w <= zoom_stop)
    ax_gain_zoom.plot(w[zoom_mask], gain_db[zoom_mask], color="C0")

    for ax in (ax_gain, ax_gain_zoom):
        ax.set_ylim(-200, 10)
        ax.set_ylabel("Gain [dB]")
        ax.set_xlabel("Frequency [Hz]")
        ax.grid(visible=True, which="both", lw=0.3)
    ax_gain_zoom.set_xlim(zoom_start, zoom_stop)

    ax_gain.set_title(
        f"{group.label} (fs={int(fs)} Hz, worst input position {group.position})"
    )
    ax_gain_zoom.set_title(f"zoom {int(zoom_start)}..{int(zoom_stop)} Hz")
    # The lower left is below the passband, so the legend hides no curve
    ax_gain_zoom.legend(loc="lower left", fontsize="small")

    start = group.position * group.up_ratio
    impulse = group.taps[start : start + group.taps_count]
    time_ms = np.arange(impulse.shape[0]) / fs * 1e3
    ax_impulse.plot(time_ms, impulse, color="C0", lw=0.8)
    ax_impulse.set_xlim(0, time_ms[-1])
    ax_impulse.set_ylabel("Amplitude")
    ax_impulse.set_xlabel("Time [ms]")
    ax_impulse.set_title(f"impulse response ({group.taps_count} taps)")
    ax_impulse.grid(visible=True, which="both", lw=0.3)

    return fig


def sanitize_filename(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9_.+-]", "_", name)


def write_group_csv(group: PlotGroup, path: Path) -> None:
    w, gain_db, phase_deg = compute_response(group)
    data = np.column_stack([w, gain_db, phase_deg])
    header = ["freq_hz", "gain_db", "phase_deg"]
    meta = (
        f"# label={group.label} fs_out_hz={group.fs_out:.1f} "
        f"passband_hz={group.f_pass:.1f} stopband_hz={group.f_stop:.1f} "
        f"zoom_stop_hz={group_zoom_stop_hz(group):.1f} "
        f"input_position={group.position}"
    )
    with path.open("w", encoding="utf-8", newline="\n") as f:
        f.write(meta + "\n")
        np.savetxt(
            f, data, fmt="%.6f", delimiter=",", header=",".join(header), comments=""
        )
    print(f"saved {path}")


def plot_filters(profiles: list[FftProfile], args: argparse.Namespace) -> None:
    groups = collect_plot_groups(profiles)
    groups = filter_plot_groups(groups, args.filter)
    if not groups:
        print("no filter matched --filter patterns", file=sys.stderr)
        return

    if args.save_csv:
        csv_dir = Path(args.save_csv)
        csv_dir.mkdir(parents=True, exist_ok=True)
        for group in groups:
            write_group_csv(group, csv_dir / f"{sanitize_filename(group.label)}.csv")

    if not (args.plot or args.save_fig):
        return

    if not args.plot:
        mpl.use("Agg")

    fig_dir = Path(args.save_fig) if args.save_fig else None
    if fig_dir is not None:
        fig_dir.mkdir(parents=True, exist_ok=True)
    for group in groups:
        fig = plot_response_group(group)
        if fig_dir is not None:
            path = fig_dir / f"{sanitize_filename(group.label)}.png"
            fig.savefig(path, dpi=150)
            print(f"saved {path}")
        if not args.plot:
            plt.close(fig)
    if args.plot:
        plt.show()


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Generate FFT-based polyphase FIR coefficients (src/fft_fir_coef.[ch])."
    )
    parser.add_argument(
        "--plot",
        action="store_true",
        help="show frequency response (gain/phase) figures interactively",
    )
    parser.add_argument(
        "--save-fig",
        metavar="DIR",
        help="save frequency response figures as PNG into DIR",
    )
    parser.add_argument(
        "--save-csv",
        metavar="DIR",
        help="export frequency response figure data (gain/phase vs frequency) as CSV into DIR",
    )
    parser.add_argument(
        "--plot-only", action="store_true", help="do not write src/fft_fir_coef.[ch]"
    )
    parser.add_argument(
        "--filter",
        action="append",
        default=[],
        metavar="SUBSTR",
        help="only plot filters whose name contains SUBSTR (repeatable, e.g. --filter to_352800)",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> None:
    args = parse_args(argv)

    out_dir = Path(__file__).resolve().parent.parent / "src"
    out_dir.mkdir(parents=True, exist_ok=True)
    header_path = out_dir / "fft_fir_coef.h"
    source_path = out_dir / "fft_fir_coef.c"

    profiles = add_profiles(CORE0_SPECS)

    if not args.plot_only:
        write_coefficient_files(header_path, source_path, profiles)

    if args.plot or args.save_fig or args.save_csv:
        plot_filters(profiles, args)


def write_coefficient_files(
    header_path: Path, source_path: Path, profiles: list[FftProfile]
) -> None:
    if FFT_LEN & (FFT_LEN - 1) != 0:
        raise ValueError(f"FFT length {FFT_LEN} must be a power of two")
    max_up_ratio = max(profile.spec.up_ratio for profile in profiles)

    with header_path.open("w", encoding="utf-8", newline="\n") as hf:
        hf.write("/*\n")
        hf.write(" * Auto-generated by make_digitalFilter/make_fft_fir_coef.py\n")
        hf.write(" */\n\n")
        hf.write("#ifndef FFT_FIR_COEF_H_\n")
        hf.write("#define FFT_FIR_COEF_H_\n\n")
        hf.write("#include <stdint.h>\n\n")
        hf.write("// 1ブロックの入力の長さ 位相ごとのタップはこれ以下\n")
        hf.write(
            f"static constexpr uint32_t FFT_FIR_BLOCK_LEN = UINT32_C({BLOCK_LEN});\n"
        )
        hf.write("// FFTの長さ(2のべき乗)\n")
        hf.write(
            "static constexpr uint32_t FFT_FIR_FFT_LEN = "
            "FFT_FIR_BLOCK_LEN * UINT32_C(2);\n"
        )
        hf.write(
            "static constexpr uint32_t FFT_FIR_MAX_UP_RATIO = "
            f"UINT32_C({max_up_ratio});\n"
        )
        hf.write(
            "static constexpr uint32_t FFT_FIR_MAX_OUTPUT = "
            "FFT_FIR_BLOCK_LEN * FFT_FIR_MAX_UP_RATIO;\n\n"
        )
        hf.write("typedef struct\n{\n")
        hf.write("    uint32_t fs_out_hz;\n")
        hf.write("    uint32_t passband_hz;\n")
        hf.write("    uint32_t stopband_hz;\n")
        hf.write("    uint16_t up_ratio;\n")
        hf.write("    uint16_t phase_len;\n")
        hf.write("    uint16_t taps;\n")
        hf.write(
            "    // 位相ごとのタップを0で埋めてFFT_FIR_FFT_LENの長さにしてFFTし、"
            "arm_rfft_fast_f32の出力と同じ形式で並べたもの\n"
        )
        hf.write("    // 位相ごとのDCゲインの平均は1にしてある\n")
        hf.write("    const float *h_fft;\n")
        hf.write("} FFT_FIR_PROFILE;\n\n")

        for profile in profiles:
            hf.write(f"extern const float fft_fir_h_{profile.spec.name}[];\n")
        hf.write("\n")
        for profile in profiles:
            hf.write(
                f"extern const FFT_FIR_PROFILE fft_fir_profile_{profile.spec.name};\n"
            )
        hf.write("\n#endif\n")

    with source_path.open("w", encoding="utf-8", newline="\n") as cf:
        cf.write("/*\n")
        cf.write(" * Auto-generated by make_digitalFilter/make_fft_fir_coef.py\n")
        cf.write(" */\n\n")
        cf.write('#include "fft_fir_coef.h"\n\n')
        for profile in profiles:
            name_id = profile.spec.name
            cf.write(
                f"/* {name_id}: taps={profile.taps_count}, "
                f"phase_len={profile.phase_len}, "
                f"stop_att={profile.design_stop_att:.2f} dB (float64 design), "
                f"{profile.stop_att:.2f} dB (float32 coefficients, worst of the "
                f"{BLOCK_LEN} input positions in a block) */\n"
            )
            cf.write(f"const float fft_fir_h_{name_id}[] = {{\n")
            cf.write(format_c_array(profile.h_fft))
            cf.write("\n};\n\n")

        for profile in profiles:
            spec = profile.spec
            name_id = spec.name
            cf.write(f"const FFT_FIR_PROFILE fft_fir_profile_{name_id} = {{\n")
            cf.write(f"    .fs_out_hz = UINT32_C({int(spec.fs_out)}),\n")
            # The band edges are computed, so round instead of truncating
            cf.write(f"    .passband_hz = UINT32_C({round(spec.f_pass)}),\n")
            cf.write(f"    .stopband_hz = UINT32_C({round(spec.f_stop)}),\n")
            cf.write(f"    .up_ratio = UINT16_C({spec.up_ratio}),\n")
            cf.write(f"    .phase_len = UINT16_C({profile.phase_len}),\n")
            cf.write(f"    .taps = UINT16_C({profile.taps_count}),\n")
            cf.write(f"    .h_fft = fft_fir_h_{name_id},\n")
            cf.write("};\n\n")


if __name__ == "__main__":
    main()
