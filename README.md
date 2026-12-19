# DX12_BlinnPhong

DirectX 12 で **Blinn-Phong 鏡面反射** を実装した最小構成のサンプルです。
光沢度（shininess）の異なる 5 つの球と市松模様の床を、周回する点光源でピクセル単位にライティングします。
キー操作で **Blinn-Phong / Phong / 拡散反射のみ / 鏡面反射のみ** を切り替えて、違いを見比べられます。

![screenshot](screenshot.png)

左の球ほど光沢度が低く（ハイライトが広くぼやける）、右へ行くほど光沢度が高く（ハイライトが小さく鋭い）なります。

## 動作環境

| 項目 | 内容 |
| --- | --- |
| OS | Windows 10 / 11 (x64) |
| IDE | Visual Studio 2026（「C++ によるデスクトップ開発」ワークロード） |
| ツールセット | v145 |
| Windows SDK | 10.0（インストール済みの最新版を使用） |
| GPU | Direct3D 12（Feature Level 11_0 以上）対応 GPU。無い場合は WARP で動作 |

外部ライブラリ（`d3dx12.h`、DirectXTK など）は使っていません。Windows SDK だけでビルドできます。

## ビルドと実行

### Visual Studio 2026 で

1. `DX12_BlinnPhong.sln` を開く
2. 構成を `Debug` または `Release`、プラットフォームを `x64` にする
3. `F5`（デバッグ実行）または `Ctrl+F5`

### コマンドラインで

「Developer PowerShell for VS 2026」から:

```powershell
msbuild DX12_BlinnPhong.sln /p:Configuration=Release /p:Platform=x64
```

```powershell
.\bin\x64\Release\DX12_BlinnPhong.exe
```

実行ファイルは `bin\x64\<構成>\`、中間ファイルは `obj\` に出力されます。

> Debug 構成では D3D12 デバッグレイヤーを有効にします。Windows の「オプション機能」から
> **Graphics Tools** をインストールしておくと、API の誤用が Visual Studio の出力ウィンドウに表示されます。

## 操作方法

| 入力 | 動作 |
| --- | --- |
| `1` | Blinn-Phong（既定） |
| `2` | Phong |
| `3` | 拡散反射（Lambert）のみ |
| `4` | 鏡面反射成分のみ |
| `↑` / `↓` | 全オブジェクトの光沢度を 2 倍 / 1/2 倍 |
| `R` | 光沢度の倍率をリセット |
| `Space` | 光源の移動を一時停止 / 再開 |
| 左ドラッグ / `←` `→` | カメラを回転 |
| マウスホイール | ズーム |
| `Esc` | 終了 |

現在のモードと光沢度の倍率はウィンドウタイトルに表示されます。

### スクリーンショットの保存

```powershell
.\bin\x64\Release\DX12_BlinnPhong.exe --capture out.bmp
```

起動から 120 フレーム目のバックバッファを BMP として保存し、自動で終了します（光源アニメーションは固定ステップなので、毎回同じ画像になります）。

## Blinn-Phong について

表面上の点でのベクトルを次のように定義します（すべて正規化済み）。

- **N** … 法線
- **L** … 表面から光源への方向
- **V** … 表面から視点への方向

最終的な色は「環境光 + 拡散反射 + 鏡面反射」です。

```
color = ambient * albedo
      + lightColor * ( albedo * max(N·L, 0)            // 拡散反射 (Lambert)
                     + specularColor * specular )       // 鏡面反射
```

### Phong（反射ベクトルを使う）

```
R        = reflect(-L, N)
specular = pow(max(R·V, 0), shininess)
```

### Blinn-Phong（ハーフベクトルを使う）

```
H        = normalize(L + V)
specular = pow(max(N·H, 0), shininess)
```

Blinn-Phong は反射ベクトル R の代わりに、L と V の中間にある **ハーフベクトル H** と法線 N の角度でハイライトを決めます。

- **計算が軽い**: 平行光源 + 遠方の視点なら H を定数として扱える
- **見た目が自然**: Phong は視線と光が浅い角度になると R·V が 90° を超えてハイライトが不自然に途切れますが、N·H は 90° を超えにくく、なめらかに減衰します（床面を低い角度から見ると違いが分かります）
- **指数の違い**: 同じ大きさのハイライトを得るには、Blinn-Phong の shininess を Phong のおよそ 4 倍にする必要があります。`2` キーで Phong に切り替えると、同じ値でもハイライトが小さくなることを確認できます

鏡面反射は `N·L > 0` のとき（光が当たっている面）だけ加算し、光源の裏側にハイライトが出ないようにしています。

## 実装のポイント

| 項目 | 内容 |
| --- | --- |
| 座標系 | 左手座標系。三角形は時計回りが表面（背面カリング有効） |
| シェーダー | Shader Model 5.1。ビルド時に FXC でコンパイルし、バイトコードをヘッダー（`obj\...\BlinnPhongVS.h` など）として exe に埋め込むため、実行時にシェーダーファイルは不要 |
| ルートシグネチャ | ルート CBV を 2 つ（`b0` = フレーム定数、`b1` = オブジェクト定数） |
| 定数バッファ | フレームごとにアップロードヒープを 1 本ずつ用意し、永続マップ。各要素は 256 バイト境界に配置 |
| 法線の変換 | ワールド行列の逆転置行列で変換し、ピクセルシェーダーで再正規化 |
| ガンマ | スワップチェーンは `R8G8B8A8_UNORM`、RTV は `R8G8B8A8_UNORM_SRGB`。シェーダーはリニア空間で計算し、書き込み時にハードウェアが sRGB へ変換 |
| 同期 | ダブルバッファ + フレームごとのフェンス値。次に使うバックバッファの GPU 処理完了だけを待つ |
| リサイズ | `WM_SIZE` で GPU 待機 → `ResizeBuffers` → RTV / 深度バッファを再作成。最小化中は描画しない |

## ファイル構成

```
DX12_BlinnPhong.sln                 ソリューション (Visual Studio 2026)
DX12_BlinnPhong/
  DX12_BlinnPhong.vcxproj           プロジェクト (v145, x64 Debug/Release)
  DX12_BlinnPhong.vcxproj.filters
  src/main.cpp                      ウィンドウ、D3D12 初期化、シーン、描画ループ
  shaders/Common.hlsli              定数バッファ・入出力構造体（C++ 側とレイアウト一致）
  shaders/BlinnPhongVS.hlsl         頂点シェーダー
  shaders/BlinnPhongPS.hlsl         ピクセルシェーダー (Blinn-Phong / Phong)
screenshot.png
```

## 改造のヒント

- `InitScene()` の `shininess[]` / `colors[]` を変えると、球の材質を変えられます
- `Update()` の `lightPos` / `lightColor` / `ambient` で光源を調整できます
- エネルギー保存を考慮する場合は、鏡面項に正規化係数 `(shininess + 8) / (8π)` を掛けると、光沢度を上げてもハイライトの総エネルギーがほぼ一定になります
