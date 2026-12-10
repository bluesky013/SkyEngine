#include <aurora/pipeline/TsaaPass.slangh>
#include <aurora/pipeline/SceneTsaaConstants.slangh>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
int2 Limit(int2 p) { return clamp(p, int2(0), int2(gTsaa.extentJitter.xy)-1); }
float3 ToYCoCg(float3 c) { return float3(dot(c, float3(.25,.5,.25)), c.r*.5-c.b*.5, c.g*.5-c.r*.25-c.b*.25); }
float3 FromYCoCg(float3 c) { return float3(c.x+c.y-c.z, c.x+c.z, c.x-c.y-c.z); }
bool IsValidRawDepth(float d) { return isfinite(d) && d >= 0 && d <= 1; }
bool IsBackgroundDepth(float d) { return gTsaa.temporal.x > .5 ? d <= 0 : d >= 1; }
float LinearDepthFromRaw(int2 p, float d, float4 zRow, float4 wRow)
{
    if (!IsValidRawDepth(d)) return -1;
    if (IsBackgroundDepth(d)) return 0;
    float2 uv = (float2(p)+.5)/gTsaa.extentJitter.xy;
    float4 clip = float4(uv*float2(2,-2)+float2(-1,1), d, 1);
    float w = dot(wRow, clip);
    if (!isfinite(w) || abs(w) < 1e-8) return -1;
    float z = abs(dot(zRow, clip)/w);
    return isfinite(z) && z > 0 ? z : -1;
}
int2 SurfaceRaw(int2 base, out float chosenRaw)
{
    bool reverse = gTsaa.temporal.x > .5;
    int2 chosen = Limit(base);
    chosenRaw = gDepth.Load(int3(chosen,0));
    bool hasGeometry = false;
    float best = reverse ? -1.0 : 2.0;
    for (int y=-1; y<=1; ++y) for (int x=-1; x<=1; ++x) {
        int2 p = Limit(base+int2(x,y));
        float d = gDepth.Load(int3(p,0));
        if (!IsValidRawDepth(d) || IsBackgroundDepth(d)) continue;
        if (!hasGeometry || (reverse ? d > best : d < best)) {
            hasGeometry = true;
            best = d;
            chosen = p;
            chosenRaw = d;
        }
    }
    return chosen;
}
float4 MotionAt(int2 p, float z, float2 outputUv)
{
    if (z < 0) return 0;
    if (z > 0) return gMotion.Load(int3(p,0));
    // Orthographic sky has no perspective divide; unchanged orientation has zero motion.
    if (gTsaa.temporal.w > .5) return float4(0,0,0,1);
    float2 rasterUv = outputUv + gTsaa.extentJitter.zw/gTsaa.extentJitter.xy;
    float4 world = mul(gTsaa.inverseViewProjection, float4(rasterUv*float2(2,-2)+float2(-1,1),.5,1));
    float4 direction = float4(world.xyz-gTsaa.cameraPosition.xyz*world.w,0);
    float4 previous = mul(gTsaa.previousViewProjection,direction);
    if (!all(isfinite(previous)) || previous.w <= 1e-8) return 0;
    float2 uv = previous.xy/previous.w*float2(.5,-.5)+.5;
    return float4(uv-outputUv,0,1);
}
float3 ClipHistory(float3 h, float3 c, float3 low, float3 high)
{
    float3 direction=h-c;
    float t=1;
    for (uint i=0;i<3;++i) {
        if (direction[i]>1e-8) t=min(t,(high[i]-c[i])/direction[i]);
        if (direction[i]<-1e-8) t=min(t,(low[i]-c[i])/direction[i]);
    }
    return clamp(c+direction*saturate(t),low,high);
}
float3 ReasonColor(uint reason)
{
    if (reason==TSAA_REASON_ACCEPTED) return float3(0,.5,0);
    if (reason==TSAA_REASON_NO_HISTORY) return 0;
    if (reason==TSAA_REASON_INVALID_CURRENT) return float3(1,0,1);
    if (reason==TSAA_REASON_INVALID_MOTION) return float3(1,1,0);
    if (reason==TSAA_REASON_OUT_OF_BOUNDS) return float3(0,0,1);
    if (reason==TSAA_REASON_INVALID_HISTORY) return float3(0,1,1);
    if (reason==TSAA_REASON_DEPTH_MISMATCH) return float3(1,0,0);
    if (reason==TSAA_REASON_REACTIVE) return float3(1,.5,0);
    return 1;
}
float4 Resolve(float4 position, uint outputMode)
{
    float2 extent = gTsaa.extentJitter.xy;
    int2 maxPixel = int2(extent) - 1;
    float2 center = position.xy + gTsaa.extentJitter.zw;
    int2 base = int2(floor(center));
    bool reverse = gTsaa.temporal.x > .5;
    float3 taps[9];
    float depths[9];
    float scale = 1;
    bool validCurrent = true;
    int2 surface = Limit(base);
    bool hasGeometry = false;
    float bestRaw = reverse ? -1.0 : 2.0;
    for (int y=-1; y<=1; ++y) for (int x=-1; x<=1; ++x) {
        int idx = (y + 1) * 3 + (x + 1);
        int2 p = Limit(base + int2(x, y));
        float3 c = gCurrent.Load(int3(p, 0)).rgb;
        if (!all(isfinite(c))) { validCurrent = false; c = 0; }
        else scale = max(scale, max(abs(c.r), max(abs(c.g), abs(c.b))));
        taps[idx] = c;
        float d = gDepth.Load(int3(p, 0));
        depths[idx] = d;
        if (IsValidRawDepth(d) && !IsBackgroundDepth(d)) {
            if (!hasGeometry || (reverse ? d > bestRaw : d < bestRaw)) {
                hasGeometry = true;
                bestRaw = d;
                surface = p;
            }
        }
    }
    float surfaceRaw = hasGeometry ? bestRaw : depths[4];
    bool centerIsGeometry = IsValidRawDepth(depths[4]) && !IsBackgroundDepth(depths[4]);
    float3 current=0, mean=0, squared=0;
    float3 low=3.402823e38, high=-3.402823e38;
    float total=0, reactive=gTsaa.options.y;
    for (int y=-1; y<=1; ++y) for (int x=-1; x<=1; ++x) {
        int idx = (y + 1) * 3 + (x + 1);
        int2 p = Limit(base + int2(x, y));
        float3 c = taps[idx] / scale;
        float2 distance = abs(float2(base + int2(x, y)) + .5 - center);
        // Unit support preserves affine samples and avoids extra blur at zero jitter.
        float weight = max(0, 1 - distance.x) * max(0, 1 - distance.y);
        current += c * weight; total += weight;
        float3 value = ToYCoCg(c);
        low = min(low, value); high = max(high, value);
        mean += value; squared += value * value;
        float response = gReactive.Load(int3(p, 0)).r;
        if (!isfinite(response)) validCurrent = false;
        else if (!(centerIsGeometry && IsValidRawDepth(depths[idx]) && IsBackgroundDepth(depths[idx])))
            reactive = max(reactive, response);
    }
    current /= max(total, 1e-8);
    float4 zRow = mul(gTsaa.view[2], gTsaa.inverseViewProjection);
    float4 wRow = gTsaa.inverseViewProjection[3];
    float surfaceZ = LinearDepthFromRaw(surface, surfaceRaw, zRow, wRow);
    float2 uv = position.xy / extent;
    float4 motion = MotionAt(surface, surfaceZ, uv);
    // Compute pixel-space history position directly to avoid non-POT uv*extent rounding drift.
    float2 historyPosition = position.xy + motion.xy * extent - .5;
    uint reason = TSAA_REASON_ACCEPTED;
    if (!validCurrent || !isfinite(reactive)) reason = TSAA_REASON_INVALID_CURRENT;
    else if (gTsaa.options.x <= 0) reason = TSAA_REASON_NO_HISTORY;
    else if (gTsaa.options.y > 0) reason = TSAA_REASON_UNKNOWN_RESPONSE;
    else if (motion.w <= 0 || !all(isfinite(motion))) reason = TSAA_REASON_INVALID_MOTION;
    else if (!all(isfinite(historyPosition)) || !all(historyPosition >= 0) || !all(historyPosition <= extent - 1)) reason = TSAA_REASON_OUT_OF_BOUNDS;
    bool valid = reason == TSAA_REASON_ACCEPTED;
    float2 safeHistoryPos = valid ? historyPosition : float2(0, 0);
    int2 hbase = int2(floor(safeHistoryPos));
    float2 fraction = safeHistoryPos - float2(hbase);
    float ratio = gTsaa.exposure.x / gTsaa.exposure.y;
    if (reason == TSAA_REASON_ACCEPTED && (!all(isfinite(gTsaa.exposure.xy)) || !all(gTsaa.exposure.xy > 0) || !isfinite(ratio) || ratio <= 0))
        reason = TSAA_REASON_INVALID_HISTORY;
    valid = reason == TSAA_REASON_ACCEPTED;
    float3 history = 0;
    if (valid) {
        // Minmod axial slope relaxes grazing-plane depth tolerance without accepting silhouette jumps.
        float slopeX = 0, slopeY = 0;
        if (surfaceZ > 0 && motion.z > 0) {
            int2 pL = Limit(surface - int2(1, 0)), pR = Limit(surface + int2(1, 0));
            int2 pU = Limit(surface - int2(0, 1)), pD = Limit(surface + int2(0, 1));
            float zL = LinearDepthFromRaw(pL, gDepth.Load(int3(pL, 0)), zRow, wRow);
            float zR = LinearDepthFromRaw(pR, gDepth.Load(int3(pR, 0)), zRow, wRow);
            float zU = LinearDepthFromRaw(pU, gDepth.Load(int3(pU, 0)), zRow, wRow);
            float zD = LinearDepthFromRaw(pD, gDepth.Load(int3(pD, 0)), zRow, wRow);
            if (zL > 0 && zR > 0) {
                float a = surfaceZ - zL, b = zR - surfaceZ;
                if (a * b > 0) slopeX = min(abs(a), abs(b));
            }
            if (zU > 0 && zD > 0) {
                float a = surfaceZ - zU, b = zD - surfaceZ;
                if (a * b > 0) slopeY = min(abs(a), abs(b));
            }
            float depthScale = clamp(motion.z / max(surfaceZ, 1e-5), .5, 2.0);
            slopeX *= depthScale;
            slopeY *= depthScale;
        }
        float baseTolerance = max(gTsaa.filter.z, gTsaa.filter.w * motion.z);
        bool finiteHistory = true, matchingDepth = true;
        for (int y=0; y<2; ++y) for (int x=0; x<2; ++x) {
            int2 p = min(hbase + int2(x, y), maxPixel);
            float z = gHistoryDepth.Load(int3(p, 0));
            float3 c = gHistory.Load(int3(p, 0)).rgb;
            finiteHistory = finiteHistory && isfinite(z) && all(isfinite(c)) && z >= 0;
            float tapTolerance = baseTolerance + slopeX * abs(float(x) - fraction.x) + slopeY * abs(float(y) - fraction.y);
            matchingDepth = matchingDepth && ((motion.z == 0 && z == 0) ||
                (motion.z > 0 && z > 0 && abs(z - motion.z) <= tapTolerance));
            float weight = (x ? fraction.x : 1 - fraction.x) * (y ? fraction.y : 1 - fraction.y);
            history += ((c / scale) * ratio) * weight;
        }
        if (!finiteHistory || !all(isfinite(history))) reason = TSAA_REASON_INVALID_HISTORY;
        else if (!matchingDepth) reason = TSAA_REASON_DEPTH_MISMATCH;
        else if (reactive >= 1) reason = TSAA_REASON_REACTIVE;
        valid = reason == TSAA_REASON_ACCEPTED;
    }
    float w = 0;
    float3 color = current;
    if (valid && isfinite(reactive)) {
        mean /= 9; squared /= 9;
        float3 sigma = sqrt(max(squared - mean * mean, 0));
        low = max(low, mean - gTsaa.filter.y * sigma); high = min(high, mean + gTsaa.filter.y * sigma);
        float3 c = ToYCoCg(current), h = ToYCoCg(history);
        float invP = 1.0 / gTsaa.exposure.x;
        float physScale = isfinite(scale * invP) ? min(scale * invP, 1e6) : 1e6;
        float lumaC = max(c.x, 0) * physScale;
        float lumaH = max(h.x, 0) * physScale;
        float tmC = lumaC / (1.0 + lumaC);
        float tmH = lumaH / (1.0 + lumaH);
        float contrast = abs(tmH - tmC) / max(max(tmH, tmC), 1e-5);
        float lumaConfidence = lerp(.25, 1.0, saturate(1.0 - contrast));
        float movement = length(motion.xy * extent);
        w = gTsaa.filter.x * lerp(1, .2, saturate(movement / 16)) * lumaConfidence * (1 - saturate(reactive));
        float3 clippedH = ClipHistory(h, clamp(c, low, high), low, high);
        history = FromYCoCg(clippedH);
        // Karis-weighted linear blend suppresses single-frame HDR specular spikes without breaking extreme constants.
        float kc = 1.0 / (1.0 + lumaC);
        float kh = 1.0 / (1.0 + max(clippedH.x, 0) * physScale);
        float wc = (1 - w) * kc;
        float wh = w * kh;
        color = (wc * current + wh * history) / max(wc + wh, 1e-12);
    }
    color *= scale;
    if (!all(isfinite(color)) || !validCurrent) color = 0;
    if (outputMode==2) return float4(float(reason)/255,saturate(w),all(isfinite(motion)) && motion.w>0 ? 1 : 0,1);
    if (outputMode==1) {
        uint mode=uint(gTsaa.options.z);
        if (mode==1) color=all(isfinite(motion))?float3(clamp(motion.xy,-1,1)*8+.5,0):0;
        if (mode==2) color=all(isfinite(motion)) && motion.w>0 ? 1 : 0;
        if (mode==3) color=float3(reactive,reactive,reactive);
        if (mode==4) color=float3(w,w,w);
        if (mode==5) {
            uint reason=uint(gTsaa.temporal.y);
            color=float3(reason & 1, (reason >> 1) & 1, (reason >> 2) & 1);
        }
        if (mode==6) color=gTsaa.temporal.zzz/7;
        if (mode==7) color=ReasonColor(reason);

    }
    return float4(color,1);
}
float4 FSResolve(float4 p : SV_Position) : SV_Target { return Resolve(p,0); }
float4 FSDebug(float4 p : SV_Position) : SV_Target { return Resolve(p,1); }
float4 FSStatistics(float4 p : SV_Position) : SV_Target { return Resolve(p,2); }
float FSDepth(float4 p : SV_Position) : SV_Target
{
    float2 center=p.xy+gTsaa.extentJitter.zw;
    int2 base=int2(floor(center));
    for (int y=-1;y<=1;++y) for (int x=-1;x<=1;++x) {
        int2 sample=Limit(base+int2(x,y));
        if (!all(isfinite(gCurrent.Load(int3(sample,0)).rgb)) || !isfinite(gReactive.Load(int3(sample,0)).r)) return -1;
    }
    float chosenRaw = 0;
    int2 surface = SurfaceRaw(base, chosenRaw);
    float4 zRow = mul(gTsaa.view[2], gTsaa.inverseViewProjection);
    float4 wRow = gTsaa.inverseViewProjection[3];
    return LinearDepthFromRaw(surface, chosenRaw, zRow, wRow);
}
float4 FSSharpen(float4 p : SV_Position) : SV_Target
{
    int2 q=int2(p.xy);
    float3 c=gCurrent.Load(int3(Limit(q),0)).rgb;
    float3 n=gCurrent.Load(int3(Limit(q+int2(1,0)),0)).rgb;
    float3 s=gCurrent.Load(int3(Limit(q-int2(1,0)),0)).rgb;
    float3 e=gCurrent.Load(int3(Limit(q+int2(0,1)),0)).rgb;
    float3 w=gCurrent.Load(int3(Limit(q-int2(0,1)),0)).rgb;
    float3 magnitude=max(abs(c),max(max(abs(n),abs(s)),max(abs(e),abs(w))));
    float scale=max(1,max(magnitude.x,max(magnitude.y,magnitude.z)));
    c/=scale; n/=scale; s/=scale; e/=scale; w/=scale;
    float3 result=clamp(c+gTsaa.options.w*(c-(n+s+e+w)*.25),min(c,min(min(n,s),min(e,w))),max(c,max(max(n,s),max(e,w))));
    return float4(result*scale,1);
}
