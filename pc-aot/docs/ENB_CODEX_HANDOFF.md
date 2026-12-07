# ENB対応：Codexへの引き継ぎ

作成 2026-11-21。計画は [ENB_PLAN.md](ENB_PLAN.md)。作業ブランチ `claude/laughing-cannon-fvpznk`。ENB関連は `32005d3`、`d667103`、`6e6636d`、`2c008cd`。**コピーして使うプロンプトは [ENB_CODEX_PROMPT.md](ENB_CODEX_PROMPT.md)。**

## 1. いまの状態

### プロファイルごとに選べる色調LUT（2026-12-07）

ENBを有効にしたホストでは「設定 → MODの管理 → 取り込んだENBプリセットの詳細 → 色調LUT」で横一列のRGB LUT画像を選びます。そのプロファイルでMODを有効にして完全に再起動すると、ゲーム画面とHUDに色調を適用します。UIKitの操作ボタンは元の色で表示されます。対応レイアウト、ゲーム内の明るさとの順序、GPUでの失敗時の復帰を記録しました。[描画試験](../experiments/d3d9-present-grade/README.md)

プリセットの詳細には、現在のプロファイルで選んだ画像のファイル名が表示されます。「色調LUT → 画面の色調設定に戻す」で選択を解除できます。

今回の起動記録は `IOS_ENB_LAUNCH schema=2 status=… fx=0 lut=…` です。`lut` は0が選択なし・無効、1がホストに画像を引き渡し済み、2が読み込み・受付の失敗です。実際のGPU上の生成は起動記録の後になります。`fx` はプリセットのシェーダー本体をゲーム中に実行したかを区別します。旧バージョンの診断は下記の書式で読めます。

Azurean ENBの作者指定はSE用ENBとENB Helper SEを使います。通常版の描画には、プリセット固有のシェーダー、天候連動、深度効果、ゲームのHUDより前に適用する処理が未実装です。作者配布の1.1に対応する色調PNGがあるかは未確認です。[Azurean ENB](https://www.nexusmods.com/skyrimspecialedition/mods/53119)

Azurite Weathers LiteのLE版にはDawnguardとDragonbornが必要です。自作のLE天候プラグインではマスター不足時の判定、WTHRと空のテクスチャの配置、元データの保持をPCで試験しています。[Azurite Weathers Lite LE](https://www.nexusmods.com/skyrim/mods/110802)

### 以前のプリセット診断（2026-12-01）

`SKYRIM_IOS_CLASSIC_SKSE=1 SKYRIM_IOS_ENB=1 scripts/build-title-host.sh` で、ホストのビルド対象に試作の実行器・ランタイム・D3D9シェーダーコンパイラを加えます。`SKYRIM_IOS_ENB` は既定でオフです。この構成でアプリの詳細診断を有効にすると、起動時に確定したプロファイルの有効なMODから最優先の `Data/enbseries.ini` と、単体プリセットの`EnbPreset/enbseries.ini`を探します。元のゲームのDataは候補に含めません。同じビルドでは「設定 → MOD」から単体プリセットをZIP・フォルダ・対応版の7z/RARで追加できます。候補を1つに絞ったアーカイブまたはフォルダを選んでください。複数の`enbseries.ini`を含むものと、Windows実行ファイルしかないものは単体プリセットとして取り込みません。ゲームデータやFOMODがあるMODは従来の取り込みを使用します。

単体プリセットはアプリの所有フォルダ`Mods/<id>/EnbPreset`に置きます。INIと、`enbseries/`の下にあるシェーダー・画像のうち既知の拡張子だけを保存します。DLLやEXEは対象外です。ゲームのData・プラグイン一覧への配置は行わず、単体プリセットだけを選んでもゲームの複製は作りません。そのプロファイルでオンにし、詳細診断をオンにしてアプリを完全終了・再起動すると、プリセットの構造を診断できます。

GitHub Actionsの`ios-preflight.yml`を`enb_preset_trial=true`で手動実行すると、署名なしのiPhoneホストを検査します。既存の第一弾ゲストのABIに合わせる場合は`first_wave_trial=true`も指定します。アーカイブの3つのENBオブジェクトと`result.json`の`enb_preset_diagnostics`を確認します。専用シミュレーターでは自作ZIP・フォルダを取り込み、プリセットだけを選んで再起動します。元のゲーム、セーブ、プラグイン一覧、ホスト内のプリセット資産を照合します。実機のゲーム起動・描画は別の確認です。

`IOS_ENB_LAUNCH` の `status` は、0が未検出、1が読み取り、2が候補の読み取り不可、3がMODなしの起動またはプラグイン一覧の確認失敗です。1の場合、既存の `IOS_ENB` にエフェクトファイル数・描画パス数などを記録します。`usable` は構造解析を通った数を示します。`rendering=0` はこの構成での固定値です。描画、プリセット内のDLL読み込み、ゲーム内時刻・天候・深度取得は行いません。

自作データで選択順、リンク拒否、セーフモード、診断書式を検証しました。ZIP・固定版libarchiveでは単体プリセットの選別、別フォルダへの保存、複数候補の拒否、元データの保持も確認しました。固定DXVKとvkd3d-shader 2.0を使ったソフトウェアVulkan描画の17件も再実行しました。実プリセット、Apple SDKでのこの構成のビルド、iPhoneは未確認です。

### 既存の描画試作

2026-11-24に、単体で動く描画試作をMOD第一弾のソースへ取り込みました。既存のMODの対応状況と診断項目を維持し、Classic機能を含むホストでは `enbseries.ini` を検出します。`IOS_ENB` はレポートツールと診断書式の試験で確認しました。当時はアプリ起動時の出力は未実装でした。

取り込み後、Windows上のUbuntu（WSL）で、GCCによるENBの解析とレポート3件、MOD機能検出10件、診断データの検証2件が合格しました。D3D9の画素試験は、上流のLinuxで17件が合格しています。2026-11-24の環境で試験用バイナリとApple SDKが必要だった項目は保留しました。画素試験は2026-12-01に再実行しました。

プリセット固有の `.fx` を動かす試作では、LinuxのDXVK、ソフトウェアVulkan、vkd3d-shader 2.0で実際の画素を照合済みです。iPhone向けの通常ホストでゲーム画面に適用できるのは、上記の色調設定と対応するLUTです。

| 部分 | 状態 | 場所 |
| --- | --- | --- |
| `enbseries.ini` の読み取り、`.fx` の構造解析、プリセットの読み込み、パス計画、品質の自動調整、変数、`IOS_ENB` 診断、MOD機能画面でのENB検出、一括報告 | 実装・試験済み（Clang/GCC、ASan/UBSan） | `enb_ini`、`enb_fx`、`enb_preset`、`scripts/enb_report.py` |
| `.fx` のロワリング（technique・pass・サンプラー・`RenderTarget` 状態・テクスチャ宣言を取り出し、vkd3d-shaderに渡せるHLSLにする） | 実装・試験済み | `enb_fx.c` の `enb_fx_lower` |
| passの実行（D3D9の公開インターフェース経由）：シェーダー作成、定数表（CTAB）からの定数・サンプラーの結び付け、HLSLの初期値、複数pass、縮小した中間画像、名前付き `RenderTarget<N>`、状態の保存と復元、シーン内での呼び出し拒否 | 実装。**ネイティブDXVK＋lavapipe上で、全画素をCPUの値と比較して合格** | `enb_exec.{h,cpp}`、`experiments/enb-exec` |
| プリセット全体の実行：ini値のUI変数への反映、`#include` の展開、ENB変数、TextureBloom/Lens/Adaptationの受け渡し、品質ごとの縮小、省いた段の中立画像、効果単位の無効化 | 実装。同上のデバイスで合格（17件） | `enb_runtime.{h,cpp}` |
| 起動時の選択、`SKYRIM_IOS_ENB` | 診断用に実装。Apple SDK未確認 | `mod_manager.m`、`enb_preset.c` |
| プリセットの `.fx` を本編で実行する描画経路、時刻・天候・室内の取得、HUD直前への組み込み | 未実装。HUDの前後で単一の色調効果を入れ替える画素比較はPCで実施 | `experiments/d3d9-present-grade` |
| シェーダーコンパイル関数（`EnbEffectExec::Compile`） | `ps_2_0` など既存のD3D9プロファイルに対応する共通関数を実装。単体試験で使用し、iOSホストはオプションでコンパイル対象に含める | `enb_shader_compile.{h,cpp}`、`tests/test_enb_exec.py` |
| 深度（TextureDepth）の供給、ブルーム・順応・レンズの**内部の計算**（ENB本体が行う部分） | 未実装。現状は、プリセットの `enbbloom.fx` などが書く内容をそのまま実行するだけ。ENB本体固有の処理は再現していない | — |

検証の範囲：Linuxのソフトウェア描画での画素の計算と状態の扱い。Apple GPUの速度、MoltenVKの出力、実際のプリセットは未確認です。

## 2. 最初にやること（所有者のプリセットで）

所有者の有名なプリセット数個を、それぞれ「`enbseries.ini` と `enbseries/` を含むフォルダ」として用意し、次を実行する。

```sh
cd pc-aot
python3 scripts/enb_report.py /path/to/preset-a /path/to/preset-b ...
```

出力で次を確認し、`enb_fx.c` の `engine[]` 表（ENBが渡す名前の一覧。**一般的な知識による仮の表で未検証**）と `enb_preset.c` の `effects[]` 表（`enbseries.ini` の `[EFFECT]` のスイッチ名。同じく**未検証**）を実物に合わせて直す。

- `unsupported name:` に出た名前（供給できないENB固有の変数や画像）。
- `SM4 syntax:` が出たファイル（DX9のSM3専用なので使えない）。
- `include: … (MISSING)` と `image resource … (MISSING)`（プリセットの欠品。大文字小文字は区別しない照合）。
- `[EFFECT]` のスイッチ名が実物の `enbseries.ini` と合っているか（合っていないと「効果がオンのまま」になる）。
- 画像（`enbpalette.png` など）の色深度、ミップ、用途。試験済みの8ビットまでの2D PNGと対応DDSで、プリセット作者の想定する色や階調が得られるか照合する。

この結果を `docs/ENB_PLAN.md` の §5 の表に反映する。

## 3. 実装すること（アプリへの接続）

再現手順は `experiments/enb-exec/README.md`。再利用できるもの：`enb_runtime`（プリセット全体）、`enb_exec`（pass実行）、`experiments/d3d9-present-grade`（最終画像への色調処理。`codex/first-wave-apple-check`）。

1. **コンパイル関数**：`enb_compile_d3d9` を `EnbEffectExec::Compile` として渡す。共通関数は `vkd3d_shader_compile` にHLSL、プロファイル、エントリポイントを渡し、D3D9のバイトコードを返す。
2. **ビルドの選択**：2026-12-01に診断用として実装済み。Apple SDKのビルド確認を行う。
3. **起動時の固定**：2026-12-01に対象プリセットの選択・診断まで実装済み。描画対応を完了した時点で `SKYRIM_FEATURE_ENB` の `implemented` を1にする。
4. **実行位置**：固定版の生成物から、HUD直前かつD3D9状態の保存・復元を行える地点を特定する。フレームを読み取り用の別テクスチャに複製（MSAAは解決）して `EnbRuntime::run` を呼ぶ。現行のpresent-gradeはVulkanのブリッター内で動く。D3D9のシーン開始や状態変更を伴うこの実行器には、D3D9を呼べる外側の地点が必要。`EnbRuntime::release` はデバイスのリセット前に呼ぶ。
   既存の `B_IDirect3DDevice9_Present` と `B_IDirect3DSwapChain9_Present` の外側から、ゲームHUDを含む自作色調試験を始められる。ゲーム用バッファを書き換える前に別の入力と出力で実行し、フレーム出力が得られた場合だけ反映する。`EnbRuntime::run` は終了状態と出力の有無を返し、指定の出力先まで成功した場合だけ `produced` が真になる。空の計画や中間画像だけの計画は出力なしとして扱う。シェーダーが画素を書かない場合に備えて出力先を初期化する。状態の排他・復元、Reset、デバイス喪失、ロード時のスレッド変更は別途確認する。
5. **ゲームの状態**：時刻・天候・室内を固定版生成物から特定して `EnbRuntime::setGameState` に渡す。取得できない状態を必要とする効果は保留し、診断に記録する。
6. **品質の自動調整**：`IOS_PERF` のフレーム時間と端末の発熱を `enb_governor_update` に渡し、返された品質を `run` に渡す。目標フレーム時間は約33.3 ms。
7. **深度**：深度を使う効果のため、`setDepth` に読めるテクスチャを渡す（RESZ／INTZ、確認済みの手順は `d3d9-postprocess` を参照）。
8. **ENB本体固有の処理**：所有者のプリセットが前提とする、ブルーム・順応・レンズ・被写界深度の本体側の計算が必要かを、`enb_report.py` と実機の見た目で判断する。

## 4. 実機での確認項目

同じセーブ・同じ場面で、オフ、品質0〜3、プリセットごとに比べる。

- フレーム時間（`scripts/analyze-frame-timing.py`）、メモリ、発熱（目標：30 fps前後）。
- 見た目：Windowsで同じプリセットを入れた参照画像と並べる（完全一致は目標にしない）。
- オフのとき従来と画素が一致すること。
- 品質が自動で下がり、戻るときに振動しないこと。
- 起動時の事前コンパイルの所要時間と、ゲーム中の引っかかりがないこと。
- UI（HUD）への影響（HUD込みで掛かる場合の見え方）。

## 5. 止まる条件

- 時刻・天候・室内の値、HUD直前の位置が固定版生成物から確定しないとき：その項目を止め、診断に「近似」と出して、理由を記録する。
- 所有者のプリセットが使う名前や構文が、vkd3d-shaderのSM3で扱えないとき：その効果を無効にして一覧に出す（成功に見せかけない）。

## 6. 作業の前に知っておくこと

**ブランチと他の作業**
- `claude/laughing-cannon-fvpznk` は `claude/skyrim-ios-mod-first-wave-17hieg` の続きで、MOD第一弾の実装（X1〜X4、Fuz、PapyrusUtil、ModEvent、操作イベントなど）も同じブランチにある。
- `207d14e`（DLLのコード変更要求の記録、計画のX5）は、X5をCodexへ引き継いだ後に誤ってこのブランチへ入れたもの。取り込むか取り消すかはCodexが決める（ENBの作業とは独立）。
- `experiments/d3d9-postprocess`、`d3d9-present-grade`、`classic-d3d9-device` は `codex/first-wave-apple-check` にだけあり、このブランチにはない。必要なら取り込む。ENBの試験（`experiments/enb-exec`）はそれらに依存しない。

**Linuxでの再現（所有者のPCはWindowsなので、WSLのUbuntuでよい）**
- `experiments/enb-exec/README.md` の手順で、DXVKとvkd3d 2.0をビルドし、`enb_exec_test` を実行する。期待する出力は `Verified 24 ENB effect checks`。`tests/test_enb_exec.py` は環境変数 `SKYRIM_ENB_EXEC_TEST` にそのバイナリを指定したときだけ実行される。
- ENBの読み取り・計画の試験は `python3 -B -m unittest tests/test_enb.py`（`SKYRIM_TEST_SANITIZERS=1` でASan/UBSan）。
- ルートの `.gitignore` は「すべて無視して許可したものだけ追跡」の方式。新しいファイルは `git add -f` するか許可の行を足す（`pc-aot/AGENTS.md` と `MOD_FIRST_WAVE_PLAN.md` §11 を参照）。

**未検証の仮定（実物のプリセットで確認が必要）**
1. `enb_fx.c` の `engine[]`：ENBが `.fx` に渡す変数・画像の名前と、供給できるかの区分。
2. `enb_preset.c` の `effects[]`：各効果のオン／オフが `enbseries.ini` の `[EFFECT]` のどのキーか。キーが違うと「常にオン」になる。
3. `enb_runtime.cpp`：UI変数の値を `[EFFECT]` の「UIName と同じキー」から読む（節名もキーも仮定）。ベクトル値の書式は `a, b, c` と仮定している。
4. `enb_runtime.cpp`：段の間の受け渡し（ブルーム・レンズ・順応が画像になり、他の効果が `TextureBloom` などとして読む、プリペース→被写界深度→本体→ポストパスの連鎖）。省いた段の中立画像（順応は白、ブルームとレンズは黒）も仮定。
5. `enb_exec.cpp`：`RenderTarget<N>` は N×N の8ビット画像、名前に `RGBA64F`／`R32F` などを含むと対応する浮動小数点形式、それ以外の名前は拒否する。
6. `enb_preset.c` の `enb_vars_compute`：時刻の昼夜の重みの境界時刻と `Timer` の定義は近似。

**既知の制限**
- `EnbEffectExec::run` は、MSAAでない `A8R8G8B8`／`X8R8G8B8` の描画ターゲットだけを出力に受け付ける。アプリでは、MSAAの解決後の画像を渡す。
- パスの描画状態（`AlphaBlendEnable`、`ZEnable` など）は適用せず、無視した名前を `EnbLowered::ignored_states` に残す。効果が必要とする状態があれば追加する。
- 有効なパスがサンプルする `ResourceName` は、エフェクト実行部で同じプリセットの `enbseries/` から読み込む。8ビットまでのPNGと、固定デコーダーが対応する2D DDS（ミップを含む）をPCのDXVKで描画確認済み。実際のゲーム画面に適用できる暖色はアプリ内蔵の色調補正で、任意プリセットの実行を本編のPresentへ接続する作業は残っている。
- `.fx` のコンパイルはゲーム開始前に済ませる設計だが、アプリ側の呼び出しは未実装。

## 7. 所有者に必要なもの

- 検証するENBプリセット一式（複数）と、対応するENB本体の版。Windowsで同じ場面を撮った参照画像。
- 固定版生成物、Mac（Xcode、iPhoneOS SDK）、iPhone 17 Pro Max。
