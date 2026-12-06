# ビルドとテスト

**日本語** · [English](en/development.md) · [Русский](ru/development.md)

デスクトップ版の対象は Windows x64 です。検証には CMake 3.25 以上、Ninja、Qt 6.12.0（Widgets と LinguistTools）、同じ Qt キットの MinGW-w64 15.1.0 x64 を使っています。PowerShell から CMake と Ninja を実行できるようにしてください。

## デスクトップアプリケーション

Qt を標準の `C:\Qt` にインストールした場合は、リポジトリ直下で次のコマンドを実行します。1 行目は Debug 版をビルドし、登録済みのテストを実行します。2 行目は Release 版で同じ処理を行い、アプリを起動します。キーボード操作のネイティブテストにはアクティブな Windows デスクトップが必要です。

```powershell
.\scripts\build.ps1 -Configuration Debug
.\scripts\build.ps1 -Configuration Release -Run
```

別の場所にインストールした場合は、`-QtRoot` と `-MingwRoot` でパスを指定します。Release 版の実行ファイルは `build/release/bin/adw.exe` です。

## Qt を使わずにライブラリをテストする

C++20 コンパイラーと Ninja が利用できる環境で、リポジトリ直下から実行します。

```powershell
cmake -S . -B build/portable -G Ninja -DADW_BUILD_DESKTOP=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/portable --parallel 4
ctest --test-dir build/portable -j 1 --output-on-failure
```

標準のテストで使用するログと DBC は[サンプル一覧](../samples/README.md)にあります。実車ログを使う受け入れテストは、対応する外部ファイルを指定したときに別途登録されます。

[プロジェクトの概要](../README.md)
