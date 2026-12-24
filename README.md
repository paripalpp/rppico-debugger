# RP2040 SWD デバッグプローブ

Raspberry Pi Pico (RP2040) を CMSIS-DAP v2 の SWD プローブ + USB-UART ブリッジにするファームウェアです。

## 配線

| プローブ側 Pico | ターゲット |
|---|---|
| GP6 | SWCLK |
| GP5 | SWDIO |
| GP7 (任意) | RUN / nRESET |
| GP8 (UART1 TX) | RX |
| GP9 (UART1 RX) | TX |
| GP27 (GND detect) | GND (プローブの GND とは別の線。10 ピンコネクタなら 9 番) |
| GP29 (VTref、分圧経由) | VTref (ターゲットの 3.3V。10 ピンコネクタなら 1 番) |
| GND | GND (10 ピンコネクタなら 3 / 5 番) |

### VTref の分圧回路

```
VTref ──[100kΩ]──┬── GP29
                 ├──[100kΩ]── GND
                 └──[100nF]── GND
```

### GND detect と VTref の動作

- VTref が 2.7〜3.6V の状態が 50ms 続くと、ターゲット向けの出力を有効にします。
- GP27 (GND detect) が Low でない場合も動きますが、LED が 1 秒ごとに 2 回点滅し、プローブのシリアルポートに警告を 1 行表示します。`src/config.h` の `GNDDET_REQUIRED` を 1 にすると必須になります。
- 出力が無効な間は、シリアルポートを開くと VTref の測定値と GND detect の状態を表示します。
- それ以外では SWCLK、SWDIO、nRESET、UART TX/RX を Hi-Z (プル抵抗なし) にし、`DAP_Connect` は失敗を返します。UART で PC から送ったデータは捨てます。
- 動作中に条件が外れると即座に停止します。再び条件が揃っても SWD は自動では再接続しないので、OpenOCD などを再実行してください。UART は自動で復帰します。
- 閾値は `src/config.h` で変更できます (外れる側には 0.1V のヒステリシスがあります)。
- **VTref の配線は必須です。** 単体で動作確認するときは、分圧回路の入力をプローブの 3V3 につないでください。
- 対象ピンが GND でないターゲット (10 ピンの 9 番が未接続のものなど) では、ターゲットの別の GND ピンに GP27 をつないでください。
- 検出はソフトウェアによる保護です。挿抜の瞬間や過電圧から回路を守るものではありません。

- 信号は **3.3V 専用** です。1.8V や 5V のターゲットにはレベル変換が必要です。
- ターゲットの電源は別に供給してください。
- ピンは `src/config.h` で変更できます。VTref 入力は ADC 対応の GP26〜29 に限ります。GP29 は無印の Pico では端子に出ていないため、Pico を使う場合は GP26〜28 にしてください。GP25 の LED は接続中に点灯し、書き込みなどの通信中は 5Hz で点滅します (通信量で判定するので、待機中のポーリングでは点滅せず、UART の通信も含みません) (Pico W の LED は点灯しません)。

## ビルド

pico-sdk 2.2.0 と `arm-none-eabi-gcc`、CMake が必要です。

```bash
git clone --depth 1 --branch 2.2.0 https://github.com/raspberrypi/pico-sdk.git ~/pico-sdk
```

```bash
git -C ~/pico-sdk submodule update --init --depth 1 lib/tinyusb
```

```bash
cmake -S . -B build -G Ninja -DPICO_SDK_PATH=$HOME/pico-sdk -DPICO_BOARD=pico
```

```bash
cmake --build build
```

BOOTSEL ボタンを押しながら USB を接続し、`build/swd_probe.uf2` を `RPI-RP2` ドライブにコピーします。

## 使い方

OpenOCD (ターゲットが RP2040 の場合):

```bash
openocd -f interface/cmsis-dap.cfg -f target/rp2040.cfg -c "adapter speed 5000"
```

pyOCD:

```bash
pyocd list
```

Linux では一般ユーザーで使うために udev ルールが必要です。`/etc/udev/rules.d/60-rp2040-probe.rules`:

```
SUBSYSTEM=="usb", ATTR{idVendor}=="1209", ATTR{idProduct}=="0001", MODE="0660", TAG+="uaccess"
```

UART は `/dev/ttyACM*` (Windows では COM ポート) として現れます。

## ドライブへのコピーで書き込む (STM32G474)

接続すると `RP2040PROBE` という USB ドライブが現れます。`.hex` または `.bin` をコピーすると、ターゲットのフラッシュに書き込んで照合し、リセットして実行します。

```bash
cp firmware.hex /media/$USER/RP2040PROBE/ && sync
```

- 結果と書き込んだファイル名はドライブ内の `STATUS.TXT` で確認します。書き込み後、ドライブは一度取り外されて数秒で再認識されます (自動でマウントされない環境ではマウントし直してください)。
- 対象は STM32G47x/G48x のみです。読み出し保護 (RDP) がかかっていると書き込みません。
- 書き込むページだけを消去します。オプションバイトには触りません。
- `.bin` は `0x08000000` から書きます。別のアドレスに置くプログラムは `.hex` を使ってください。
- OpenOCD などが接続中の場合は書き込みません。
- フラッシュを書き換え始めた後に失敗すると、ターゲットは停止したままになります。
- NRST を使った connect under reset には対応していません。SWD ピンを別用途にしたプログラムが動いている場合は OpenOCD で書き込んでください。

### ボタンで同じイメージを書き込む

ドライブ経由の書き込みが成功すると、そのイメージをプローブのフラッシュに保存します。以後は KEY ボタン (GP23) を押すと同じものを書き込みます。PC は不要で、USB 給電だけで動きます。

| LED | 意味 |
|---|---|
| 5Hz で点滅 | 書き込み中 |
| 2 秒間点灯 | 成功 |
| 2 秒間速い点滅 (10Hz) | 失敗 (保存なし、ターゲット未検出、書き込みエラーなど) |

- 保存されるのは、最後に成功したドライブ経由の書き込みだけです。OpenOCD での書き込みでは更新されません。
- 電源を切っても、ファームを UF2 で書き直しても残ります。
- ボタンを押すと確認なしで書き込むので、つないでいるターゲットに注意してください。
- 無印の Pico では GP23 は使えません。`src/config.h` の `PIN_BUTTON` を別のピンに変え、GND との間にボタンを付けてください。

## 対応範囲

- SWD のみ (JTAG、SWO は非対応)
- SWD クロックは最大 31.25MHz (システムクロック 125MHz 時)。初期値は 1MHz。長いジャンパ線では下げてください。
- `DAP_QueueCommands` は非対応 (`DAP_ExecuteCommands` は対応)
- USB ID `1209:0001` は pid.codes の **テスト用** です。配布・販売する場合は専用の ID に変更してください。

## テスト

SWD のビット列を解釈する模擬ターゲットを使い、プロトコル処理 (`dap.c`, `swd.c`) と検出判定 (`target_sense.c`) を PC 上で検証します。

```bash
./tests/run.sh
```

`tests/test_flash.c` は模擬 STM32G474 に対してドライブ書き込みを通しで検証します。

PIO、USB、UART、ADC と実物のフラッシュはこのテストの対象外です。

## ファイル構成

| ファイル | 内容 |
|---|---|
| `src/swd.pio`, `src/probe_io.c` | SWD 物理層 (PIO) とピン操作 |
| `src/swd.c` | SWD 転送 (ACK、パリティ、ターンアラウンド) |
| `src/dap.c` | CMSIS-DAP コマンド処理 |
| `src/target_sense.c` | GND detect / VTref の判定 |
| `src/led.c` | LED の表示パターン |
| `src/usb_msc.c`, `src/vfat.c` | USB ドライブ (仮想 FAT12) |
| `src/flasher.c` | HEX / BIN の解析と書き込みの進行、ボタン |
| `src/image_store.c` | イメージの保存 (プローブのフラッシュ) |
| `src/stm32g4.c`, `src/target_swd.c` | STM32G4 のフラッシュ操作、MEM-AP アクセス |
| `src/usb_dap.c`, `src/usb_descriptors.c` | USB (bulk、WinUSB 自動認識) |
| `src/uart_bridge.c` | USB CDC と UART の中継 |
