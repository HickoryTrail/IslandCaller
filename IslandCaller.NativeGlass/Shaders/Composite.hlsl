cbuffer CompositeFrame : register(b0)
{
    float4 screen; // physical size, touch direction
    float4 state; // glyph scale, opacity, button flag, enabled
    float4 button;
    float4 motion; // corner radius, rim lift, core lift, touch light
};
Texture2D<float4> sharpImage : register(t0);
Texture2D<float4> softImage : register(t1);
Texture2D<float4> glyphs : register(t2);
SamplerState linearClamp : register(s0);

// Material controls, independent of the lens prescription.
static const float panelBlur = 1.0;
static const float buttonBlur = .28;
static const float4 buttonTint = float4(0,0,0,0);
static const float indexGlass = 1.49;

// xy is the outward unit gradient, z the distance inside the perimeter.
float3 section(float2 local, float2 extent, float radius)
{
    float2 q = abs(local) - extent + radius;
    float2 v = max(q, 0);
    float len = length(v);
    float2 g = v / max(len, .00001);
    return float3(g * sign(local), radius - len - min(max(q.x,q.y),0));
}

// Unpolarized power reflectance. The transmitted cosine vanishes at TIR.
float fresnel(float a, float b, float ratio)
{
    float2 v = float2(a,ratio*a);
    float2 w = float2(ratio*b,b);
    float2 r = (v-w)/max(v+w,.00001);
    return dot(r,r)*.5;
}

float3 decode(float3 c)
{
    return c*(c*(c*.305306011+.682171111)+.012522878);
}

float3 encode(float3 c)
{
    c=saturate(c);
    return lerp(c*12.92,1.055*pow(c,1.0/2.4)-.055,step(.0031308,c));
}

float3 backdrop(float2 p,float blur)
{
    float2 uv=p/screen.xy;
    return lerp(sharpImage.SampleLevel(linearClamp,uv,0).rgb,
                softImage.SampleLevel(linearClamp,uv,0).rgb,blur);
}

// A plano-convex lens with a quarter-ellipse shoulder. z=b*sqrt(1-u^2),
// u=1-depth/a. Its analytic gradient determines both normal and path length.
float3 lens(float2 p,float3 s,bool control)
{
    float a=control ? 11.5+1.7*motion.y : 23;
    float b=control ? 6.8+1.5*motion.z : 13.8;
    float base=control ? 4.3 : 7.8;
    float gap=control ? 5.6+motion.y : 8;
    float u=saturate(1-max(s.z,.08)/a);
    float z=sqrt(saturate(1-u*u));
    float3 N=normalize(float3(s.xy*b*u,a*z));
    float3 I=float3(0,0,-1);
    float3 T=refract(I,N,1/indexGlass);
    float3 O=refract(T,float3(0,0,1),indexGlass);
    float front=fresnel(N.z,-dot(N,T),indexGlass);
    float rear=fresnel(-T.z,-O.z,1/indexGlass);
    // Sum the infinite series of incoherent internal bounces locally.
    float R=front+(1-front)*(1-front)*rear/max(1-front*rear,.0001);
    float2 travel=T.xy*((base+b*z)/max(-T.z,.01))
                 +O.xy*(gap/max(-O.z,.01));
    // Reserve one texel for filtering within the 25 px damage footprint.
    travel*=min(1,24*rsqrt(max(dot(travel,travel),.00001)));
    float blur=control ? buttonBlur : panelBlur;
    float3 through=decode(backdrop(p+travel,blur));

    // Two broad studio lights above and below the virtual screen.
    // The reflected view rotates twice as fast as the surface normal.
    float3 V=reflect(I,N);
    float2 axis=normalize(float2(-.18,1)+(control ? screen.zw*.25 : 0));
    float vertical=dot(V.xy,axis);
    float light=vertical*vertical;
    float strip=exp2(-20*(V.z+.42)*(V.z+.42));
    float env=.078+.32*light+strip*light*(1.05+(control ? motion.w : 0));
    float3 radiance=lerp(through,env.xxx,R);
    if(control)
    {
        float2 d=(p-button.xy)/button.zw-screen.zw*.72;
        radiance+=motion.w*.049*exp2(-dot(d,d)*2.7);
    }
    float3 result=encode(radiance);
    return control ? lerp(result,buttonTint.rgb,buttonTint.a) : result;
}

float4 main(float4 position : SV_Position) : SV_Target
{
    float2 p = position.xy;
    float2 local = p - button.xy;
    float3 shape = section(local, button.zw, motion.x);
    float coverage = smoothstep(-.75, .75, shape.z);
    float shadow = .24 * exp2(min(0, shape.z)*.85) * smoothstep(-6,-1,shape.z);
    if (coverage <= 0) return float4(0,0,0,shadow*state.y);

    float3 face = lens(p,shape,state.z > .5);
    float mask = glyphs.SampleLevel(linearClamp,.5+local/(screen.xy*state.x),0).a;
    if (mask > 0)
    {
        float3 mean = 0;
        [unroll] for(int i=-3;i<=3;i++)
            mean += backdrop(button.xy + float2(i*.23*button.z,0),1)/7;
        float luma = dot(decode(mean),float3(.2126,.7152,.0722));
        float ink = luma > .18 ? .025 : 1;
        face = lerp(face,ink.xxx,mask*lerp(.52,1,state.w));
    }
    return float4(face*coverage,coverage+(1-coverage)*shadow)*state.y;
}
