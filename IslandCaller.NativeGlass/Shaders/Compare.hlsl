Texture2D<float4> Current : register(t0);
Texture2D<float4> Previous : register(t1);

void main(float4 position : SV_Position)
{
    int3 p = int3(position.xy, 0);
    if (all(Current.Load(p).rgb == Previous.Load(p).rgb)) discard;
}
