# Shizuku Tune

[日本語](#日本語) | [English](#english)

Analysis-based, natural-sounding pitch correction for vocals, as an Audio Unit (AUv2) and VST3 for macOS (Apple silicon and Intel) and a VST3 for Windows (x64 and ARM64).
It analyses the whole take first, then moves each note only as far as needed, keeping vibrato, scoops and the singer's phrasing.

---

## 日本語

歌のテイクを最初に通しで解析してから補正する、自然さ重視のピッチ補正プラグインです（macOS 用 Audio Unit / VST3、Windows 用 VST3）。

### ダウンロード

[最新のリリース](https://github.com/kojira/shizuku-tune/releases/latest)から、使う環境の zip をダウンロードします。入れ方は中の `INSTALL.txt` にあります。

- macOS 11 以降（Apple シリコン / Intel）: `ShizukuTune-…-macOS-universal.zip`（Audio Unit と VST3。Apple の公証は受けていません）
- Windows（ふつうの PC）: `ShizukuTune-…-Windows-x64.zip`
- Windows（ARM64 の DAW）: `ShizukuTune-…-Windows-arm64.zip`

### できること

- **伴奏からキーを推定**（転調にも対応）し、歌の音程（pYIN）と音の区切りを解析します。
- **一音ずつ控えめに補正**: 音の中心の高さだけを動かし、ビブラート・しゃくり・語尾・音のつなぎは残します。声の響き（フォルマント）は保ちます。
- **正解のメロディーに合わせる**: Synthesizer V のプロジェクト（`.svp`）、MIDI（`.mid`）、ガイドの歌（`.wav`）を読み込むと、フレーズごとに一番合う正解を選んで寄せます（オクターブ違い・掛け合いの拍ずらしにも対応）。届ききらずに中途半端に移っている所は、正解の音符ごとに区切って目標の音程の線へ寄せます。
- **強さ・しきい値**: 補正の強さ（0〜100%）と、補正しない小さなずれ（セント）を調整できます。
- **手直し（プラグイン画面）**: 音の四角を上下にドラッグすると半音ずつ動きます。音をクリックするとパネルに元の高さ・自動の目標・今の目標が出て、音名＋セント（例 `D5 +3`、±1 セント）、半音上／下、補正しない、自動に戻す、ここで分ける、前／後ろとつなげる が使えます。Cmd（Windows は Ctrl）＋クリックで音を追加・解除、Shift＋クリックで間の音をまとめて選択、空いている所をドラッグで範囲内の音を選択でき、選んだ音のどれかをドラッグすると全部が同じ半音数だけ動きます（パネルの操作も選んだ全部に効きます）。取り消し・やり直しは Cmd/Ctrl+Z・Shift+Cmd/Ctrl+Z。直した所だけ裏で作り直します。
- **試聴**: 音や範囲をクリックするとその部分（補正後）を 1 回鳴らします。ドラッグ中は行き先の高さで鳴らします。DAW が止まっていても鳴り、DAW の再生が始まると止まります。
- **表示**: ズーム（Cmd/Ctrl＋ホイール、ピンチ、ボタン）、スクロール（ホイール）、全体表示、DAW の再生位置の線と追従、正解のメロディーの表示切り替え。
- 手直しは取り込み方式では `captures/<id>/edits.json` とプロジェクト（プラグインの状態）に、ARA ではプロジェクトの ARA データに保存され、取り込み直し・解析し直しても時刻で同じ音に当てて残ります。JSON はコマンドラインの `--edits` と同じ形式です（`src/correction/NoteEdits.h`）。

### Logic Pro での使い方（取り込み方式）

Apple シリコンの Logic Pro はプラグインを別プロセスで動かすため ARA が使えません。そのため Melodyne の「転送」と同じく、**1 回再生して取り込む**方式で使います（Rosetta は不要です）。

1. 歌のトラックに **Shizuku Tune** を差します。
2. プラグイン画面上部の **Side Chain** で伴奏のトラックを選びます（なくても動きますが、キーの推定には伴奏があると確実です）。
3. **取り込み** を押して、曲を再生します。停止すると自動で解析と補正が始まります。
4. 「準備完了」と出たら、再生すると補正した歌が鳴ります。バウンスでも同じ音になります。
5. 必要なら **正解を追加...** でガイドの `.svp` / `.mid` を読み込みます。
6. 歌のリージョンを動かしたり録り直したりしたら **取り込み直し** を押してください。

取り込んだ音と結果は `~/Library/Application Support/ShizukuTune/captures/` に保存され、プロジェクトを開き直しても取り込み直しは不要です。

### ARA に対応した DAW（REAPER など）

一覧に出るのは **Shizuku Tune** 1 つだけで、ARA に対応した DAW では自動で ARA として動きます。再生して取り込む必要はありません。

1. 歌のトラックに差します（REAPER では、ほかの FX が先にあっても自動で先頭に入ります）。
2. キーも推定するには、伴奏のトラックにも差します（差していないトラックはプラグインから見えません。補正されるのは歌だけです）。
3. 画面で歌と伴奏のトラックを選び、**解析** を押します。
4. 設定、トラックの選択、正解のファイルの場所、手直しはプロジェクトに保存され、開き直すと自動で解析し直します。

macOS の REAPER 7.56 で、補正、書き出し、保存と開き直しを確認しています。Studio One では未確認です。

### Windows（VST3）

1. 上の「ダウンロード」から zip を取って展開します。
2. 中の `Shizuku Tune.vst3` をフォルダごと `C:\Program Files\Common Files\VST3` に置き、DAW でプラグインを再スキャンします。
3. ARA を使わない DAW では、使い方は上の取り込み方式と同じです: 歌のトラックに差し、伴奏をサイドチェーンに入れて **取り込み** を押し、1 回再生します。
4. ARA に対応した DAW（REAPER など）では自動で ARA として動くので、3 の代わりに上の「ARA に対応した DAW」の手順で使います。

取り込みは `%APPDATA%\ShizukuTune\captures\` に保存されます。Windows の DAW（REAPER を含む）での動作は未確認です。

### ビルド

```sh
git clone --recursive https://github.com/kojira/shizuku-tune.git
cd shizuku-tune
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target ShizukuTune_AU
cp -R "build/ShizukuTune_artefacts/Release/AU/Shizuku Tune.component" ~/Library/Audio/Plug-Ins/Components/
auval -v aufx Shzt Kjra
```

必要なもの: macOS、Xcode、CMake 3.22 以上、Ninja。arm64 + x86_64 の両方入りでビルドされます。VST3 は `--target ShizukuTune_VST3` で `build/ShizukuTune_artefacts/Release/VST3/Shizuku Tune.vst3` にできます。

Windows では Visual Studio 2022（C++）の開発者コマンドプロンプトで同じ `cmake` を実行し、`--target ShizukuTune_VST3` でビルドします。

---

## English

### Download

Get the zip for your system from the [latest release](https://github.com/kojira/shizuku-tune/releases/latest); `INSTALL.txt` inside explains where the files go.

- macOS 11 or later (Apple silicon / Intel): `ShizukuTune-…-macOS-universal.zip` (Audio Unit and VST3, not notarised by Apple)
- Windows (most PCs): `ShizukuTune-…-Windows-x64.zip`
- Windows (ARM64-native DAWs): `ShizukuTune-…-Windows-arm64.zip`

### Features

- **Key from the accompaniment** (chroma + Krumhansl–Kessler profiles, modulation-aware sections), **pitch** with pYIN, and note segmentation.
- **Gentle per-note correction**: only a note's centre is moved; vibrato, scoops, falls and connections stay. The voice is moved pulse by pulse, so formants are preserved.
- **Reference melodies**: Synthesizer V `.svp`, MIDI `.mid` or a guide `.wav`. Per sung phrase the best-matching candidate is chosen (any octave, also shifted by whole beats for call-and-response). Where a reference exists, the sung line is aligned to its notes and corrected along a target pitch curve, so notes the singer never quite reaches are pulled onto the target while vibrato stays.
- **Strength / threshold** controls.
- **Hand edits in the plug-in window**: drag a note box up / down by semitones; click a note for a panel with its sung pitch, automatic and current target, a pitch entry (`D5 +3`, ±1 cent), semitone up / down, keep (no correction), back to automatic, split here, join with the previous / next note. Cmd (Ctrl on Windows) + click adds / removes a note, Shift + click selects the notes in between, dragging on empty space selects a range; dragging any selected note moves all of them (the panel acts on all of them too). Undo / redo with Cmd/Ctrl+Z and Shift+Cmd/Ctrl+Z. Only the spans around edited notes are rendered again, in the background.
- **Previews**: clicking a note or a range plays that part (corrected) once; while dragging, the note sounds at its new pitch. Previews are added to the plug-in's output also while the host is stopped, and stop when the host starts playing.
- **View**: zoom (Cmd/Ctrl + wheel, pinch, buttons), scroll (wheel), show all, the host playhead with follow mode, and the correct melody on / off.
- Edits are stored in `captures/<id>/edits.json` and the plug-in state (capture mode) or the ARA archive (ARA), and find their notes again by time after a new capture or analysis. The JSON is the command line's `--edits` format (`src/correction/NoteEdits.h`).

### Using it in Logic Pro (capture mode)

Logic Pro on Apple silicon hosts Audio Units out of process, which does not carry ARA. Shizuku Tune therefore offers a **play-once capture** mode, like Melodyne's "Transfer" (no Rosetta needed):

1. Insert **Shizuku Tune** on the vocal track.
2. Choose the accompaniment track in the plug-in window's **Side Chain** menu (optional, but it makes the key detection reliable).
3. Press **取り込み** (Capture) and play the song. When the transport stops, analysis and correction run automatically.
4. When it shows 「準備完了」 (ready), playback and bounces use the corrected vocal.
5. Optionally add reference melodies with **正解を追加...** (Add reference).
6. After moving or re-recording the vocal, press **取り込み直し** (Capture again).

Captures are stored in `~/Library/Application Support/ShizukuTune/captures/`; the project keeps only an id and the settings.

### ARA hosts (REAPER and others)

There is a single **Shizuku Tune** entry; ARA hosts use it as ARA automatically, so nothing has to be captured.

1. Insert it on the vocal track (REAPER puts it first in the chain automatically, even when other FX are already there).
2. For key detection insert it on the accompaniment track too (tracks without it are invisible to the plug-in; only the vocal is corrected).
3. Choose the vocal and accompaniment tracks in the window and press **解析** (Analyse).
4. Settings, track choices, reference file paths and hand edits are saved in the project; opening it analyses again automatically.

Correction, rendering, saving and reopening are verified in REAPER 7.56 on macOS. Studio One is not yet verified.

### Windows (VST3)

1. Get the zip from "Download" above and extract it.
2. Put the whole `Shizuku Tune.vst3` folder into `C:\Program Files\Common Files\VST3` and rescan plug-ins in the DAW.
3. In DAWs without ARA, use the capture mode as above: insert it on the vocal track, route the accompaniment to the side chain, press **取り込み** (Capture) and play once.
4. ARA hosts (REAPER and others) use it as ARA automatically: follow "ARA hosts" above instead of step 3.

Captures are stored in `%APPDATA%\ShizukuTune\captures\`. Operation in Windows DAWs (including REAPER) is not yet verified.

### Building

```sh
git clone --recursive https://github.com/kojira/shizuku-tune.git
cd shizuku-tune
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target ShizukuTune_AU
cp -R "build/ShizukuTune_artefacts/Release/AU/Shizuku Tune.component" ~/Library/Audio/Plug-Ins/Components/
auval -v aufx Shzt Kjra
```

Requires macOS, Xcode, CMake ≥ 3.22 and Ninja. The component is built for arm64 and x86_64. `--target ShizukuTune_VST3` builds `build/ShizukuTune_artefacts/Release/VST3/Shizuku Tune.vst3`.

On Windows, run the same `cmake` commands from a Visual Studio 2022 (C++) developer prompt and build `--target ShizukuTune_VST3`.

### Command-line tools and tests

```sh
cmake -S . -B build-analysis -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHIZUKU_BUILD_PLUGIN=OFF
cmake --build build-analysis && (cd build-analysis && ctest --output-on-failure)

./build-analysis/shizuku-synth /tmp/out 9 minor voice            # synthetic test signals (known key / pitch)
./build-analysis/shizuku-analyze vocal.wav accompaniment.wav      # key and notes as JSON (either may be "-")
./build-analysis/shizuku-correct vocal.wav accompaniment.wav out.wav [--strength 100] [--threshold 25] \
    [--reference part.svp|part.mid|guide.wav[@offset]]... [--choose auto|N] [--bpm N] [--edits edits.json] [--report]
./build-analysis/shizuku-reference-error sung.wav part.svp[@offset] [--after corrected.wav] [--notes]
```

- `shizuku-edit-session`: keeps one take in memory and re-renders only around hand-edited notes (one JSON command per line on stdin), for interactive front ends.
- `shizuku-render-view`: draws the plug-in's pitch view to a PNG.
- `shizuku-au-capture-check` (plug-in build): loads the built component through AudioToolbox, feeds a vocal and a side-chain accompaniment, captures, and compares the corrected output with a file (e.g. `shizuku-correct`'s output).
- Tests: key detection over all 24 keys, correction accuracy and vibrato preservation, reference selection / alignment, hand edits, and an offline host simulation of the capture mode with hand edits and previews (`capture-session-test`).

`out.wav` is 32-bit float: pitch shifting changes the phase relation between harmonics, so the peak can rise by 1–2 dB while the level falls slightly; nothing is limited.

### Layout

- `src/analysis/` — JUCE-free analysis: key detection, pYIN pitch tracking, note segmentation, tempo, reference melodies (`.svp` / `.mid` / guide `.wav`) and their per-phrase selection and alignment.
- `src/correction/` — correction planning (per-note shifts, target pitch curves, connections) and pitch-synchronous rendering; hand edits.
- `src/plugin/` — the plug-in (Audio Unit / VST3): ARA document controller and playback renderer, capture mode (`CaptureSession`), editor and pitch view.
- `tools/`, `tests/` — command-line tools and tests.
- `external/` — JUCE (submodule, `8.0.17-security`) and ARA SDK (`releases/2.3.0`, ARA_API and ARA_Library) (submodules).

### Licence

Shizuku Tune is licensed under the **GNU Affero General Public License v3.0** (see `LICENSE`), as required by its use of JUCE under the AGPLv3.
Third-party components keep their own licences: JUCE (AGPLv3 / commercial), ARA SDK (Apache 2.0, `external/ARA_SDK/*/LICENSE.txt`).
ARA is a trademark of Celemony Software GmbH. Logic Pro and Audio Units are trademarks of Apple Inc.
