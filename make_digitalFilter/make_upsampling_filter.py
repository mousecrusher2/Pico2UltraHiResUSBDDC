import argparse
from dataclasses import dataclass
from itertools import batched
from typing import TYPE_CHECKING, Literal

import matplotlib.pyplot as plt
import numpy as np
from scipy import interpolate, signal

if TYPE_CHECKING:
    import numpy.typing as npt
    from matplotlib.axes import Axes

type FloatArray = npt.NDArray[np.float64]
type IirType = Literal["butter", "cheby1", "cheby2", "ellip"]


# フィルタの基本条件
@dataclass(frozen=True, kw_only=True)
class FilterSpec:
    fs: int  # アップサンプリング前の周波数[Hz]
    upsampling_ratio: int  # アップサンプリング倍率
    time_impulse_simu: float = 0.0012  # インパルス応答解析時間[s]

    @property
    def fs_out(self) -> int:
        return self.fs * self.upsampling_ratio


# バイクワッドフィルタ(IIR)のパラメータ
@dataclass(frozen=True, kw_only=True)
class BiquadSpec(FilterSpec):
    wp_ratio: float  # 通過域遮断周波数(fsに対する比)
    ws_ratio: float  # 阻止域遮断周波数(fsに対する比)
    gpass: float = 0.5  # 通過域最大損失量[dB]
    gstop: float  # 阻止域最小減衰量[dB]
    ftype: IirType = "cheby2"  # フィルタタイプ(チェビシェフ2型)


# FIRフィルタのパラメータ
@dataclass(frozen=True, kw_only=True)
class FirSpec(FilterSpec):
    n_tap: int  # 設計時のタップ数(最小位相では変換後に約半分になる)
    kaiser_window: float  # カイザー窓の大きさ
    freq_cutoff: float  # カットオフ周波数[Hz]
    minimum_phase: bool = False  # 最小位相FIRに変換するか


SPECS: dict[str, BiquadSpec | FirSpec] = {
    "bq_192k_to_384k": BiquadSpec(
        fs=192000, upsampling_ratio=2, wp_ratio=0.12, ws_ratio=0.45, gstop=150
    ),
    "bq_384k_to_768k": BiquadSpec(
        fs=384000, upsampling_ratio=2, wp_ratio=0.055, ws_ratio=0.45, gstop=230
    ),
    "bq_384k_to_1536k": BiquadSpec(
        fs=384000, upsampling_ratio=4, wp_ratio=0.055, ws_ratio=0.57, gstop=140
    ),
    "fir_linphase_48k_to_192k": FirSpec(
        fs=48000,
        upsampling_ratio=4,
        n_tap=128,
        kaiser_window=15000,
        freq_cutoff=23520,
    ),
    "fir_linphase_48k_to_384k": FirSpec(
        fs=48000,
        upsampling_ratio=8,
        n_tap=256,
        kaiser_window=14000,
        freq_cutoff=23000,
    ),
    "fir_linphase_96k_to_192k": FirSpec(
        fs=96000,
        upsampling_ratio=2,
        n_tap=48,
        kaiser_window=40000,
        freq_cutoff=24000,
    ),
    "fir_linphase_192k_to_384k": FirSpec(
        fs=192000,
        upsampling_ratio=2,
        n_tap=56,
        kaiser_window=70000,
        freq_cutoff=48000,
    ),
    "fir_minphase_48k_to_192k": FirSpec(
        fs=48000,
        upsampling_ratio=4,
        n_tap=256,
        kaiser_window=15000,
        freq_cutoff=23520,
        minimum_phase=True,
    ),
    "fir_minphase_96k_to_192k": FirSpec(
        fs=96000,
        upsampling_ratio=2,
        n_tap=96,
        kaiser_window=42000,
        freq_cutoff=24000,
        minimum_phase=True,
    ),
    "fir_minphase_192k_to_384k": FirSpec(
        fs=192000,
        upsampling_ratio=2,
        n_tap=128,
        kaiser_window=85000,
        freq_cutoff=48000,
        minimum_phase=True,
        time_impulse_simu=0.0006,
    ),
}


def design_biquad(spec: BiquadSpec) -> FloatArray:
    return signal.iirdesign(
        spec.fs * spec.wp_ratio,
        spec.fs * spec.ws_ratio,
        spec.gpass,
        spec.gstop,
        output="sos",
        ftype=spec.ftype,
        fs=spec.fs_out,
    )


def design_fir(spec: FirSpec) -> FloatArray:
    nyq = 0.5 * spec.fs_out
    atten = signal.kaiser_atten(spec.n_tap, spec.kaiser_window / nyq)
    beta = signal.kaiser_beta(atten)
    taps = signal.firwin(
        spec.n_tap, spec.freq_cutoff, window=("kaiser", beta), fs=spec.fs_out
    )
    if spec.minimum_phase:
        # 最小位相FIRに変換
        return signal.minimum_phase(taps, method="hilbert")
    return taps


# フィルタ係数をC言語の配列定義の形で出力する
def print_biquad_coef(sos: FloatArray) -> None:
    rows = ",\n".join(f"{{{', '.join(map(str, section))}}}" for section in sos)
    print(f"\nbqfilter_coef = \n{{{rows}}};")


def print_fir_coef(taps: FloatArray) -> None:
    rows = ", \n".join(
        ", ".join(map(str, row)) for row in batched(taps, 6, strict=False)
    )
    print(f"\nfir_filter_coef[] = \n{{{rows}}};")


# アップサンプリング(前の値を保持)したインパルスを作成する
def make_impulse(spec: FilterSpec) -> tuple[FloatArray, FloatArray]:
    t = np.arange(0, spec.time_impulse_simu, 1 / spec.fs)
    impulse = signal.unit_impulse(t.shape)
    interp_func = interpolate.interp1d(
        t, impulse, kind="previous", fill_value="extrapolate"
    )
    t_interp = np.arange(0, spec.time_impulse_simu, 1 / spec.fs / spec.upsampling_ratio)
    return t_interp, interp_func(t_interp)


def show_grid(ax: Axes) -> None:
    ax.grid(visible=True, which="major", linestyle="-", linewidth=0.7)
    ax.grid(visible=True, which="minor", axis="x", linestyle="-", linewidth=0.3)


def plot_impulse_response(t: FloatArray, y: FloatArray) -> None:
    fig = plt.figure()
    ax = fig.add_subplot(111)
    ax.plot(t, y, label="result")
    show_grid(ax)


def plot_frequency_response(freq: FloatArray, h: npt.NDArray[np.complex128]) -> None:
    fig = plt.figure()

    ax_gain = fig.add_subplot(2, 1, 1)
    ax_gain.plot(freq, 20 * np.log10(np.abs(h)), "b")
    show_grid(ax_gain)
    ax_gain.set_xscale("log")

    ax_phase = fig.add_subplot(2, 1, 2)
    ax_phase.plot(freq, np.degrees(np.unwrap(np.angle(h))), "r")
    ax_phase.set_xscale("log")
    show_grid(ax_phase)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="アップサンプリング用フィルタを設計し、係数と応答を表示する。"
    )
    parser.add_argument("filter", choices=list(SPECS), help="設計するフィルタ")
    return parser.parse_args()


def main() -> None:
    spec = SPECS[parse_args().filter]
    t, x = make_impulse(spec)

    match spec:
        case BiquadSpec():
            sos = design_biquad(spec)
            print_biquad_coef(sos)
            y = signal.sosfilt(sos, x)
            freq, h = signal.sosfreqz(sos, fs=spec.fs_out)
        case FirSpec():
            taps = design_fir(spec)
            if spec.minimum_phase:
                # 係数が対称でないので、CMSISが期待する並び(逆順)と通常の並びの両方を出力
                print("CMSIS")
                print_fir_coef(np.flip(taps))
                print("\n")
                print("general use")
            print_fir_coef(taps)
            y = signal.lfilter(taps, [1.0], x)
            freq, h = signal.freqz(taps, 1.0, fs=spec.fs_out)

    plot_impulse_response(t, y)
    plot_frequency_response(freq, h)
    plt.show()


if __name__ == "__main__":
    main()
