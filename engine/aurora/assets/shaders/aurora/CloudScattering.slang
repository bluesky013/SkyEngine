#ifndef AURORA_CLOUD_SCATTERING
#define AURORA_CLOUD_SCATTERING

static const float CLOUD_PI              = 3.14159265359;
static const float CLOUD_GL8_NODE[8]     = {0.0198550718, 0.1016667613, 0.2372337950, 0.4082826788,
                                            0.5917173212, 0.7627662050, 0.8983332387, 0.9801449282};
static const float CLOUD_GL8_WEIGHT[8]   = {0.0506142681, 0.1111905172, 0.1568533229, 0.1813418917,
                                            0.1813418917, 0.1568533229, 0.1111905172, 0.0506142681};
static const float CLOUD_GL16_NODE[16]   = {0.0052995325, 0.0277124885, 0.0671843988, 0.1222977958, 0.1910618778, 0.2709916112,
                                            0.3591982246, 0.4524937451, 0.5475062549, 0.6408017754, 0.7290083888, 0.8089381222,
                                            0.8777022042, 0.9328156012, 0.9722875115, 0.9947004675};
static const float CLOUD_GL16_WEIGHT[16] = {0.0135762297, 0.0311267620, 0.0475792558, 0.0623144856, 0.0747979944, 0.0845782597,
                                            0.0913017075, 0.0947253052, 0.0947253052, 0.0913017075, 0.0845782597, 0.0747979944,
                                            0.0623144856, 0.0475792558, 0.0311267620, 0.0135762297};

float CloudOneMinusExp(float value)
{
    if (value < 0.01)
        return value * (1.0 + value * (-0.5 + value * (1.0 / 6.0 - value / 24.0)));
    return 1.0 - exp(-value);
}

float CloudExponentialMean(float value)
{
    if (value < 0.01)
        return 1.0 + value * (-0.5 + value * (1.0 / 6.0 - value / 24.0));
    return (1.0 - exp(-value)) / value;
}

float CloudExponentialIntegral(float rate, float length)
{
    return length * CloudExponentialMean(rate * length);
}

float CloudExponentialProduct(float a, float b, float length)
{
    return exp(-min(a, b) * length) * CloudExponentialIntegral(abs(a - b), length);
}

float CloudExponentialMoment(float rate, float length)
{
    float value = rate * length;
    if (value < 0.01)
        return length * length * (0.5 + value * (-1.0 / 3.0 + value * (1.0 / 8.0 - value / 30.0)));
    return (CloudOneMinusExp(value) - value * exp(-value)) / (rate * rate);
}

float CloudHGCosine(float unit, float g)
{
    if (abs(g) < 0.001)
        return 2.0 * unit - 1.0;
    float ratio = (1.0 - g * g) / (1.0 - g + 2.0 * g * unit);
    return clamp((1.0 + g * g - ratio * ratio) / (2.0 * g), -1.0, 1.0);
}

float CloudHGCdf(float angle, float g)
{
    if (abs(g) < 0.001)
        return 0.5 * (angle + 1.0);
    return saturate((1.0 - g * g) / (2.0 * g) * (rsqrt(1.0 + g * g - 2.0 * g * angle) - rcp(1.0 + g)));
}

// mu is the downward cosine of the phase center; the result is probability in the downward hemisphere.
float CloudHemisphereProbability(float mu, float g)
{
    bool mirrored = mu < 0.0;
    mu            = saturate(abs(mu));
    if (abs(g) < 0.001)
        return 0.5;
    if (mu > 0.99999) {
        float result = (1.0 + g) / (2.0 * g) - (1.0 - g * g) / (2.0 * g * sqrt(1.0 + g * g));
        return mirrored ? 1.0 - result : result;
    }
    float horizon = sqrt(max(0.0, 1.0 - mu * mu));
    float lower = CloudHGCdf(-horizon, g), upper = CloudHGCdf(horizon, g);
    float result = 1.0 - upper;
    for (uint i = 0; i < 16; ++i) {
        float angle     = CloudHGCosine(lerp(lower, upper, CLOUD_GL16_NODE[i]), g);
        float radius    = sqrt(max(0.0, (1.0 - mu * mu) * (1.0 - angle * angle)));
        float threshold = radius > 0.000001 ? -mu * angle / radius : (angle >= 0.0 ? -1.0 : 1.0);
        result += (upper - lower) * CLOUD_GL16_WEIGHT[i] * acos(clamp(threshold, -1.0, 1.0)) / CLOUD_PI;
    }
    return mirrored ? 1.0 - saturate(result) : saturate(result);
}

// Same hemisphere as CloudHemisphereProbability; tau measures optical depth along its normal.
float CloudHemisphereTransmission(float tau, float mu, float g)
{
    if (tau <= 0.0)
        return CloudHemisphereProbability(mu, g);
    mu            = clamp(mu, -1.0, 1.0);
    float horizon = sqrt(max(0.0, 1.0 - mu * mu));
    float cuts[4] = {0.0, CloudHGCdf(-horizon, g), CloudHGCdf(horizon, g), 1.0};
    float result = 0.0, probability = 0.0;
    for (uint interval = 0; interval < 3; ++interval) {
        float width = cuts[interval + 1] - cuts[interval];
        if (width <= 0.0)
            continue;
        for (uint i = 0; i < 8; ++i) {
            float angle  = CloudHGCosine(cuts[interval] + width * CLOUD_GL8_NODE[i], g);
            float center = mu * angle;
            float radius = horizon * sqrt(max(0.0, 1.0 - angle * angle));
            float arc    = radius > 0.000001 ? acos(clamp(-center / radius, -1.0, 1.0)) : (center >= 0.0 ? CLOUD_PI : 0.0);
            probability += width * CLOUD_GL8_WEIGHT[i] * (arc / CLOUD_PI);
            for (uint j = 0; j < 8; ++j) {
                float direction = center + radius * cos(arc * CLOUD_GL8_NODE[j]);
                result += width * CLOUD_GL8_WEIGHT[i] * (arc / CLOUD_PI) * CLOUD_GL8_WEIGHT[j] * exp(-tau / max(direction, 0.000001));
            }
        }
    }
    return probability > 0.0 ? CloudHemisphereProbability(mu, g) * saturate(result / probability) : 0.0;
}

// A normalized azimuth kernel redistributes higher orders without changing ring/hemisphere energy.
float3 CloudAzimuthalRedistribution(float optical, float3 albedo, float g, float lightCosine, float viewCosine, float phaseCosine)
{
    float3 continuation = albedo * (optical / (1.0 + optical));
    float3 anisotropy = (g * g) * (1.0 - continuation) / (1.0 - continuation * g);
    lightCosine = clamp(lightCosine, -1.0, 1.0);
    viewCosine = clamp(viewCosine, -1.0, 1.0);
    float product = lightCosine * viewCosine;
    float transverse = sqrt(max(0.0, (1.0 - lightCosine * lightCosine) * (1.0 - viewCosine * viewCosine)));
    float3 scale = 1.5 * anisotropy / (1.0 + anisotropy * anisotropy - 2.0 * anisotropy * product);
    float3 radius = scale * transverse;
    float projected = clamp(phaseCosine - product, -transverse, transverse);
    return (1.0 - radius * radius) / (1.0 + radius * radius - 2.0 * scale * projected);
}

float CloudHemisphereRetention(float g)
{
    float result = 0.0;
    for (uint i = 0; i < 8; ++i)
        result += CLOUD_GL8_WEIGHT[i] * CloudHemisphereProbability(CLOUD_GL8_NODE[i], g);
    return result;
}

// xy: beam-driven diffuse up/down flux divided by albedo; zw: diffuse reflectance/transmittance.
float4 CloudTwoStreamLayer(float optical, float albedo, float retention, float beamDownProbability, float muSun)
{
    float a    = 2.0 * (1.0 - albedo * retention);
    float b    = 2.0 * albedo * (1.0 - retention);
    float k    = sqrt(max(0.0, (a - b) * (a + b)));
    float rate = rcp(max(muSun, 0.001));
    if (k * optical < 0.01) {
        float integral    = CloudExponentialIntegral(rate, optical);
        float moment      = CloudExponentialMoment(rate, optical);
        float denominator = 1.0 + a * optical;
        float up =
            ((1.0 - beamDownProbability) * integral + (b * beamDownProbability + a * (1.0 - beamDownProbability)) * (optical * integral - moment)) /
            denominator;
        float down = (beamDownProbability * integral + (a * beamDownProbability + b * (1.0 - beamDownProbability)) * moment) / denominator;
        return float4(up, down, b * optical / denominator, rcp(denominator));
    }
    float denominator = k + a + (k - a) * exp(-2.0 * k * optical);
    float up          = ((b * beamDownProbability + (k + a) * (1.0 - beamDownProbability)) * CloudExponentialIntegral(rate + k, optical) +
                ((k - a) * (1.0 - beamDownProbability) - b * beamDownProbability) * CloudExponentialProduct(2.0 * k, rate + k, optical)) /
               denominator;
    float down =
        (((k + a) * beamDownProbability + b * (1.0 - beamDownProbability)) * CloudExponentialProduct(k, rate, optical) +
         ((k - a) * beamDownProbability - b * (1.0 - beamDownProbability)) * exp(-k * optical) * CloudExponentialIntegral(rate + k, optical)) /
        denominator;
    float reflected   = b * CloudOneMinusExp(2.0 * k * optical) / denominator;
    float transmitted = 2.0 * k * exp(-k * optical) / denominator;
    return float4(max(up, 0.0), max(down, 0.0), reflected, transmitted);
}

float2 CloudTwoStreamIncidentOverAlbedo(float tauTop, float tauBottom, float albedo, float retention, float beamDownProbability, float muSun)
{
    float4 top         = CloudTwoStreamLayer(tauTop, albedo, retention, beamDownProbability, muSun);
    float4 bottom      = CloudTwoStreamLayer(tauBottom, albedo, retention, beamDownProbability, muSun);
    float  lowerUp     = bottom.x * exp(-tauTop / max(muSun, 0.001));
    float  denominator = max(1.0 - top.z * bottom.z, 0.0000001);
    return float2(top.y + top.z * lowerUp, lowerUp + bottom.z * top.y) / (CLOUD_PI * denominator);
}

// xy: incident radiance from the upper/lower hemisphere per unit beam illuminance, before K normalization.
float2 CloudTwoStreamIncident(float tauTop, float tauBottom, float albedo, float retention, float beamDownProbability, float muSun)
{
    return albedo * CloudTwoStreamIncidentOverAlbedo(tauTop, tauBottom, albedo, retention, beamDownProbability, muSun);
}

float CloudSecondCollision(float optical, float muSun, float outgoingDownCosine)
{
    float x      = optical / max(muSun, 0.001);
    float y      = optical / max(abs(outgoingDownCosine), 0.000001);
    bool  upward = outgoingDownCosine < 0.0;
    if (x + y < 0.01) {
        float mean = upward ? y * (0.5 - (2.0 * x + y) / 6.0 + (3.0 * x * x + 3.0 * x * y + y * y) / 24.0)
                            : y * (0.5 - (x + y) / 6.0 + (x * x + x * y + y * y) / 24.0);
        return optical * mean;
    }
    if (y < 0.0001) {
        float moment = CloudExponentialMoment(1.0, x) / max(x * x, 0.000000000001);
        return optical * y * (upward ? moment : CloudExponentialMean(x) - moment);
    }
    float escape = upward ? CloudExponentialMean(x + y) : CloudExponentialProduct(x, y, 1.0);
    return optical * max(CloudExponentialMean(x) - escape, 0.0);
}

float CloudSecondCollisionBudget(float optical, float g, float muSun)
{
    float horizon = sqrt(max(0.0, 1.0 - muSun * muSun));
    float cuts[4] = {0.0, CloudHGCdf(-horizon, g), CloudHGCdf(horizon, g), 1.0};
    float result  = 0.0;
    for (uint interval = 0; interval < 3; ++interval) {
        float width = cuts[interval + 1] - cuts[interval];
        if (width <= 0.0)
            continue;
        for (uint i = 0; i < 16; ++i) {
            float angle  = CloudHGCosine(cuts[interval] + width * CLOUD_GL16_NODE[i], g);
            float center = muSun * angle;
            float radius = horizon * sqrt(max(0.0, 1.0 - angle * angle));
            float split  = radius > 0.000001 ? acos(clamp(-center / radius, -1.0, 1.0)) : (center >= 0.0 ? CLOUD_PI : 0.0);
            for (uint side = 0; side < 2; ++side) {
                float begin = side == 0 ? 0.0 : split;
                float arc   = side == 0 ? split : CLOUD_PI - split;
                for (uint j = 0; j < 16; ++j) {
                    float direction = center + radius * cos(begin + arc * CLOUD_GL16_NODE[j]);
                    float collision = optical > 0.0 ? CloudSecondCollision(optical, muSun, direction) : 0.5 / max(abs(direction), 0.000001);
                    result += width * CLOUD_GL16_WEIGHT[i] * (arc / CLOUD_PI) * CLOUD_GL16_WEIGHT[j] * collision;
                }
            }
        }
    }
    return result;
}

float CloudNormalizationFromBudget(float optical, float albedo, float g, float muSun, float retention, float budget)
{
    if (albedo <= 0.0)
        return 0.0;
    if (optical <= 0.0)
        return budget;
    float probability = CloudHemisphereProbability(muSun, g);
    float births = 0.0, escaped = 0.0;
    float phase[8];
    for (uint j = 0; j < 8; ++j)
        phase[j] = CloudHemisphereProbability(CLOUD_GL8_NODE[j], g);
    uint depthCount = optical > 16.0 ? 16 : 8;
    for (uint i = 0; i < depthCount; ++i) {
        float node       = depthCount == 16 ? CLOUD_GL16_NODE[i] : CLOUD_GL8_NODE[i];
        float nodeWeight = depthCount == 16 ? CLOUD_GL16_WEIGHT[i] : CLOUD_GL8_WEIGHT[i];
        float weight     = optical * node * nodeWeight;
        float nearDepth  = 0.5 * optical * node * node;
        for (uint side = 0; side < 2; ++side) {
            float  depth = side == 0 ? nearDepth : optical - nearDepth;
            float2 field = CloudTwoStreamIncidentOverAlbedo(depth, optical - depth, albedo, retention, probability, muSun);
            births += weight * (2.0 * CLOUD_PI) * (field.x + field.y);
            for (uint j = 0; j < 8; ++j) {
                float mu   = CLOUD_GL8_NODE[j];
                float up   = exp(-depth / mu) * (field.x * (1.0 - phase[j]) + field.y * phase[j]);
                float down = exp(-(optical - depth) / mu) * (field.x * phase[j] + field.y * (1.0 - phase[j]));
                escaped += weight * (2.0 * CLOUD_PI) * CLOUD_GL8_WEIGHT[j] * (up + down);
            }
        }
    }
    float accounted = (1.0 - albedo) * births + albedo * escaped;
    return accounted > 0.0 ? budget / accounted : 0.0;
}

// Positive residual normalization, not an octave weight. Valid producer domain: T in [0,160], mu in [.001,1].
float3 CloudScatteringNormalization(float optical, float3 albedo, float g, float muSun, float retention)
{
    // FP32 LUT coordinates can open a vanishing grazing interval at the pole in the thin-limit quadrature.
    muSun        = muSun > 0.99999 ? 1.0 : muSun;
    float budget = CloudSecondCollisionBudget(optical, g, muSun);
    if (albedo.x == albedo.y && albedo.x == albedo.z) {
        float value = CloudNormalizationFromBudget(optical, albedo.x, g, muSun, retention, budget);
        return float3(value, value, value);
    }
    return float3(CloudNormalizationFromBudget(optical, albedo.x, g, muSun, retention, budget),
                  CloudNormalizationFromBudget(optical, albedo.y, g, muSun, retention, budget),
                  CloudNormalizationFromBudget(optical, albedo.z, g, muSun, retention, budget));
}

#endif
