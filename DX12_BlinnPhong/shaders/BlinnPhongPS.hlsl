// =============================================================================
// BlinnPhongPS.hlsl - ピクセルシェーダー
//   ピクセル単位で 環境光 + 拡散反射 (Lambert) + 鏡面反射 (Blinn-Phong / Phong)
//   を計算する
//
//   N : 表面の法線
//   L : 表面から光源への方向
//   V : 表面から視点への方向
//   H : ハーフベクトル = normalize(L + V)              ... Blinn-Phong
//   R : 反射ベクトル   = reflect(-L, N)               ... Phong
//
//   Blinn-Phong : spec = pow(max(dot(N, H), 0), shininess)
//   Phong       : spec = pow(max(dot(R, V), 0), shininess)
// =============================================================================
#include "Common.hlsli"

// 床用の市松模様
float3 CheckerAlbedo(float3 posW, float3 baseColor)
{
    float2 cell = floor(posW.xz);
    float  c    = fmod(abs(cell.x + cell.y), 2.0f);
    return baseColor * lerp(0.55f, 1.0f, c);
}

float4 main(PSInput pin) : SV_Target
{
    // 光源の目印などライティング不要なもの
    if (gFlags == FLAG_UNLIT)
    {
        return float4(gAlbedo, 1.0f);
    }

    // 補間で長さが変わるので再正規化する
    float3 N = normalize(pin.normalW);
    float3 L = normalize(gLightPos - pin.positionW);
    float3 V = normalize(gCameraPos - pin.positionW);

    float3 albedo = (gFlags == FLAG_CHECKER) ? CheckerAlbedo(pin.positionW, gAlbedo) : gAlbedo;

    // ---- 拡散反射 (Lambert) ----
    float NdotL = saturate(dot(N, L));
    float3 diffuse = albedo * NdotL;

    // ---- 鏡面反射 ----
    float shininess = max(gShininess * gShininessScale, 1.0f);
    float spec = 0.0f;
    if (NdotL > 0.0f) // 光が当たっていない面にはハイライトを出さない
    {
        if (gMode == MODE_PHONG)
        {
            float3 R = reflect(-L, N);
            spec = pow(saturate(dot(R, V)), shininess);
        }
        else
        {
            float3 H = normalize(L + V);
            spec = pow(saturate(dot(N, H)), shininess);
        }
    }
    float3 specular = gSpecularColor * spec;

    // ---- 合成 ----
    float3 ambient = gAmbient * albedo;
    float3 color;
    if (gMode == MODE_DIFFUSE)
    {
        color = ambient + gLightColor * diffuse;
    }
    else if (gMode == MODE_SPEC_ONLY)
    {
        color = gLightColor * specular;
    }
    else
    {
        color = ambient + gLightColor * (diffuse + specular);
    }

    // レンダーターゲットは sRGB フォーマットなので、ここではリニア値のまま出力する
    return float4(color, 1.0f);
}
