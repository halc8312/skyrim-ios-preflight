# 第一弾MODの引き継ぎ記録

## 2026-12-07　通常版の対象と実機での合格条件

[第一弾計画の対象一覧](MOD_FIRST_WAVE_PLAN.md)には、固有名のある配布物が23本ある。役割が重なるMODは1本として数えた。このほかに複数のMODが使う追加セーブ（24行目）がある。当初の人気・被参照数による候補21件とは集計単位が異なる。

下表は、通常版でゲーム処理につないだ範囲があるもの10本、素材・PC生成物をプロファイルに配置するもの9本、診断段階3本、公式DLC待ち1本。区分は現在試せる主な経路を表す。現候補版の全受入条件をiPhoneで完走した記録は0本。過去の端末で確認した操作だけを右欄に明記した。

| # | 対象（LE版） | 現在の経路・PCでの根拠 | iPhoneで確認すること・制限 |
| --- | --- | --- | --- |
| 1 | SKSE Classic 1.7.3 | ゲーム接続。公式スクリプト、リリース照会、対応するPapyrus関数とイベントを照合。 | 通常版22でスクリプト追加後のSkyUI動作を確認済み。現候補でError Code 1の有無を確認。外部DLLの全機能は対象外。 |
| 2 | SkyUI 5.1 | ゲーム接続。ESP、LE用BSA、必須PEX、MCM登録と設定の再読み込みを検査。 | 通常版22で持ち物とMCM変更・再読み込みの報告あり。現候補でも持ち物・魔法の上端と所持重量、設定の保持を確認。 |
| 3 | Fuz Ro D-oh 6.1 | ゲーム接続。元の音声・代替クリップの選択、会話と周囲の字幕を固定版で照合。 | 音声あり／なしの台詞を聞き、字幕の長さ・口の動き・周囲の会話が距離で消えることを比較。 |
| 4 | PapyrusUtil 3.3 | ゲーム接続。実PEXとDLLでJsonUtil 45、StorageUtil 58、PapyrusUtil 7の型付き関数に対応。整数・小数・文字列のリスト挿入、小数の重複判定・検索・削除を実物で照合した。 | 同名の異なる型の値とリストを保存・再読込する。StorageUtilの対象はグローバル、プレイヤー、照合済みキーワード等の対応操作に限る。 |
| 5 | Wearable Lanterns 4.0.2 | ゲーム接続。起動時の設定、整数リスト、対応キーワードの値、操作イベントと保存経路を照合。 | 装備、点灯・消灯、長押し、MCM変更後の再起動までを通す。設定ファイルの成功だけでは点灯を確認できない。 |
| 6 | RaceMenu 3.4.5 | 通常プロファイルでは選んだ `.jslot` の「鼻の高さ」を反映。ECE試験プロファイルでは標準顔18項目を新しいスロットへコピーし、確認後に反映できる。本編の人間・エルフ・オーク8種族の男女16構成で、原版NPCの顔の編集・保存・復元を固定版LEで照合した。 | 作成画面で変更前後を比較し、手動保存・再ロード後の外見を確認。ノルド男性は顎を後ろへ動かす方向の変形データがない。獣人、吸血鬼、独自種族・スライダー、NiOverrideには追加の照合・実装が必要。 |
| 7 | Enhanced Character Edit 1.59 | ゲーム接続。試験プロファイルの現在の顔、対応プリセット・頂点、髪色・体型、カメラ等を個別に照合。 | 所有者から短時間操作は良好との報告あり。使用項目の内訳は未記録。種族・性別ごとの見た目、装備中の頭部、保存後の再反映を確認。 |
| 8 | NetImmerse Override 3.4.4 | 診断。単体版・RaceMenu同梱版の提供元、競合、読めた版を表示。 | 読み込み順を変えて提供元を確認。NiOverride固有のゲーム内変形は未実装。 |
| 9 | ShowRaceMenu Precache Killer 1.3 | ゲーム接続。実物と照合したキャラクター作成の先読みを切り替える。 | 同じ髪を選びオン・オフで最初の表示時間と切替時の欠けを比較。 |
| 10 | KS Hairdos 1.10 | 素材。LEの頭部パーツとメッシュの配置を自作試料で検査。 | 実物の対応する種族・性別で髪を選び、テクスチャと保存後の表示を確認。 |
| 11 | Apachii Sky Hair 1.6 Full | 素材。髪のESM・LE用BSAを含む配置を自作試料で検査。 | KSとは別に実物の髪を選び、表示・切替・保存後の表示を確認。 |
| 12 | HDT Physics Extensions 14.28 | 診断。標準設定に対し、原版の男女では骨0/8・拘束0/4、ECE 1.59に同梱されるXPMSE骨格では男女とも骨8/8・拘束4/4をPCで確認。 | 「MODの機能 → HDT Physics Extensions」で骨格の提供元、欠けた骨、各拘束の両端を確認する。ゲーム中の揺れを計算する機能は未実装。 |
| 13 | HDT HighHeels beta 0.5 | ゲーム接続。照合した効果でプレイヤー三人称の高さ補正を試行。 | 対応する靴を装備、解除、再装備して接地・残留を確認。NPCや一人称は対象外。 |
| 14 | XPMSE 5.06 | 素材。優先される骨格と、SKSEスクリプト・FNIS出力・プラグインの条件を診断。 | 装備と姿勢変更で骨格を確認。スタイル、NiOverride、HDTに依存する機能は個別判定。 |
| 15 | XPMS 1.96 | 素材。プロファイルごとに選ばれるLE骨格の提供元を照合。 | XPMSEと別のプロファイルで男女の姿勢、装備、移動を確認。 |
| 16 | Realistic Ragdolls and Force 1.9 | 素材。XPMSと重なる骨格の配置と優先順を検査。 | 対応する組み合わせで転倒・復帰を確認。ファイルの勝者だけでは力の効果は判定できない。 |
| 17 | CBBE 3.4f | 素材。自作LEメッシュで女性体型の優先順とプロファイル分離を検査。 | CBBE用の装備で胴体・首・手足のつなぎ目を確認。 |
| 18 | UNP base 1.2 | 素材。CBBEと同じ女性体型パスでも別のプロファイルが独自の勝者を維持。 | UNP用の装備と体型を確認。CBBEプロファイルへ戻して混入がないことも確認。 |
| 19 | BodySlide 6.1.0 | PC生成物。対象の構成で生成済みのLEメッシュを取り込み、素材と提供元を管理。 | 同じ体型用の装備を着脱して形を確認。BodySlideの生成にはPCが必要。 |
| 20 | FNIS Behavior 7.6 | PC生成物。用意したLE用HKXと一覧、必要な構成でFNIS.espの有効状態を検査。 | 対象のアニメーションを再生。ファイルのヘッダーでは生成元を証明できず、ビヘイビア生成にはPCが必要。 |
| 21 | Unofficial Skyrim Legendary Edition Patch 3.0.16（USLEEP） | DLC待ち。マスター解決と明示オフの継承を自作構成で検査。 | Dawnguard・Hearthfire・Dragonbornの全てが必要。所有者端末にDLCがないため実物でのクエスト・修正レコード確認は保留。 |
| 22 | Enhanced Camera 1.4 | 診断。一人称で腕が見え、プレイヤーの胴体が接続されて描画対象から外れた後の処理を観測する。ロードや視点変更が入ったサンプルは破棄する。 | セーブをロードし、屋外で一人称に切り替えて診断を取得。原版のように一人称の全身を描画する機能は未実装。 |
| 23 | Safety Load 1.2 | ゲーム接続。固定版と照合したロード中の限定処理、元のヒープと復帰をPCで検査。 | 同じコピーセーブでオン・オフの連続ロード。待ち時間、復帰、メモリ警告を比較。 |
| 24 | 追加セーブ `.skse`（共通機能） | 対応するStorageUtil記録を同じセーブのロード、プロファイル間のコピーで照合。 | 保存と完全再起動を挟み、コピー先で値を復元。別セーブに漏れないことを確認。任意のDLLの独自レコードは未対応。 |

**実機での回し方**

1. **基本メニューと保存（1・2・4・5・24）**。コピーしたセーブでMCMの値を変更し、ランタンを使って手動保存する。アプリを完全終了し、同じプロファイル・同じセーブで値と点灯操作を確認する。
2. **外見（6〜11）**。ECEとRaceMenuは別プロファイルで試す。同じ種族・性別で編集前後を撮影し、保存・再ロード後も比較する。髪型の初回時間を測るときは髪のパッケージとPrecache Killerの状態を記録する。
3. **骨格・体型（12〜20）**。CBBEとUNP、XPMSとXPMSEを別プロファイルに分け、対応装備とPC生成物を組み合わせる。静止姿勢、歩行、転倒、靴の着脱を比較する。HDT PEの画面では、XMLと配置された男女の標準骨格を照合できる。
4. **会話・ロード（3・22・23）**。Fuzでは有声・無声の会話をそれぞれ1回以上再生する。カメラ診断とSafety Loadは別々に有効にして、同じ場面で視点切替または連続ロードを試す。21のUSLEEPは3つのDLCを所有する環境で独立して行う。

実装とPC試験の根拠は[第一弾の開発記録](STATUS.md)、[固定版・配布バージョン](SKSE_IOS_PLAN.md#first-wave-gameplay-checks)、[型付き関数の公開](../ios/runtime-port/classic_papyrusutil.c)、[素材の配置試験](../tests/test_mod_archive.py)、[HDTの標準XMLの試験](../tests/test_mod_hdt_xml.py)を参照。

### 通常版67でPapyrusUtilのリスト保存を試す

1. JsonUtilの保存ファイルがまだない新しいプロファイルを作る。PapyrusUtil 3.3と確認用の `PapyrusUtil-List-Check.zip` を追加して有効にし、「MODの機能 → PapyrusUtil 3.3（一部対応）」のスイッチと `ClassicListCheck.esp` をオンにする。
2. アプリを完全に終了して開き直し、コピーしたセーブかニューゲームで始める。ゲームに入って約8秒後に説明が出る。説明を閉じ、続く確認メッセージの「Start」を選ぶ。
3. 「WRITE PASS」と6桁の番号が出たら、新しいスロットに手動保存する。保存が終わったらアプリを完全に終了する。「WRITE FAIL」が出た場合はその場で試験を終了する。
4. 同じプロファイルで今のセーブをロードする。約8秒後に「READ PASS」と先ほどと同じ6桁の番号が出れば、整数・文字列・小数の3種類のリストを再起動後に読み戻せた。

## 2026-11-21　Linux環境での引き継ぎ

この記録はClaudeのLinux環境で確認した当時の範囲を示す。現在の実装、対応範囲と実機確認状況は [STATUS.md](STATUS.md) と [第一弾計画](MOD_FIRST_WAVE_PLAN.md) を参照。

作業ブランチ `claude/skyrim-ios-first-wave-mods-rfhjq7`（元は `codex/first-wave-apple-check` の `3bf2aaf`）。この環境には固定版生成物、`TESV_unpacked.exe`、所有者のMOD、Apple SDK、実機がない。そのため、下の項目はコミット済みの実装と試験を土台に、入力が揃った環境で次を実行する。入力や所有者のデータはリポジトリに入れない。

### 当時の共通の準備

```sh
cd pc-aot
mkdir -p vendor && git init -q vendor/skydream
git -C vendor/skydream remote add origin https://github.com/meizfl/skydream.git
git -C vendor/skydream fetch --depth=1 origin ecf814f58292d70ad5cfb19a5c61b5d8d8006a4a
git -C vendor/skydream checkout -q --detach FETCH_HEAD
export SKYRIM_SKYDREAM_SOURCE=$PWD/vendor/skydream SKYDREAM_SOURCE_DIR=$PWD/vendor/skydream
# 固定版生成物と所有者の入力があるとき
export SKYRIM_TEST_OWNED_CLASSIC_LIFT=<private-generation> SKYRIM_TEST_OWNED_LE_EXE=<TESV_unpacked.exe>
```

`scripts/fetch-mod-codecs.sh`（bcdec、stb）はこの環境では実行できなかった。テクスチャ変換を使う試験はMacか、許可された環境で実行する。

### 当時の項目別記録

| 項目 | リポジトリで固定済み | 必要な入力 | 実行コマンド | 期待結果 |
| --- | --- | --- | --- | --- |
| 1 SKSE / SkyUI | バージョン値・INI・`IOS_CLASSIC_RELEASE` 1回（`test_classic_skse_ini`）、再登録の置換・初期メニュー状態・リバートで登録を消さない・コールバック再登録の安全性（`test_classic_skyui_regression`）。メニュー表示中の操作部品の判定 `skyrim_mobile_overlay_menu_mode` | 所有者のビルド22の画像と記録、実機 | 起動記録の `IOS_OVERLAY_LAYOUT`、`IOS_DRAWABLE pixels=`、`IOS_GRAPHICS resolution=` を取得 | H1（操作部品の重なり）なら `top_controls_max_y` が上端のカテゴリ列と重なる。H1が確定したら `skyrim_mobile_tick` の0.5秒区間で `skse_menu_view` を確認し、`skyrim_mobile_overlay_menu_mode` で隠す。H2/H3は固定版生成物の調査 |
| 2 Fuz / Precache Killer / 髪型 | 設定、音声選択、字幕、先読み入口の試験 | 固定版生成物、Fuz 6.1、Precache Killer 1.3、髪型パッケージ | `cd experiments/fuz-voice && SKYRIM_TEST_SANITIZERS=1 python3 -B -m unittest -v test_voice_fallback`、`(cd experiments/classic-chargen-precache && python3 -B -m unittest -v test_chargen_precache)` | 全件合格（この環境ではFuz 8件中4件がスキップ） |
| 3 PapyrusUtil / WL / 追加セーブ | 実DLLの保存と復元、通知と追加セーブの照合 | 同上と所有者のPapyrusUtil、コピーしたセーブ | `python3 -B experiments/classic-fresh-load/test_fresh_load.py --generation <gen> --sanitizers --compose`、`python3 -B experiments/classic-mod-events/test_mod_events.py --generation <gen> --sanitizers` | 合格。実機はMCMで設定を変え、アプリを再起動して値が戻ること |
| 4 RaceMenu / ECE / NiOverride | `.jslot` と `.slot` の読み取り、鼻の高さ（ID 12） | 同じキャラクターで1つだけ値を変えた `.jslot` と `.slot` の組 | `python3 -B -m unittest -v tests/test_mod_racemenu_preset.py tests/test_mod_ece_slot.py` | 実書き出しで値の向きと範囲が確定 |
| 5 骨格・体型・生成物・マスター | 競合、骨格の勝者、CBBE/UNP、生成物、マスター順の試験 | 所有者のBodySlide/FNIS出力、公式DLC | `python3 -B -m unittest discover -s tests -p 'test_mod_*.py'` | 合格。実機は各プロファイルで体型と動きを比較 |
| 6 Camera / Safety Load / HDT | カメラ観測、HighHeels高さ補正、タスクキュー通知の試験 | 固定版生成物 | `(cd experiments/classic-highheels && SKYRIM_TEST_OWNED_CLASSIC_LIFT=<gen> python3 -B -m unittest -v test_highheel_height)` | 全件合格。呼び出し位置・スレッド・参照の寿命は実機の記録で確定 |

実機の比較手順は [MOD_FIRST_WAVE_PLAN.md §8.4](MOD_FIRST_WAVE_PLAN.md#84-実機での比較同じipamod無効のプロファイルとの比較) に従う。
