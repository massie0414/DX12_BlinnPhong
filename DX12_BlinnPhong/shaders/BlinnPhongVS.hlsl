// =============================================================================
// BlinnPhongVS.hlsl - 頂点シェーダー
//   頂点をワールド空間へ変換し、ピクセルシェーダーへ位置と法線を渡す
// =============================================================================
#include "Common.hlsli"

PSInput main(VSInput vin)
{
    PSInput vout;

    float4 posW = mul(float4(vin.position, 1.0f), gWorld);
    vout.positionW = posW.xyz;
    vout.positionH = mul(posW, gViewProj);

    // 非一様スケールにも対応できるよう、法線は逆転置行列で変換する
    vout.normalW = mul(vin.normal, (float3x3)gWorldInvTranspose);

    return vout;
}
