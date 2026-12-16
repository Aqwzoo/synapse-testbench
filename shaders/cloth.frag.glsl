#version 300 es
precision highp float;

in vec3 v_worldPos;
in vec3 v_normal;
in vec2 v_uv;
in float v_stress;

uniform vec3 u_cameraPos;
uniform int u_stressMode;
uniform float u_gridTilesX;
uniform float u_gridTilesZ;

out vec4 fragColor;

// Procedural monochrome scientific stress heatmap
vec3 stressHeatmap(float t) {
    t = clamp(t, 0.0, 1.0);
    vec3 c0 = vec3(0.08, 0.09, 0.11); // Zero strain: obsidian slate
    vec3 c1 = vec3(0.28, 0.34, 0.42); // Low strain: cool steel
    vec3 c2 = vec3(0.76, 0.80, 0.86); // Medium strain: bright silver
    vec3 c3 = vec3(1.00, 1.00, 1.00); // Peak yield strain: pure white
    if (t < 0.33) return mix(c0, c1, t / 0.33);
    if (t < 0.66) return mix(c1, c2, (t - 0.33) / 0.33);
    return mix(c2, c3, (t - 0.66) / 0.34);
}

void main() {
    // Handle double-sided fabric rendering cleanly
    vec3 N = normalize(v_normal);
    if (!gl_FrontFacing) N = -N;

    vec3 V = normalize(u_cameraPos - v_worldPos);

    // Woven square-tile grid + high-frequency warp/weft yarn micro-structure
    vec2 tileCoord = v_uv * vec2(u_gridTilesX, u_gridTilesZ);
    vec2 tileFract = fract(tileCoord);
    vec2 tileId = floor(tileCoord);

    // Checkerboard woven square weave alternating warp-dominant and weft-dominant tiles
    float checker = mod(tileId.x + tileId.y, 2.0);
    float seamX = smoothstep(0.0, 0.06, tileFract.x) * smoothstep(1.0, 0.94, tileFract.x);
    float seamY = smoothstep(0.0, 0.06, tileFract.y) * smoothstep(1.0, 0.94, tileFract.y);
    float tileSeam = seamX * seamY;

    // Fine thread weave (8 threads per woven square)
    vec2 threadUV = fract(tileCoord * 8.0);
    float warpThread = sin(threadUV.x * 3.14159265);
    float weftThread = sin(threadUV.y * 3.14159265);
    float weavePattern = mix(warpThread * 0.82 + weftThread * 0.18,
                             weftThread * 0.82 + warpThread * 0.18,
                             checker);

    // Perturb normal slightly along yarn ridges for micro-specular sheen
    vec3 tangentX = normalize(cross(abs(N.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), N));
    vec3 tangentZ = cross(N, tangentX);
    float dWeaveX = cos(threadUV.x * 3.14159265) * 0.14;
    float dWeaveZ = cos(threadUV.y * 3.14159265) * 0.14;
    vec3 microN = normalize(N + tangentX * dWeaveX + tangentZ * dWeaveZ);

    // Albedo: refined monochrome woven textile (charcoal & architectural silver squares)
    vec3 baseA = vec3(0.16, 0.17, 0.19);
    vec3 baseB = vec3(0.32, 0.34, 0.37);
    vec3 textileAlbedo = mix(baseA, baseB, checker);
    textileAlbedo *= (0.76 + 0.30 * weavePattern) * (0.72 + 0.28 * tileSeam);

    // Border trim around the outer edge of the woven rug
    float edgeMask = step(0.03, v_uv.x) * step(v_uv.x, 0.97) * step(0.03, v_uv.y) * step(v_uv.y, 0.97);
    textileAlbedo = mix(vec3(0.68, 0.70, 0.74), textileAlbedo, edgeMask);

    if (u_stressMode == 1) {
        vec3 heat = stressHeatmap(v_stress);
        // Superimpose faint square grid lines so folds remain legible in heatmap mode
        textileAlbedo = mix(heat * 0.82, heat, tileSeam);
    }

    // Three-point studio PBR lighting (Key, Cool Fill, Rim + Velvet Grazing Sheen)
    vec3 L_key = normalize(vec3(0.55, 0.82, 0.48));
    vec3 L_fill = normalize(vec3(-0.65, 0.45, -0.52));

    float NdotL1 = max(dot(microN, L_key), 0.0);
    float NdotL2 = max(dot(microN, L_fill), 0.0);

    // Half-vector specular for yarn sheen
    vec3 H1 = normalize(L_key + V);
    float spec = pow(max(dot(microN, H1), 0.0), 28.0) * 0.22;

    // Fabric grazing-angle velvet rim scattering (Charlie / Ashikhmin sheen approximation)
    float fresnel = pow(1.0 - max(dot(microN, V), 0.0), 3.2);
    vec3 velvetSheen = vec3(0.85, 0.88, 0.94) * fresnel * 0.34;

    // Subtle fold self-occlusion based on world height & normal orientation
    float ambient = 0.24 + 0.14 * max(microN.y, 0.0);

    vec3 color = textileAlbedo * (ambient + NdotL1 * 0.95 + NdotL2 * 0.32)
               + vec3(spec)
               + velvetSheen;

    // ACES Filmic tone mapping & gamma correction
    color = (color * (2.51 * color + 0.03)) / (color * (2.43 * color + 0.59) + 0.14);
    color = pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2));

    fragColor = vec4(color, 1.0);
}
