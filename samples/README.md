# サンプルデータ

**日本語** · [English](../docs/en/samples.md) · [Русский](../docs/ru/samples.md)

以下のファイルは、ADW のテスト用に手作業で作成しました。時刻、CAN ID、データバイトはいずれも架空の値です。パーサー、解析、エクスポートの検証と操作練習に使えます。

| ファイル | 確認できる内容 |
| --- | --- |
| [classical-synthetic.candump](classical-synthetic.candump) | 4 フレーム。11 ビット／29 ビット ID、異なるバス上の同じ数値の ID、空と最大長のペイロード、マイクロ秒・ナノ秒の時刻。 |
| [rejected-synthetic.candump](rejected-synthetic.candump) | 1～3 行目は CAN FD、RTR、エラーフレーム。4～7 行目は範囲外の ID、奇数桁の 16 進数、空行、不正な時刻精度。8 行目は正常なフレームです。 |
| [traffic-analysis.candump](traffic-analysis.candump) | 5 フレーム、3 グループ。フィルターと統計の検証に使います。 |
| [can-export.candump](can-export.candump) | 書き出し後に再読み込みする 5 行の基準データ。1 ns の差、同じ数値の標準／拡張 ID、時刻の上限値を含みます。 |
| [steering-demo.candump](steering-demo.candump) と [steering-demo.dbc](steering-demo.dbc) | 7 フレームと 2 つの信号定義。保持時間を指定して操舵角のしきい値イベントを 1 件検出できます。 |

## 操舵角の検証

[プロジェクト概要の操作手順](../README.md)に従って、サンプルログと DBC を開きます。バスは `can0`、CAN ID は `0x321` です。`SteeringAngle` の値は順に **0°、2°、5°、8°、7°、2°、−1°** です。上昇方向、しきい値 5°、再検出幅 1°、保持時間 100 ms の設定では、3 番目のフレームでしきい値に達し、4 番目で確認されます。

## ロガーの取りこぼしカウンター

CAN モニターで[ロガーの記録](traffic-gaps/recorder.candump)を開き、12 行目と 13 行目の時刻を比較します。[別のカウンターログ](traffic-gaps/recorder-counter.csv)を CSV として開くと、その区間についてロガーが報告した値を照合できます。どちらも §30 用の合成データです。

## テストとチェックサム

`candump.fixtures` は最初の 2 ファイル、`traffic.session` と `desktop.traffic` は統計用のログ、`export.files`、`export.session`、`desktop.export` は書き出し用の基準データを使用します。以下は LF 改行での SHA-256 です。

```text
8b729a561e6fae5d063447507972f5e3ae6b9c94658cb8d386b3613b773420cd  classical-synthetic.candump
93ba10f64dcc78004097912faf99d4dbf02f7b1a044e49b664589ae698545164  rejected-synthetic.candump
a68ec982bbfc78b959465e452cf194b657e32b2e01cf4eb7429650b08882ffa4  traffic-analysis.candump
1d7c131306a5cc1de7423556cee690d84bb2ffd56e5e8fb133213c5639355d77  can-export.candump
b95fa09e19933ad2fc02199b1f9e8514e0e07df340d74c0c6c8ad2aed40ecb02  steering-demo.candump
964a651545fe801d0833906f77593b8f2e8a9cf4845d72102cfb43e3d28b97eb  steering-demo.dbc
```
