# onvif-camera-esp32

[English](README.md)

USBウェブカメラを、**ESP32-P4** でONVIFネットワークカメラに変えるファームウェアです。カメラのMJPEGをハードウェアで復号・H.264圧縮してRTSPで配信し、ONVIFの検出と動体イベントに対応します。UniFi Protectなどの録画機での利用を想定しています。

> **状態:** 初期段階ですが、ひと通り使えます。確認したのはボード1種類とカメラ1台です。**UniFi Protect本体での動作は未確認です**（[docs/protect.md](docs/protect.md)）。ONVIFの認証を受けた製品ではありません。

## 実測値

Waveshare ESP32-P4-NANO、UGREEN製カメラ、2.4 GHz Wi-Fi、RTSP（TCP）1クライアント：

| 設定 | 圧縮できた枚数 | 撮影データ到着から受信まで（中央値） |
|---|---|---|
| 1920x1080、30 fpsを要求 | 28.6 fps（カメラが送ってくる全枚数） | 82 ms |
| 1280x720、30 fpsを要求 | 28.6 fps | 40 ms |

1080p・Wi-Fiで1時間の連続運転：103,070枚を受信、平均28.6 fps、再起動と再接続は0回、最長の途切れは0.85秒、空きメモリの減少なし。24時間の試験はまだ行っていません。

測定方法と制約は [docs/benchmarks.md](docs/benchmarks.md)（英語）にあります。

## 機能

- MJPEGを出せるUVCカメラに対応。抜き差しすると自動で再接続。露出やホワイトバランスなども調整可能
- H.264 Constrained Baseline、最大1080p30。ビットレート、キーフレーム間隔、画質を変更可能
- RTSP（TCP・UDP）、Digest認証、最大5クライアント。遅いクライアントが他に影響しない
- 2本目の映像（メインが1280x720以下のとき）
- ONVIF Device・Media・Events（PullPoint）、WS-Discovery、スナップショット
- 動体イベント：内蔵の動体検知、`POST /api/v1/events/motion`、自作のCコード（[例](examples/frame_hook/frame_hook.c)）
- 試験的な機能（通常版には含まれません）：[本体での人物検出](examples/person_detector/README.md)
- 設定・状態確認用のWebページ、失敗時に自動で元へ戻るファームウェア更新、初期設定用アクセスポイント
- ESP32-C6経由のWi-Fi。Ethernet（100 Mbit/s）。両方つながっているときはEthernetを優先

## 対応ハードウェア

Waveshare ESP32-P4-NANO（ESP32-P4 リビジョン3.x）で開発しています。リビジョン3.0未満のチップでは動きません。リビジョンは `esptool.py chip_id` で確認できます。カメラの一覧は [docs/webcams.md](docs/webcams.md) です。

## 導入

[ESP-IDF 5.5.7](https://docs.espressif.com/projects/esp-idf/en/v5.5.7/esp32p4/get-started/index.html) が必要です。

```sh
git clone https://github.com/kyoro/onvif-camera-esp32.git
cd onvif-camera-esp32
idf.py -p PORT flash monitor
```

1. カメラをボードのUSB-A端子に挿します。
2. Wi-Fi `onvifcam-xxxxxx`（暗号化なし）に接続し、<http://192.168.4.1/> を開きます。
3. 自宅のWi-Fi（2.4 GHz）とカメラのパスワードを設定します。再起動後は `http://onvifcam-xxxxxx.local/` で開けます。

手順2の代わりに、シリアルモニターで `wifi 名前 パスワード` と `password 新しいパスワード` を入力しても設定できます。

```
rtsp://admin:PASSWORD@CAMERA:554/stream/main     ONVIF: http://CAMERA/onvif/device_service
```

Wi-FiではTCPを使ってください（`ffplay -rtsp_transport tcp rtsp://…`）。UDPでは最大12%のパケット損失がありました。

ESP32-C6には、バージョン3.1に対応するESP-Hostedのファームウェアが必要です。手元のボードは対応済みでした。Wi-Fiが起動しない場合は[Espressifの説明](https://github.com/espressif/esp-hosted-mcu)を参照してください。

**カメラをインターネットに公開しないでください。** 通信は暗号化されていません。詳しくは[セキュリティ](docs/configuration.md#security)（英語）を参照してください。

## 文書（英語）

[設定とHTTP API](docs/configuration.md) · [構成](docs/architecture.md) · [計測](docs/benchmarks.md) · [UniFi Protect](docs/protect.md) · [調査](docs/research.md) · [カメラ](docs/webcams.md) · [ライセンス](docs/licenses.md)

## 長時間試験

```sh
export CAMERA_PASSWORD=...
python3 tools/soak.py CAMERA --hours 24 --csv soak.csv
```

1分ごとに記録し、最後に再起動の有無、途切れ、メモリの推移をまとめて `PASS` か要確認かを表示します。他の試験は[英語版](README.md#tests)にあります。

## 謝辞

このファームウェアは、次の方々の成果の上に成り立っています。ありがとうございます。

- **[Espressif](https://github.com/espressif)**：[ESP-IDF](https://github.com/espressif/esp-idf)、[USBホストとUVCのドライバー](https://github.com/espressif/esp-usb)、[H.264エンコーダーのドライバー](https://github.com/espressif/esp-h264-component)、[ESP-Hosted](https://github.com/espressif/esp-hosted-mcu)、[esp_wifi_remote](https://github.com/espressif/esp-wifi-remote)、[mDNS](https://github.com/espressif/esp-protocols)
- ESP-IDFに含まれる [FreeRTOS](https://www.freertos.org/)、[lwIP](https://savannah.nongnu.org/projects/lwip/)、[Mbed TLS](https://github.com/Mbed-TLS/mbedtls)、[cJSON](https://github.com/DaveGamble/cJSON)、[http_parser](https://github.com/nodejs/http-parser)、[linenoise](https://github.com/antirez/linenoise)、[argtable3](https://github.com/argtable/argtable3) の作者の方々
- 試験的な人物検出に使った、**Xuban Ceccon** 氏の [LibreYOLO26](https://github.com/LibreYOLO/libreyolo26) とEspressifの [ESP-DL](https://github.com/espressif/esp-dl)
- [onvif-server](https://github.com/daniela-hase/onvif-server)、[onvif-motion-bridge](https://github.com/leeshellard/onvif-motion-bridge)、[onvif-events-bridge](https://github.com/jwallen2139/onvif-events-bridge)：UniFi Protectが必要とする動作を知る手がかりになりました。コードは使用していません
- 試験に使った [FFmpeg](https://ffmpeg.org/) と [onvif-zeep-async](https://github.com/openvideolibs/python-onvif-zeep-async)

開発には [Claude Code](https://claude.com/claude-code) を使いました。

## ライセンス

[Apache-2.0](LICENSE)。[NOTICE](NOTICE) もご覧ください。ビルドしたファームウェアに含まれるソフトウェアの一覧は [docs/licenses.md](docs/licenses.md) にあります。
