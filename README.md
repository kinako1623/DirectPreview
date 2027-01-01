# DirectPreview

> [!WARNING]
> - このプラグインは黒魔術を利用しています。公開されているSDKの機能だけでなく、 AviUtl2 の内部関数を書き換えて動作します。そのため本体の更新で内部の処理が変わると、このプラグインの一部の機能が動作停止したり、AviUtl2 が異常終了したりする恐れがあります。[動作環境](#動作環境)に記載のバージョンで使用してください。
> - このプラグインを利用したことで生じた一切の事柄について、作者は責任を負いません。自己責任で使用してください。
> 
> AviUtl2 のプラグインは AviUtl2 と同じ権限で動作するため、種類を問わず悪意のある処理が含まれる可能性は 0 ではありません。必ず信頼できる場所から入手してください。ソースコードは公開しており、自分でビルドすることもできます。

[![Release](https://img.shields.io/github/v/release/kinako1623/DirectPreview?include_prereleases)](https://github.com/kinako1623/DirectPreview/releases)
[![Downloads](https://img.shields.io/github/downloads/kinako1623/DirectPreview/total)](https://github.com/kinako1623/DirectPreview/releases)
[![License](https://img.shields.io/github/license/kinako1623/DirectPreview)](LICENSE)

[AviUtl2](https://spring-fragrance.mints.ne.jp/aviutl/) のプレビュー再生とシーンの入れ子を高速化するプラグインです。

![設定ウィンドウ](assets/settings.png)

## 特徴

- 導入するだけで動作し、オブジェクトやスクリプトの設定変更は不要
- 描画した映像を CPU に読み戻さず、GPU から直接表示
- 図形と文字を GPU シェーダーで描画
- 画像のコピー、スクリプトの解析、テクスチャの再生成といった冗長な処理を削減
- シーンの映像を GPU から直接受け渡し（[NestedSceneBoost](https://github.com/kinako1623/NestedSceneBoost) と同じ機能）
- 各機能を個別にオン・オフ可能

> [!NOTE]
> ぼかしやノイズなど、個々のエフェクトのシェーダーが GPU 処理の大半を占めるプロジェクトでは、ほとんど効果が出ません。

## 速度の比較

同じ種類のオブジェクトを大量に並べたプロジェクトを再生し、1 秒間に表示できたフレーム数を比べた結果です。
※実装機能はすべてオンの状態で計測

| プロジェクト | 導入前 | 導入後 | 倍率 |
| --- | ---: | ---: | ---: |
| モデル 400 個 | 6.6fps | 262fps | 40 倍 |
| シーン 60 個 | 4.6fps | 175fps | 38 倍 |
| テキスト 300 個 | 13fps | 175fps | 13 倍 |
| 画像 200 個 | 10.5fps | 112fps | 11 倍 |
| 図形 1000 個 | 20fps | 194fps | 9.7 倍 |
| 中抜き図形 900 個 | 20fps | 158fps | 7.9 倍 |
| 直前オブジェクト 240 個 | 54fps | 283fps | 5.2 倍 |
| 音声波形 200 個 | 70fps | 238fps | 3.4 倍 |
| 動画 16 本 | 52.5fps | 108fps | 2.1 倍 |
| フレームバッファ 140 個 | 67fps | 141fps | 2.1 倍 |

- 差が出やすいプロジェクトでの結果なので実際の作品では倍率が下がります。
- 導入後は GPU の使用率と消費電力が上がります。上記の計測中は平均使用率が 12～75% から 66～95% になりました。

<details>
<summary><b>計測条件</b></summary>

| 項目 | 内容 |
| --- | --- |
| バージョン | DirectPreview 1.0.0、AviUtl2 2.1.24 |
| プロジェクト | 1920×1080、8 秒。960fps |
| 計測方法 | 初期設定で 4 回ずつ再生した平均。導入後の動画とシーンは 8 回 |
| CPU | AMD Ryzen 7 5700X |
| GPU | NVIDIA GeForce RTX 3060 Ti |
| メモリ | 16 GB |
| OS | Windows 11 |

</details>

## 動作環境

| 項目 | 内容 |
| --- | --- |
| AviUtl2 | 2.1.21、2.1.21a、2.1.22、2.1.23、2.1.24 |

動作環境に記載のない新しい AviUtl2 では、処理が変わった関数の代わりに命令列の近い関数を探して使用します。検出された関数が元の挙動と同じである保証はありません。
この状態でエラーが起きた場合、次回起動時から、エラーの途中で使っていた近い関数と、それを使う機能だけを止めます。原因の機能を特定できないまま異常終了した場合は、近い関数をすべて使わなくなります。AviUtl2 か DirectPreview を更新するか、設定ウィンドウの「初期設定に戻す」→「OK」を押すと、次回起動時に再び探します。

## 注意事項

- 書き出しには標準の描画処理を使用するため、プレビュー上の図形・文字とは輪郭の滑らかさが若干異なります。設定で「書き出しにも高速化を適用する」を有効にすると、書き出しもプレビューと同じ描画になります。
- 同じ本体関数をフックする他プラグインとは競合する可能性があります。

## 導入・更新・削除

### 導入

1. [Releases](https://github.com/kinako1623/DirectPreview/releases) から `DirectPreview.aux2` をダウンロードします。
2. `DirectPreview.aux2` を AviUtl2 のプレビュー画面にドラッグ＆ドロップします。
3. NestedSceneBoost.aux2 を導入済みの場合は、AviUtl2 を終了して Plugin フォルダの外へ移動します。

手動で導入する場合は、AviUtl2 を終了したうえで `C:\ProgramData\aviutl2\Plugin` に配置してください。

### 更新

AviUtl2 を終了し、Plugin フォルダ内の `DirectPreview.aux2` を上書きします。

PreviewDirect から更新する場合は、AviUtl2 を終了して `PreviewDirect.aux2` を削除し、`DirectPreview.aux2` を導入してください。以前の設定は初回起動時に引き継ぎます。

### 削除

AviUtl2 を終了し、Plugin フォルダから `DirectPreview.aux2` と `DirectPreview.ini` を削除します。

## 使い方

プレビューの表示倍率を「自動」にして再生します。倍率を固定している間は標準の表示処理になります。
プレビュー再生停止後に設定ウィンドウを開くと、「前回の再生」欄で再生FPSなどを確認できます。

## 設定

再生と出力を止め、「設定」→「プラグイン設定」→「DirectPreview」から開きます。

<details>
<summary><b>プレビュー</b></summary>

画面の表示だけに使用します。

| 項目 | 内容 |
| --- | --- |
| プレビューを Direct3D 11 で表示する | オフにすると AviUtl2 標準の表示に戻り、先行描画の制限、図形と文字の GPU 描画、「書き出しにも高速化を適用する」も無効になります |
| 先行描画を 1 フレームまでにする | GPU 処理が追いつかないプロジェクトで、描画が先行しすぎて表示が止まるのを防ぎます |
| 表示時刻までロック解除して待機 | Windows 10 バージョン 1803 以降のみ |

</details>

<details>
<summary><b>書き出し</b></summary>

「書き出しにも高速化を適用する」を有効にすると、「プレビュー・書き出し」の上から 6 項目を書き出しでも使用します。すべての出力プラグインが対象で、初期設定はオフです。

</details>

<details>
<summary><b>プレビュー・書き出し</b></summary>

次の項目はプレビューで動作します。書き出しでは、「書き出しにも高速化を適用する」が有効な場合のみ動作します。

| 項目 | 条件・補足 |
| --- | --- |
| 図形を GPU で描画する | GPU 負荷が上昇し、標準描画とは輪郭の滑らかさが若干異なります |
| 中抜き図形も GPU で描画する | ライン幅を指定した図形が対象で、上の項目が有効な場合のみ動作します |
| テキストを GPU で描画する | GPU 負荷が上昇し、標準描画とは輪郭の滑らかさが若干異なります |
| 動画の次フレームを先行して読み込む | 同時表示中の動画 3 フレーム分が ImageCacheSize を超える場合は無効 |
| 大きな画像用のメモリーの再利用 | メモリ使用量が最大 128 MiB 増加 |
| テクスチャのビューの再利用 | 再生と書き出しの終了時に解放 |

次の項目はプレビューと書き出しの両方で常に動作します。「VRAM リソースキャッシュを必要時に広げる」以外は、停止中の編集画面でも動作します。

「シーンの映像を GPU から直接渡す」を有効にすると、シーンの映像を GPU から直接受け渡します。VRAM の上限を空欄にすると、VRAM の 25% が割り当てられます。

| 項目 | 条件・補足 |
| --- | --- |
| 頂点バッファの書き換え待機を省略 |  |
| VRAM リソースキャッシュを必要時に広げる | 空欄は OS が割り当てる VRAM の 50% |
| 解析済みのスクリプトの再利用 |  |
| スクリプトのシェーダーによる画像コピーを省略 | 全画素を書き換えるシェーダーのみ |
| 合成モードのコピーを描画範囲に制限 |  |
| 画像ファイルのコピーを書き込み時まで省略 | シーンの映像も対象 |
| 分割した画像のコピー省略 | 上の項目が有効な場合のみ |
| 読み込んだ動画のコピー省略 | YUY2 / 64 ビット形式のみ。大きさの違う動画では最大のもののみ |
| 同一静止画の使用量を 1 回だけ数える |  |
| モデルの頂点を GPU に残す | 三角形 10 万個のモデルで最大約 32 MiB 使用 |
| 制御文字を高速化 |  |

</details>

## 不具合の報告

[Issues](https://github.com/kinako1623/DirectPreview/issues) または Discord（`kinakomotii1219`）へ、以下の情報を添えて報告してください。

- AviUtl2 のバージョンと GPU 名
- 原因となっている項目
- 設定ウィンドウの「前回の再生」の内容
- AviUtl2 のログのうち `DirectPreview:` で始まる行

## ビルド方法

Visual Studio の C++ ビルドツールと Windows SDK を用意し、`build.cmd` を実行します。依存ソースはすべて同梱済みです。成果物は `build` フォルダに出力されます（途中のテストで GPU を使用します）。

<details>
<summary><b>フォルダ構成</b></summary>

| フォルダ | 内容 |
| --- | --- |
| src/app | 起動・終了、設定ウィンドウ |
| src/features | 機能別の処理（display: 表示・音声、drawing: 図形・文字、pictures: 画像・動画・シーン、meshes: 頂点・モデル、scripts: スクリプト） |
| src/host | 本体の関数と構造体の宣言 |
| src/core | 本体に依存しない計算と HLSL シェーダー |
| src/avihook | 本体関数の検索・書き換え処理（AviHook から取り込み） |
| tests | `build.cmd` から実行されるテスト |
| tools | ビルド環境の読み込み、新バージョン対応用ツール |
| third_party | AviUtl2 Plugin SDK / MinHook |

配布用ビルドは `rebuild.cmd <新しいフォルダ>` で作成します。コミット済みの内容のみを使用するため、同じコンパイラ環境なら同じバイナリが生成されます。

</details>

## ライセンス

[MIT License](LICENSE)

## クレジット

- [AviUtl ExEdit2 Plugin SDK](https://spring-fragrance.mints.ne.jp/aviutl/)
- [MinHook](https://github.com/TsudaKageyu/minhook)

再配布時は [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) を同梱してください。

## 更新履歴

[CHANGELOG.md](CHANGELOG.md)
