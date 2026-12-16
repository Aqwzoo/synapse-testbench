# SYNAPSE // A.I. Capabilities Testbench (v5.0.0-WASM)

Real-time physics benchmarking suite powered by a **zero-copy C++20 + WebAssembly SIMD128** solver core and a custom **WebGL2 (GLSL ES 3.00)** rendering pipeline.

## Included Research-Grade Physics Labs
1. **Lab 01 — XPBD Woven Cloth:** Extended Position-Based Dynamics with warp/weft/shear compliance, dihedral bending, spatial-hash self-collision, and SDF beveled oak workbench contact with Coulomb friction.
2. **Lab 02 — Viscous Fluid Chamber:** Spatial-hashed Position-Based Fluids (PBF) with Poly6/Spiky kernels, surface-tension cohesion (`s_corr`), vorticity confinement, adjustable XSPH viscosity (water to honey), and a multi-pass screen-space bilateral curvature-flow fluid shader.
3. **Lab 03 — Structural Fracture:** 3D faceted Voronoi-style rigid-body masonry tower & arch with a Sequential Impulse (SI) contact solver, two-tangent Coulomb friction, and a yield-stress fracture bond network.
4. **Lab 04 — Soft-Body Lattice:** 3D tetrahedral mesh using XPBD Stable Neo-Hookean FEM (deviatoric + hydrostatic volume preservation) supporting extreme compression and 180° torsion.
5. **Lab 05 — N-Body Gravity:** 4th-order Yoshida symplectic integrator paired with a flat-pool C++ Barnes-Hut Octree (`theta = 0.50`) simulating 16,384–20,000 bodies with live energy-conservation telemetry, trails, and octree visualization.
6. **Lab 06 — Featherstone IK Robotics:** 14-link articulated humanoid rig solved with Featherstone's Articulated Body Algorithm (ABA), PD torque motors, joint limits, active floor contact wrenches, and multi-chain Damped Least-Squares (DLS) IK.

## Local Build & Run
```bash
# 1. Activate Emscripten SDK
source ./emsdk_env.sh

# 2. Compile C++20 -> WebAssembly (SIMD128) and start local server
make serve

# 3. Open http://localhost:8080
