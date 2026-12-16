// js/renderer.js
// High-FPS WebGL2 Renderer with Zero-Copy Wasm VBO Streaming & 3D Orbit/Raycast Controls

export class SynapseRenderer {
    constructor(canvas) {
        this.canvas = canvas;
        this.gl = canvas.getContext('webgl2', {
            antialias: true,
            powerPreference: 'high-performance',
            alpha: false
        });

        if (!this.gl) {
            throw new Error('WebGL2 is not supported in this browser.');
        }

        // Orbit / Pan / Zoom spherical camera state
        this.camTarget = [0.0, 0.05, 0.0];
        this.camYaw = 0.52;      // radians
        this.camPitch = 0.62;    // radians
        this.camDistance = 2.05; // meters
        this.camPos = [0, 0, 0];

        this.viewMatrix = new Float32Array(16);
        this.projMatrix = new Float32Array(16);
        this.viewProjMatrix = new Float32Array(16);
        this.invViewProjMatrix = new Float32Array(16);

        // Render options
        this.stressMode = 0;
        this.wireframeMode = false;
        this.gridTilesX = 16.0;
        this.gridTilesZ = 12.0;

        // GPU handles
        this.clothProgram = null;
        this.benchProgram = null;
        this.clothVao = null;
        this.clothPosVbo = null;
        this.clothNormVbo = null;
        this.clothUvVbo = null;
        this.clothStressVbo = null;
        this.clothIbo = null;
        this.clothIndexCount = 0;
        this.clothVertexCount = 0;

        this.benchVao = null;
        this.benchIndexCount = 0;
        this.floorVao = null;
        this.floorIndexCount = 0;

        this._updateCameraVectors();
    }

    async init() {
        const gl = this.gl;
        gl.enable(gl.DEPTH_TEST);
        gl.depthFunc(gl.LEQUAL);

        const [clothVS, clothFS, benchVS, benchFS] = await Promise.all([
            fetch('./shaders/cloth.vert.glsl').then(r => r.text()),
            fetch('./shaders/cloth.frag.glsl').then(r => r.text()),
            fetch('./shaders/workbench.vert.glsl').then(r => r.text()),
            fetch('./shaders/workbench.frag.glsl').then(r => r.text())
        ]);

        this.clothProgram = this._createProgram(clothVS, clothFS);
        this.benchProgram = this._createProgram(benchVS, benchFS);

        this._buildWorkbenchGeometry();
        this._buildFloorGeometry();
        this._initClothBuffers();
        this.resize();
    }

    _compileShader(type, source) {
        const gl = this.gl;
        const shader = gl.createShader(type);
        gl.shaderSource(shader, source);
        gl.compileShader(shader);
        if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
            const log = gl.getShaderInfoLog(shader);
            gl.deleteShader(shader);
            throw new Error(`Shader compilation failed: ${log}`);
        }
        return shader;
    }

    _createProgram(vsSrc, fsSrc) {
        const gl = this.gl;
        const vs = this._compileShader(gl.VERTEX_SHADER, vsSrc);
        const fs = this._compileShader(gl.FRAGMENT_SHADER, fsSrc);
        const prog = gl.createProgram();
        gl.attachShader(prog, vs);
        gl.attachShader(prog, fs);
        gl.linkProgram(prog);
        if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
            const log = gl.getProgramInfoLog(prog);
            throw new Error(`Program link failed: ${log}`);
        }
        gl.deleteShader(vs);
        gl.deleteShader(fs);
        return prog;
    }

    _initClothBuffers() {
        const gl = this.gl;
        this.clothVao = gl.createVertexArray();
        gl.bindVertexArray(this.clothVao);

        this.clothPosVbo = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothPosVbo);
        gl.enableVertexAttribArray(0);
        gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);

        this.clothNormVbo = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothNormVbo);
        gl.enableVertexAttribArray(1);
        gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 0, 0);

        this.clothUvVbo = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothUvVbo);
        gl.enableVertexAttribArray(2);
        gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 0, 0);

        this.clothStressVbo = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothStressVbo);
        gl.enableVertexAttribArray(3);
        gl.vertexAttribPointer(3, 1, gl.FLOAT, false, 0, 0);

        this.clothIbo = gl.createBuffer();
        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, this.clothIbo);

        gl.bindVertexArray(null);
    }

    uploadStaticClothTopology(wasmModule) {
        const gl = this.gl;
        const vCount = wasmModule._engine_get_vertex_count();
        const iCount = wasmModule._engine_get_index_count();
        this.clothVertexCount = vCount;
        this.clothIndexCount = iCount;

        const uvPtr = wasmModule._engine_get_uv_ptr() >> 2;
        const idxPtr = wasmModule._engine_get_index_ptr() >> 2;

        const uvView = wasmModule.HEAPF32.subarray(uvPtr, uvPtr + vCount * 2);
        const idxView = wasmModule.HEAPU32.subarray(idxPtr, idxPtr + iCount);

        gl.bindVertexArray(this.clothVao);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothPosVbo);
        gl.bufferData(gl.ARRAY_BUFFER, vCount * 3 * 4, gl.DYNAMIC_DRAW);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothNormVbo);
        gl.bufferData(gl.ARRAY_BUFFER, vCount * 3 * 4, gl.DYNAMIC_DRAW);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothStressVbo);
        gl.bufferData(gl.ARRAY_BUFFER, vCount * 4, gl.DYNAMIC_DRAW);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothUvVbo);
        gl.bufferData(gl.ARRAY_BUFFER, uvView, gl.STATIC_DRAW);

        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, this.clothIbo);
        gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, idxView, gl.STATIC_DRAW);

        gl.bindVertexArray(null);
    }

    syncZeroCopyClothBuffers(wasmModule) {
        const gl = this.gl;
        const vCount = this.clothVertexCount;
        if (vCount === 0) return;

        const posPtr = wasmModule._engine_get_vertex_ptr() >> 2;
        const normPtr = wasmModule._engine_get_normal_ptr() >> 2;
        const stressPtr = wasmModule._engine_get_stress_ptr() >> 2;

        // Direct TypedArray views into WebAssembly linear memory (zero allocation, zero copy)
        const posView = wasmModule.HEAPF32.subarray(posPtr, posPtr + vCount * 3);
        const normView = wasmModule.HEAPF32.subarray(normPtr, normPtr + vCount * 3);
        const stressView = wasmModule.HEAPF32.subarray(stressPtr, stressPtr + vCount);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothPosVbo);
        gl.bufferSubData(gl.ARRAY_BUFFER, 0, posView);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothNormVbo);
        gl.bufferSubData(gl.ARRAY_BUFFER, 0, normView);

        gl.bindBuffer(gl.ARRAY_BUFFER, this.clothStressVbo);
        gl.bufferSubData(gl.ARRAY_BUFFER, 0, stressView);
    }

    _buildWorkbenchGeometry() {
        // Generate beveled oak tabletop mesh (1.80m x 0.08m x 1.30m, bevel = 0.022m)
        const gl = this.gl;
        const hx = 0.90, hy = 0.04, hz = 0.65, r = 0.022;
        const segU = 36, segV = 24;

        const positions = [];
        const normals = [];
        const uvs = [];
        const indices = [];

        for (let iv = 0; iv <= segV; iv++) {
            const v = iv / segV;
            const theta = v * Math.PI;
            const sinT = Math.sin(theta);
            const cosT = Math.cos(theta);

            for (let iu = 0; iu <= segU; iu++) {
                const u = iu / segU;
                const phi = u * Math.PI * 2.0;
                const cosP = Math.cos(phi);
                const sinP = Math.sin(phi);

                // Superellipsoid-like beveled box parameterization
                const nx = sinT * cosP;
                const ny = cosT;
                const nz = sinT * sinP;

                const sx = Math.sign(nx) * (hx - r) + nx * r;
                const sy = Math.sign(ny) * (hy - r) + ny * r;
                const sz = Math.sign(nz) * (hz - r) + nz * r;

                positions.push(sx, sy, sz);
                normals.push(nx, ny, nz);
                uvs.push(u, v);
            }
        }

        const stride = segU + 1;
        for (let iv = 0; iv < segV; iv++) {
            for (let iu = 0; iu < segU; iu++) {
                const a = iv * stride + iu;
                const b = a + 1;
                const c = (iv + 1) * stride + iu;
                const d = c + 1;
                indices.push(a, c, b, b, c, d);
            }
        }

        this.benchIndexCount = indices.length;
        this.benchVao = this._createStaticMeshVao(
            new Float32Array(positions),
            new Float32Array(normals),
            new Float32Array(uvs),
            new Uint32Array(indices)
        );
    }

    _buildFloorGeometry() {
        const gl = this.gl;
        const y = -0.785;
        const s = 12.0;
        const positions = new Float32Array([
            -s, y, -s,
             s, y, -s,
             s, y,  s,
            -s, y,  s
        ]);
        const normals = new Float32Array([
            0, 1, 0,
            0, 1, 0,
            0, 1, 0,
            0, 1, 0
        ]);
        const uvs = new Float32Array([
            0, 0,
            1, 0,
            1, 1,
            0, 1
        ]);
        const indices = new Uint32Array([0, 2, 1, 0, 3, 2]);
        this.floorIndexCount = indices.length;
        this.floorVao = this._createStaticMeshVao(positions, normals, uvs, indices);
    }

    _createStaticMeshVao(positions, normals, uvs, indices) {
        const gl = this.gl;
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);

        const pBuf = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, pBuf);
        gl.bufferData(gl.ARRAY_BUFFER, positions, gl.STATIC_DRAW);
        gl.enableVertexAttribArray(0);
        gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);

        const nBuf = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, nBuf);
        gl.bufferData(gl.ARRAY_BUFFER, normals, gl.STATIC_DRAW);
        gl.enableVertexAttribArray(1);
        gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 0, 0);

        const uBuf = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, uBuf);
        gl.bufferData(gl.ARRAY_BUFFER, uvs, gl.STATIC_DRAW);
        gl.enableVertexAttribArray(2);
        gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 0, 0);

        const iBuf = gl.createBuffer();
        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, iBuf);
        gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, indices, gl.STATIC_DRAW);

        gl.bindVertexArray(null);
        return vao;
    }

    resize() {
        const dpr = Math.min(window.devicePixelRatio || 1, 2);
        const w = Math.floor(this.canvas.clientWidth * dpr);
        const h = Math.floor(this.canvas.clientHeight * dpr);
        if (this.canvas.width !== w || this.canvas.height !== h) {
            this.canvas.width = w;
            this.canvas.height = h;
        }
        this.gl.viewport(0, 0, this.canvas.width, this.canvas.height);
        this._updateCameraVectors();
    }

    orbit(deltaYaw, deltaPitch) {
        this.camYaw -= deltaYaw;
        this.camPitch = Math.max(0.08, Math.min(1.48, this.camPitch + deltaPitch));
        this._updateCameraVectors();
    }

    pan(dx, dy) {
        const right = [Math.cos(this.camYaw), 0, -Math.sin(this.camYaw)];
        const up = [0, 1, 0];
        const speed = this.camDistance * 0.0012;
        this.camTarget[0] -= (right[0] * dx - up[0] * dy) * speed;
        this.camTarget[1] += dy * speed;
        this.camTarget[2] -= (right[2] * dx) * speed;
        this._updateCameraVectors();
    }

    zoom(delta) {
        this.camDistance = Math.max(0.75, Math.min(5.5, this.camDistance * (1.0 + delta * 0.001)));
        this._updateCameraVectors();
    }

    resetCamera() {
        this.camTarget = [0.0, 0.05, 0.0];
        this.camYaw = 0.52;
        this.camPitch = 0.62;
        this.camDistance = 2.05;
        this._updateCameraVectors();
    }

    _updateCameraVectors() {
        const cosP = Math.cos(this.camPitch);
        const sinP = Math.sin(this.camPitch);
        const sinY = Math.sin(this.camYaw);
        const cosY = Math.cos(this.camYaw);

        this.camPos[0] = this.camTarget[0] + this.camDistance * cosP * sinY;
        this.camPos[1] = this.camTarget[1] + this.camDistance * sinP;
        this.camPos[2] = this.camTarget[2] + this.camDistance * cosP * cosY;

        this._lookAt(this.viewMatrix, this.camPos, this.camTarget, [0, 1, 0]);
        const aspect = Math.max(0.1, this.canvas.width / Math.max(1, this.canvas.height));
        this._perspective(this.projMatrix, (42.0 * Math.PI) / 180.0, aspect, 0.05, 50.0);
        this._multiplyMat4(this.viewProjMatrix, this.projMatrix, this.viewMatrix);
        this._invertMat4(this.invViewProjMatrix, this.viewProjMatrix);
    }

    screenToWorldRay(clientX, clientY) {
        const rect = this.canvas.getBoundingClientRect();
        const ndcX = ((clientX - rect.left) / rect.width) * 2.0 - 1.0;
        const ndcY = 1.0 - ((clientY - rect.top) / rect.height) * 2.0;

        const nearPt = this._unproject(ndcX, ndcY, -1.0);
        const farPt = this._unproject(ndcX, ndcY, 1.0);

        let dx = farPt[0] - nearPt[0];
        let dy = farPt[1] - nearPt[1];
        let dz = farPt[2] - nearPt[2];
        const len = Math.hypot(dx, dy, dz) || 1.0;
        dx /= len; dy /= len; dz /= len;

        return {
            origin: nearPt,
            dir: [dx, dy, dz]
        };
    }

    _unproject(nx, ny, nz) {
        const m = this.invViewProjMatrix;
        const x = m[0] * nx + m[4] * ny + m[8] * nz + m[12];
        const y = m[1] * nx + m[5] * ny + m[9] * nz + m[13];
        const z = m[2] * nx + m[6] * ny + m[10] * nz + m[14];
        const w = m[3] * nx + m[7] * ny + m[11] * nz + m[15];
        const invW = 1.0 / (w || 1.0);
        return [x * invW, y * invW, z * invW];
    }

    render() {
        const gl = this.gl;
        gl.clearColor(0.02, 0.022, 0.026, 1.0);
        gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);

        // 1. Render Beveled Oak Workbench & Studio Floor
        gl.useProgram(this.benchProgram);
        gl.uniformMatrix4fv(gl.getUniformLocation(this.benchProgram, 'u_viewProj'), false, this.viewProjMatrix);
        gl.uniform3fv(gl.getUniformLocation(this.benchProgram, 'u_cameraPos'), this.camPos);
        gl.uniform3fv(gl.getUniformLocation(this.benchProgram, 'u_clothCenter'), [0.0, 0.05, 0.0]);

        // Floor
        gl.uniform1i(gl.getUniformLocation(this.benchProgram, 'u_isFloor'), 1);
        gl.bindVertexArray(this.floorVao);
        gl.drawElements(gl.TRIANGLES, this.floorIndexCount, gl.UNSIGNED_INT, 0);

        // Oak Workbench
        gl.uniform1i(gl.getUniformLocation(this.benchProgram, 'u_isFloor'), 0);
        gl.bindVertexArray(this.benchVao);
        gl.drawElements(gl.TRIANGLES, this.benchIndexCount, gl.UNSIGNED_INT, 0);

        // 2. Render XPBD Woven Square Rug
        if (this.clothIndexCount > 0) {
            gl.useProgram(this.clothProgram);
            gl.uniformMatrix4fv(gl.getUniformLocation(this.clothProgram, 'u_viewProj'), false, this.viewProjMatrix);
            gl.uniform3fv(gl.getUniformLocation(this.clothProgram, 'u_cameraPos'), this.camPos);
            gl.uniform1i(gl.getUniformLocation(this.clothProgram, 'u_stressMode'), this.stressMode);
            gl.uniform1f(gl.getUniformLocation(this.clothProgram, 'u_gridTilesX'), this.gridTilesX);
            gl.uniform1f(gl.getUniformLocation(this.clothProgram, 'u_gridTilesZ'), this.gridTilesZ);

            gl.bindVertexArray(this.clothVao);
            const primitive = this.wireframeMode ? gl.LINES : gl.TRIANGLES;
            gl.drawElements(primitive, this.clothIndexCount, gl.UNSIGNED_INT, 0);
        }

        gl.bindVertexArray(null);
    }

    _perspective(out, fovy, aspect, near, far) {
        const f = 1.0 / Math.tan(fovy / 2.0);
        const nf = 1.0 / (near - far);
        out.fill(0);
        out[0] = f / aspect;
        out[5] = f;
        out[10] = (far + near) * nf;
        out[11] = -1.0;
        out[14] = 2.0 * far * near * nf;
    }

    _lookAt(out, eye, center, up) {
        let zx = eye[0] - center[0], zy = eye[1] - center[1], zz = eye[2] - center[2];
        let len = Math.hypot(zx, zy, zz) || 1.0;
        zx /= len; zy /= len; zz /= len;

        let xx = up[1] * zz - up[2] * zy;
        let xy = up[2] * zx - up[0] * zz;
        let xz = up[0] * zy - up[1] * zx;
        len = Math.hypot(xx, xy, xz) || 1.0;
        xx /= len; xy /= len; xz /= len;

        const yx = zy * xz - zz * xy;
        const yy = zz * xx - zx * xz;
        const yz = zx * xy - zy * xx;

        out[0] = xx; out[1] = yx; out[2] = zx; out[3] = 0;
        out[4] = xy; out[5] = yy; out[6] = zy; out[7] = 0;
        out[8] = xz; out[9] = yz; out[10] = zz; out[11] = 0;
        out[12] = -(xx * eye[0] + xy * eye[1] + xz * eye[2]);
        out[13] = -(yx * eye[0] + yy * eye[1] + yz * eye[2]);
        out[14] = -(zx * eye[0] + zy * eye[1] + zz * eye[2]);
        out[15] = 1;
    }

    _multiplyMat4(out, a, b) {
        for (let c = 0; c < 4; c++) {
            const b0 = b[c * 4 + 0], b1 = b[c * 4 + 1], b2 = b[c * 4 + 2], b3 = b[c * 4 + 3];
            out[c * 4 + 0] = a[0] * b0 + a[4] * b1 + a[8]  * b2 + a[12] * b3;
            out[c * 4 + 1] = a[1] * b0 + a[5] * b1 + a[9]  * b2 + a[13] * b3;
            out[c * 4 + 2] = a[2] * b0 + a[6] * b1 + a[10] * b2 + a[14] * b3;
            out[c * 4 + 3] = a[3] * b0 + a[7] * b1 + a[11] * b2 + a[15] * b3;
        }
    }

    _invertMat4(out, m) {
        const a00 = m[0], a01 = m[1], a02 = m[2], a03 = m[3];
        const a10 = m[4], a11 = m[5], a12 = m[6], a13 = m[7];
        const a20 = m[8], a21 = m[9], a22 = m[10], a23 = m[11];
        const a30 = m[12], a31 = m[13], a32 = m[14], a33 = m[15];

        const b00 = a00 * a11 - a01 * a10;
        const b01 = a00 * a12 - a02 * a10;
        const b02 = a00 * a13 - a03 * a10;
        const b03 = a01 * a12 - a02 * a11;
        const b04 = a01 * a13 - a03 * a11;
        const b05 = a02 * a13 - a03 * a12;
        const b06 = a20 * a31 - a21 * a30;
        const b07 = a20 * a32 - a22 * a30;
        const b08 = a20 * a33 - a23 * a30;
        const b09 = a21 * a32 - a22 * a31;
        const b10 = a21 * a33 - a23 * a31;
        const b11 = a22 * a33 - a23 * a32;

        let det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
        if (!det) return;
        det = 1.0 / det;

        out[0]  = (a11 * b11 - a12 * b10 + a13 * b09) * det;
        out[1]  = (a02 * b10 - a01 * b11 - a03 * b09) * det;
        out[2]  = (a31 * b05 - a32 * b04 + a33 * b03) * det;
        out[3]  = (a22 * b04 - a21 * b05 - a23 * b03) * det;
        out[4]  = (a12 * b08 - a10 * b11 - a13 * b07) * det;
        out[5]  = (a00 * b11 - a02 * b08 + a03 * b07) * det;
        out[6]  = (a32 * b02 - a30 * b05 - a33 * b01) * det;
        out[7]  = (a20 * b05 - a22 * b02 + a23 * b01) * det;
        out[8]  = (a10 * b10 - a11 * b08 + a13 * b06) * det;
        out[9]  = (a01 * b08 - a00 * b10 - a03 * b06) * det;
        out[10] = (a30 * b04 - a31 * b02 + a33 * b00) * det;
        out[11] = (a21 * b02 - a20 * b04 - a23 * b00) * det;
        out[12] = (a11 * b07 - a10 * b09 - a12 * b06) * det;
        out[13] = (a00 * b09 - a01 * b07 + a02 * b06) * det;
        out[14] = (a31 * b01 - a30 * b03 - a32 * b00) * det;
        out[15] = (a20 * b03 - a21 * b01 + a22 * b00) * det;
    }
}
