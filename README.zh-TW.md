# Retro UTAU Resampler

`retrores` 是相容 UTAU 的 resampler，重現 UTAU 0.4.19 內建 `resampler.exe` 的聲音，包括它特有的「嗡嗡聲」。

本程式只靠黑箱量測寫成：用原版渲染測試訊號，再量測它的輸出。沒有反組譯、反編譯，也沒有檢視原版執行檔的內容。本專案和 UTAU 及其作者無關，不含原版的任何程式碼。

[English](README.md)

## 準確度

用兩首完整的歌（CV、VCV 音源各一，每首約 355 個音符）和原版比較：

- 逐音音量差：平均 +0.15 dB，標準差 0.5～0.6 dB
- F4 唱「a」時的嗡嗡聲旁帶：+79 Hz、−32 dB，和原版相同

已知差異：音符最後約 15 ms 的上揚比原版小一點；高音時嗡嗡聲的調變稍弱；原版的 `W`、`X` flag 尚未實作。

## 編譯

需要 CMake 和 C 編譯器。

```
cmake -S retrores -B retrores/build
cmake --build retrores/build --config Release
```

執行檔在 `retrores/build/Release/retrores.exe`（MSVC）或 `retrores/build/retrores`。目前只在 Windows 上測試過，其他平台尚未測試。

## 使用

- **UTAU**：把 `retrores.exe` 複製到 UTAU 資料夾，在專案設定中選它當 resampler。
- **OpenUtau**：放進 `Resamplers` 資料夾，在音軌上選用（CLASSIC 引擎）。

命令列和 UTAU 的 resampler 相同：

```
retrores in.wav out.wav tone velocity flags offset length consonant cutoff intensity modulation !tempo pitchbend
```

音檔旁有 `.frq` 時會直接使用，包括 UTAU 的 32 位元工具寫進 `%LOCALAPPDATA%\VirtualStore` 的檔案。沒有的話會分析音高並寫出 `.frq`。

### Flags

| Flag | 效果 |
|---|---|
| `g` | 共振峰偏移，`2^(g/60)` |
| `t` | 音高偏移，單位 cent |
| `B` | 氣音 0–100（預設 50）：低於 50 降低氣音成分，高於 50 降低有聲成分 |
| `H` | 對整體套用一階低通，係數 `sqrt(H/100)` |
| `h` | 同樣的低通，只套用在有聲成分 |
| `C` `D` `E` | 混入梳狀濾波，零點分別在 22.05 / 11.025 / 7.35 kHz |
| `F` | 共振峰濾波 factor 乘上此值 |
| `L` | 共振峰濾波 factor 設為 `4·L`（優先於 `F`） |
| `a` | 取代 velocity 參數 |
| `P` | 峰值正規化強度 0–100（預設 86） |
| `N` | 跳過共振峰濾波 |
| `G` | 重新分析音高並改寫 `.frq` |

## 運作方式

1. **音高同步重取樣**：把來源分成週期成分（相鄰兩個週期的平均）和非週期的「氣音」成分。兩種成分的每個 grain 都依音高比例重取樣，用 4-tap 截斷 sinc 讀取；這個 sinc 的增益會隨讀取位置的小數部分起伏，這個起伏就是嗡嗡聲。氣音成分另外保留，只用於 `B` 和 `h` flag。
2. **共振峰濾波**：以 1024 點為一格，把結果的頻譜包絡拉回來源的包絡。低頻 bin 不會被放大，每一格的頻譜總量保持不變。
3. **正規化**：每個音符做峰值正規化（強度 `P`），再套用 flag 的濾波和 intensity。

## 授權

[MIT](LICENSE)
