# Pico2UltraHiResUSBDDC (USB Digital Audio Device)

本リポジトリは [ArqAlice/Pico2UltraHiResUSBDDC](https://github.com/ArqAlice/Pico2UltraHiResUSBDDC) のフォークです。

本プロジェクトは、RP2350(RaspberryPiPico2)上で動作する、**USB Audio Class 1.0** に準拠した **USBデジタルオーディオコンバータ（USB-DDC）** です。
USB経由で入力された2ch PCMオーディオ信号に対し、高品質なアップサンプリング処理を行い、**I²Sインターフェイス**を通じてDACチップへ出力します。

---

## 概要

本デバイスは、PCなどのUSBホストからオーディオ信号を受け取り、**リアルタイムで352.8kHz / 384kHzへのアップサンプリング**を行い、DACチップへ32bit I²S形式で出力するUSB-DDC（Digital to Digital Converter）です。
信号処理には Raspberry Pi Pico2（RP2350）を採用し、**マルチコア構成・DMA・PIO** を駆使して低遅延・高精度なオーディオ信号伝送を実現しています。

---

## 特長

- USB Audio Class 1.0 準拠（OS標準ドライバで動作）
- リアルタイム・FIRフィルタによる352.8kHz / 384kHzへのアップサンプリング(4倍 / 8倍)
- 2ch ステレオ PCM 入力（16bit / 24bit）
- 複数のDACチップと動作確認済（TI PCM5102, ESS ES9038Q2M等）

---

## 入力仕様（USB側）

| パラメータ       | 値                                |
| ---------------- | --------------------------------- |
| オーディオクラス | USB Audio Class 1.0               |
| チャンネル数     | 2ch ステレオ                      |
| ビット深度       | 16bit / 24bit (整数型)            |
| サンプルレート   | 44.1kHz / 48kHz / 88.2kHz / 96kHz |

---

## 出力仕様（I²S側）

| パラメータ     | 値                                             |
| -------------- | ---------------------------------------------- |
| フォーマット   | I²S 32bit（左右チャンネル交互）                |
| チャンネル数   | 2ch ステレオ                                   |
| ビット深度     | 固定 32bit（int）                              |
| サンプルレート | 384kHz / 352.8kHz（入力に応じて自動切替）      |

---

## 対応DACチップ

- **TI PCM5102**
- **ESS ES9038Q2M**
- **ESS ES9039Q2M**

その他、352.8kHz / 384kHz の 32bit I²S 入力に対応する DAC チップで使用可能です（本機は MCLK を出力しません）。

---

## 使用技術・構成

- **RP2350**（Raspberry Pi Pico2）
- **DMA + PIO による I²S 出力**
- **マルチコア処理**
  - Core0：USB通信処理 + アップサンプリング処理(FIRによる4倍 / 8倍)
  - Core1：DMA + I²S 送信処理
- **USB制御**
  - TinyUSB + 独自クラスドライバによる USB Audio Class 実装（ディスクリプタの定義は LUFA のものを使用）
- **タイミング制御**
  - timer 割り込み + バッファレートに応じたフィードバック制御

---

## ビルド・使用方法

1. VisualStudioCode上でRaspbarryPiPico拡張機能をインストール・有効化してください
2. 本リポジトリをクローンしてください
3. VisualStudioCodeにてCompileを行ってください (コンパイルしたファイルはbuildディレクトリに生成されます)
   初回はTinyUSBをGitHubから取得するため、ネットワーク接続とGitが必要です
4. RaspberryPiPico2のBOOTSELボタンを押しながらRaspberryPiPico2をPCに接続してください
5. 書き込みが完了すると自動的にOS標準のUSBオーディオデバイスとして認識されます

---

## コンフィグレーション

RP2350(RaspberryPiPico2)上の仕様で可能な範囲で、出力ピンアサインを任意に変更できます。
変更する場合は、 src/common.h にある"User Configurable"項を編集してください
　　
### ピンアサイン

デフォルトでは以下のようになっています (Seed XIAO RP2350推奨)

I2S

- I2S DATA : GP26
- I2S BCLK : GP27
- I2S LRCK : GP28 (I2S_SIDESET_BASE + 1)

I2C (PCM5102では不要)

- SDA : GP6
- SCL : GP7

DAC ENABLE(PCM5102では不要)

- DAC ENABLE PIN : GP5

### アップサンプリング

出力は 352.8kHz / 384kHz に固定です。

| 入力サンプルレート | 出力サンプルレート | 倍率 |
| ------------------ | ------------------ | ---- |
| 44.1kHz            | 352.8kHz           | 8    |
| 48kHz              | 384kHz             | 8    |
| 88.2kHz            | 352.8kHz           | 4    |
| 96kHz              | 384kHz             | 4    |

#### フィルタ

- 通過域端は入力のナイキスト周波数の 0.9 倍、阻止域端は入力のナイキスト周波数です(44.1kHz 入力で 19.845kHz / 22.05kHz)
- 係数は、阻止域の減衰 145dB 以上、通過域のリップル ±0.001dB 以下で設計しています
- 畳み込みは float32 の FFT で行うため、その丸め誤差が信号に対して約 -134dB の雑音として加わります。そのため、出力の阻止域の減衰は約 135〜139dB にとどまります

#### クリップについて

クリップしうる設計です。補間によって、サンプル間のピークが入力のサンプルのピーク(0dBFS)を超えることがあります。
DEFAULT_GAIN_RATIO(既定 0.88、約 1.1dB)でその余裕を取っていますが、これを超えると出力の 32bit 整数への変換で飽和(クリップ)します。

- 音圧を上げた一般的な音源では、通常この余裕に収まります
- 0dBFS の矩形波(約 +2dB)や、入力の fs/4 のサイン波を 45° の位相でサンプルした信号(約 +3dB)ではクリップします
- ホスト側の音量を下げるか、DEFAULT_GAIN_RATIO を小さくすると防げます(0.70 で約 3.1dB の余裕)
- 理論上の最悪の入力では約 +8.4dB(44.1/48kHz 入力。88.2/96kHz 入力では約 +8.3dB)になるため、ゲインだけですべての入力を防ぐのは現実的ではありません
- ENABLE_ESS_DAC_VOLUME が true のときは音量を DAC 側でかけるため、音量を下げてもクリップは防げません

---

### ESS DAC Specific

ESS製DACにて使用する場合は、USE_ESS_DAC をtrueにしてください。

現在、動作確認済みのESS製DACは、ES9038Q2M、ES9039Q2Mの2種類になります。

「KIND_ESS_DAC」のdefineに使用するESS DACの名称を書いてください。
ES9038Q2Mを使用する場合は「ES9038Q2M」、ES909Q2Mを使用する場合は「ES9039Q2M」になります。

## ライセンス

MIT License
Copyright 2025 ArqAlice

---

## 参考文献

- [Interface ラズパイPico DAC特設ページ](https://interface.cqpub.co.jp/pico_dac/)
- [USB Audio Class 1.0 Spec (USB.org)](https://www.usb.org/documents)
