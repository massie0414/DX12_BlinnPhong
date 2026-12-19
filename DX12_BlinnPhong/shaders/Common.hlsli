// =============================================================================
// Common.hlsli
//   頂点シェーダー / ピクセルシェーダーで共有する定数バッファと入出力構造体
//   ※ C++ 側の FrameConstants / ObjectConstants とレイアウトを一致させること
// =============================================================================

// ライティングモード
#define MODE_BLINN_PHONG 0   // ハーフベクトル H を使う Blinn-Phong
#define MODE_PHONG       1   // 反射ベクトル R を使う古典的 Phong
#define MODE_DIFFUSE     2   // 拡散反射 (Lambert) のみ
#define MODE_SPEC_ONLY   3   // 鏡面反射成分のみ可視化

// オブジェクトフラグ
#define FLAG_NONE     0
#define FLAG_CHECKER  1      // 市松模様 (床)
#define FLAG_UNLIT    2      // ライティングなし (光源の目印)

// フレーム単位の定数 (b0)
cbuffer FrameCB : register(b0)
{
    float4x4 gViewProj;
    float3   gCameraPos;
    float    gShininessScale;   // 光沢度 (指数) に掛ける倍率
    float3   gLightPos;
    uint     gMode;
    float3   gLightColor;
    float    gAmbient;
};

// オブジェクト単位の定数 (b1)
cbuffer ObjectCB : register(b1)
{
    float4x4 gWorld;
    float4x4 gWorldInvTranspose; // 法線変換用 (ワールド行列の逆転置)
    float3   gAlbedo;            // 拡散反射色
    float    gShininess;         // 鏡面反射指数 (光沢度)
    float3   gSpecularColor;     // 鏡面反射色
    uint     gFlags;
};

struct VSInput
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
};

struct PSInput
{
    float4 positionH : SV_Position;
    float3 positionW : POSITION_WS;
    float3 normalW   : NORMAL_WS;
};
