#pragma once

#include <cstdint>
#include <vector>
#include <cmath>
#include <algorithm>

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

namespace synapse {

struct alignas(16) Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float _pad = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_), _pad(0.0f) {}

    constexpr Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator/(float s) const {
        float inv = 1.0f / s;
        return {x * inv, y * inv, z * inv};
    }

    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
};

inline constexpr float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline constexpr Vec3 cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline float length_sq(const Vec3& v) {
    return dot(v, v);
}

inline float length(const Vec3& v) {
    return std::sqrt(length_sq(v));
}

inline Vec3 normalize(const Vec3& v) {
    float len = length(v);
    if (len < 1e-8f) return {0.0f, 1.0f, 0.0f};
    return v / len;
}

// Parameter IDs shared with JS UI
enum ParamId : int {
    PARAM_WARP_COMPLIANCE = 0,
    PARAM_WEFT_COMPLIANCE = 1,
    PARAM_BEND_COMPLIANCE = 2,
    PARAM_FRICTION        = 3,
    PARAM_GRAB_RADIUS     = 4,
    PARAM_WIND_FORCE      = 5,
    PARAM_GRAVITY         = 6,
    PARAM_DAMPING         = 7
};

// Action IDs shared with JS UI
enum ActionId : int {
    ACTION_DROP_HEIGHT    = 0,
    ACTION_CRUMPLE_CENTER = 1,
    ACTION_SMOOTH_RESET   = 2,
    ACTION_WIND_GUST      = 3,
    ACTION_TOGGLE_PINS    = 4
};

// Telemetry IDs shared with JS HUD
enum TelemetryId : int {
    TELEM_SOLVE_MS        = 0,
    TELEM_CONSTRAINT_ERR  = 1,
    TELEM_KINETIC_ENERGY  = 2,
    TELEM_COLLISION_PAIRS = 3,
    TELEM_ACTIVE_NODES    = 4,
    TELEM_MAX_STRESS      = 5
};

struct StretchConstraint {
    uint32_t i0;
    uint32_t i1;
    float rest_length;
    float compliance;
    float lambda;
    uint8_t axis; // 0 = warp, 1 = weft, 2 = shear
};

struct DihedralBendConstraint {
    uint32_t p1;
    uint32_t p2;
    uint32_t p3;
    uint32_t p4;
    float rest_angle;
    float compliance;
    float lambda;
};

class XPBDClothLab {
public:
    void init(int grid_w, int grid_h);
    void reset(int preset_id);
    void step(float dt, int substeps);

    void set_param(int param_id, float value);
    void trigger_action(int action_id);

    int pointer_down(const Vec3& ray_origin, const Vec3& ray_dir);
    void pointer_move(const Vec3& ray_origin, const Vec3& ray_dir);
    void pointer_up();

    // Zero-copy linear memory accessors
    const float* vertex_ptr() const { return pos_flat_.data(); }
    const float* normal_ptr() const { return norm_flat_.data(); }
    const float* uv_ptr() const { return uv_flat_.data(); }
    const float* stress_ptr() const { return stress_.data(); }
    const uint32_t* index_ptr() const { return indices_.data(); }

    int vertex_count() const { return static_cast<int>(pos_.size()); }
    int index_count() const { return static_cast<int>(indices_.size()); }
    float get_telemetry(int metric_id) const;

private:
    void build_topology();
    void solve_stretch_constraints(float dt);
    void solve_bending_constraints(float dt);
    void build_spatial_hash();
    void solve_self_collisions();
    void solve_workbench_collisions();
    void compute_normals_and_sync_buffers();
    float sdf_beveled_workbench(const Vec3& p, Vec3& out_normal) const;

    int grid_w_ = 52;
    int grid_h_ = 40;
    float cloth_width_ = 1.36f;   // 1.36 m
    float cloth_depth_ = 1.00f;   // 1.00 m
    float cloth_thickness_ = 0.0085f; // 8.5 mm woven rug thickness

    // Beveled oak workbench dimensions (SI meters)
    Vec3 bench_half_extents_{0.90f, 0.04f, 0.65f};
    float bench_bevel_ = 0.022f;
    float floor_y_ = -0.78f;

    // Contiguous particle state
    std::vector<Vec3> pos_;
    std::vector<Vec3> prev_pos_;
    std::vector<Vec3> vel_;
    std::vector<float> inv_mass_;
    std::vector<float> stress_;
    std::vector<float> frame_stress_accum_;

    // Contiguous packed WebGL2 VBO buffers (zero-copy exposed to JS)
    std::vector<float> pos_flat_;
    std::vector<float> norm_flat_;
    std::vector<float> uv_flat_;
    std::vector<uint32_t> indices_;

    // XPBD Constraint lists
    std::vector<StretchConstraint> stretch_constraints_;
    std::vector<DihedralBendConstraint> bend_constraints_;

    // Zero-allocation spatial hash buffers
    static constexpr int HASH_TABLE_SIZE = 16384;
    std::vector<int> cell_counts_;
    std::vector<int> cell_offsets_;
    std::vector<int> cell_cursor_;
    std::vector<uint32_t> sorted_particles_;

    // Material & simulation parameters (SI units)
    float warp_compliance_ = 1.5e-6f;  // m/N
    float weft_compliance_ = 2.0e-6f;  // m/N
    float shear_compliance_ = 1.2e-5f; // m/N
    float bend_compliance_ = 8.0e-4f;  // rad/N
    float friction_coeff_ = 0.62f;     // Oak wood <-> woven wool friction
    float grab_radius_ = 0.24f;        // meters
    float wind_strength_ = 0.0f;       // N
    float gravity_ = -9.80665f;        // m/s^2
    float damping_ = 0.996f;
    float gust_timer_ = 0.0f;
    float sim_time_ = 0.0f;
    bool corners_pinned_ = false;

    // Interactive 3D ray grab state
    int grabbed_vertex_ = -1;
    float grab_depth_ = 0.0f;
    Vec3 grab_target_{0.0f, 0.0f, 0.0f};
    std::vector<float> grab_weights_;

    // Telemetry metrics
    float last_solve_ms_ = 0.0f;
    float avg_constraint_err_ = 0.0f;
    float kinetic_energy_j_ = 0.0f;
    int self_collision_pairs_ = 0;
    float max_stress_ = 0.0f;
};

} // namespace synapse

extern "C" {
    void engine_init(int grid_w, int grid_h);
    void engine_set_lab(int lab_id);
    void engine_step(float dt, int substeps);
    void engine_reset(int preset_id);
    void engine_set_param(int param_id, float value);

    const float* engine_get_vertex_ptr();
    const float* engine_get_normal_ptr();
    const float* engine_get_uv_ptr();
    const float* engine_get_stress_ptr();
    const uint32_t* engine_get_index_ptr();

    int engine_get_vertex_count();
    int engine_get_index_count();
    float engine_get_telemetry(int metric_id);

    int engine_pointer_down(float ox, float oy, float oz, float dx, float dy, float dz);
    void engine_pointer_move(float ox, float oy, float oz, float dx, float dy, float dz);
    void engine_pointer_up();
    void engine_trigger_action(int action_id);
}
