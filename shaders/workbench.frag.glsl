#version 300 es
precision highp float;

in vec3 v_worldPos;
in vec3 v_normal;
in vec2 v_uv;

uniform vec3 u_cameraPos;
uniform int u_isFloor;
uniform vec3 u_clothCenter;

out vec4 fragColor;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float valueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21(i + vec2(0.0, 0.0)), hash21(i + vec2(1.0, 0.0)), u.x),
        mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    for (int i = 0; i < 4; ++i) {
        v += a * valueNoise(p);
        p *= 2.03;
        a *= 0.5;
    }
    return v;
}

void main() {
    vec3 N = normalize(v_normal);
    vec3 V = normalize(u_cameraPos - v_worldPos);
    vec3 L_key = normalize(vec3(0.55, 0.82, 0.48));
    vec3 L_fill = normalize(vec3(-0.65, 0.45, -0.52));

    if (u_isFloor == 1) {
        // Obsidian studio laboratory floor with precision metric grid lines
        vec2 grid = abs(fract(v_worldPos.xz * 2.0 - 0.5) - 0.5) / fwidth(v_worldPos.xz * 2.0);
        float line = min(grid.x, grid.y);
        float gridMask = 1.0 - min(line, 1.0);

        float distFade = exp(-dot(v_worldPos.xz, v_worldPos.xz) * 0.045);
        vec3 floorCol = mix(vec3(0.025, 0.027, 0.03), vec3(0.11, 0.12, 0.14), gridMask * 0.65);

        // Tabletop cast shadow on studio floor
        float benchShadow = smoothstep(0.75, 1.25, max(abs(v_worldPos.x) / 0.95, abs(v_worldPos.z) / 0.70));
        floorCol *= (0.35 + 0.65 * benchShadow);
        floorCol *= distFade;

        fragColor = vec4(pow(clamp(floorCol, 0.0, 1.0), vec3(1.0 / 2.2)), 1.0);
        return;
    }

    // Procedural Smoked/Natural Oak Workbench Planks
    // 7 planks across Z (-0.65m to +0.65m)
    float plankCoord = (v_worldPos.z + 0.65) / 1.30 * 7.0;
    float plankIndex = floor(plankCoord);
    float plankLocalZ = fract(plankCoord);

    // Subtle groove seam between oak planks
    float seam = smoothstep(0.0, 0.025, plankLocalZ) * smoothstep(1.0, 0.975, plankLocalZ);

    // Organic wood grain rings distorted by FBM turbulence
    float seed = plankIndex * 17.31;
    vec2 grainUV = vec2(v_worldPos.x * 2.4 + seed, plankLocalZ * 14.0 + seed * 0.5);
    float warp = fbm(grainUV * vec2(0.8, 2.2)) * 3.6;
    float ring = sin((plankLocalZ * 16.0 + warp) * 3.14159);
    float fineFiber = valueNoise(vec2(v_worldPos.x * 85.0, v_worldPos.z * 12.0));

    // Warm desaturated smoked-oak wood tones balanced for the monochrome testbench
    vec3 earlyWood = vec3(0.26, 0.21, 0.16);
    vec3 lateWood  = vec3(0.15, 0.115, 0.085);
    vec3 woodAlbedo = mix(lateWood, earlyWood, 0.5 + 0.5 * ring);
    woodAlbedo *= (0.88 + 0.18 * fineFiber);
    woodAlbedo *= (0.45 + 0.55 * seam);

    // Soft ambient occlusion shadow cast by the woven rug onto the tabletop
    vec2 dCloth = (v_worldPos.xz - u_clothCenter.xz) / vec2(0.68, 0.50);
    float clothAO = smoothstep(0.78, 1.18, length(dCloth));
    if (v_worldPos.y > 0.02) {
        woodAlbedo *= (0.46 + 0.54 * clothAO);
    }

    // Satin polyurethane clearcoat specular lighting
    float NdotL1 = max(dot(N, L_key), 0.0);
    float NdotL2 = max(dot(N, L_fill), 0.0);
    vec3 H1 = normalize(L_key + V);
    float specPower = mix(36.0, 68.0, 0.5 + 0.5 * ring) * seam;
    float spec = pow(max(dot(N, H1), 0.0), specPower) * 0.28 * seam;

    float fresnel = pow(1.0 - max(dot(N, V), 0.0), 4.0) * 0.14;
    float ambient = 0.22;

    vec3 color = woodAlbedo * (ambient + NdotL1 * 0.92 + NdotL2 * 0.28)
               + vec3(spec + fresnel);

    // ACES tone mapping + gamma
    color = (color * (2.51 * color + 0.03)) / (color * (2.43 * color + 0.59) + 0.14);
    color = pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2));

    fragColor = vec4(color, 1.0);
}
