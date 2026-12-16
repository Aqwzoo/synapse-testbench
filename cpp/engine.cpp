#include "engine.hpp"
#include <emscripten.h>
#include <cstring>

namespace synapse {

namespace {
    inline uint32_t spatial_hash(int cx, int cy, int cz, int table_size) {
        const uint32_t h = (static_cast<uint32_t>(cx) * 92837111u) ^
                           (static_cast<uint32_t>(cy) * 689287499u) ^
                           (static_cast<uint32_t>(cz) * 283923481u);
        return h & static_cast<uint32_t>(table_size - 1);
    }

    inline float clampf(float v, float lo, float hi) {
        return v < lo ? lo : (v > hi ? hi : v);
    }
}

void XPBDClothLab::init(int grid_w, int grid_h) {
    grid_w_ = std::clamp(grid_w, 16, 128);
    grid_h_ = std::clamp(grid_h, 16, 128);

    const size_t n = static_cast<size_t>(grid_w_ * grid_h_);
    pos_.resize(n);
    prev_pos_.resize(n);
    vel_.resize(n);
    inv_mass_.resize(n);
    stress_.assign(n, 0.0f);
    frame_stress_accum_.assign(n, 0.0f);
    grab_weights_.assign(n, 0.0f);

    pos_flat_.resize(n * 3);
    norm_flat_.resize(n * 3);
    uv_flat_.resize(n * 2);

    cell_counts_.resize(HASH_TABLE_SIZE);
    cell_offsets_.resize(HASH_TABLE_SIZE + 1);
    cell_cursor_.resize(HASH_TABLE_SIZE);
    sorted_particles_.resize(n);

    build_topology();
    reset(0);
}

void XPBDClothLab::build_topology() {
    indices_.clear();
    stretch_constraints_.clear();
    bend_constraints_.clear();

    const int W = grid_w_;
    const int H = grid_h_;
    const float dx = cloth_width_ / static_cast<float>(W - 1);
    const float dz = cloth_depth_ / static_cast<float>(H - 1);
    const float diag = std::sqrt(dx * dx + dz * dz);

    // Populate static UVs
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) {
            const size_t idx = static_cast<size_t>(j * W + i);
            uv_flat_[idx * 2 + 0] = static_cast<float>(i) / static_cast<float>(W - 1);
            uv_flat_[idx * 2 + 1] = static_cast<float>(j) / static_cast<float>(H - 1);
        }
    }

    // Build triangle indices with alternating diagonal orientation for isotropic drape
    indices_.reserve(static_cast<size_t>((W - 1) * (H - 1) * 6));
    for (int j = 0; j < H - 1; ++j) {
        for (int i = 0; i < W - 1; ++i) {
            uint32_t v00 = static_cast<uint32_t>(j * W + i);
            uint32_t v10 = static_cast<uint32_t>(j * W + (i + 1));
            uint32_t v01 = static_cast<uint32_t>((j + 1) * W + i);
            uint32_t v11 = static_cast<uint32_t>((j + 1) * W + (i + 1));

            // Triangle 1: (v00, v01, v10)
            indices_.push_back(v00);
            indices_.push_back(v01);
            indices_.push_back(v10);

            // Triangle 2: (v10, v01, v11)
            indices_.push_back(v10);
            indices_.push_back(v01);
            indices_.push_back(v11);
        }
    }

    // Build Warp (horizontal) & Weft (vertical) structural stretch constraints
    for (int j = 0; j < H; ++j) {
        for (int i = 0; i < W; ++i) {
            uint32_t idx = static_cast<uint32_t>(j * W + i);
            if (i + 1 < W) {
                stretch_constraints_.push_back({
                    idx, static_cast<uint32_t>(j * W + (i + 1)),
                    dx, warp_compliance_, 0.0f, 0
                });
            }
            if (j + 1 < H) {
                stretch_constraints_.push_back({
                    idx, static_cast<uint32_t>((j + 1) * W + i),
                    dz, weft_compliance_, 0.0f, 1
                });
            }
            if (i + 1 < W && j + 1 < H) {
                // Shear diagonals
                stretch_constraints_.push_back({
                    idx, static_cast<uint32_t>((j + 1) * W + (i + 1)),
                    diag, shear_compliance_, 0.0f, 2
                });
                stretch_constraints_.push_back({
                    static_cast<uint32_t>(j * W + (i + 1)),
                    static_cast<uint32_t>((j + 1) * W + i),
                    diag, shear_compliance_, 0.0f, 2
                });
            }
        }
    }

    // Build Dihedral Bending Constraints across all interior triangle edges
    for (int j = 0; j < H - 1; ++j) {
        for (int i = 0; i < W - 1; ++i) {
            uint32_t v00 = static_cast<uint32_t>(j * W + i);
            uint32_t v10 = static_cast<uint32_t>(j * W + (i + 1));
            uint32_t v01 = static_cast<uint32_t>((j + 1) * W + i);
            uint32_t v11 = static_cast<uint32_t>((j + 1) * W + (i + 1));

            // 1. Interior diagonal edge (p1=v10, p2=v01) shared by (v00,v10,v01) & (v10,v11,v01)
            bend_constraints_.push_back({v10, v01, v00, v11, 0.0f, bend_compliance_, 0.0f});

            // 2. Interior vertical edge (p1=v10, p2=v11) shared with right quad (i+1)
            if (i + 2 < W) {
                uint32_t v20 = static_cast<uint32_t>(j * W + (i + 2));
                bend_constraints_.push_back({v10, v11, v20, v01, 0.0f, bend_compliance_, 0.0f});
            }

            // 3. Interior horizontal edge (p1=v01, p2=v11) shared with bottom quad (j+1)
            if (j + 2 < H) {
                uint32_t v02 = static_cast<uint32_t>((j + 2) * W + i);
                bend_constraints_.push_back({v01, v11, v10, v02, 0.0f, bend_compliance_, 0.0f});
            }
        }
    }
}

void XPBDClothLab::reset(int preset_id) {
    const int W = grid_w_;
    const int H = grid_h_;
    const float total_mass = 1.85f; // 1.85 kg woven wool rug
    const float vertex_mass = total_mass / static_cast<float>(W * H);
    const float inv_m = 1.0f / vertex_mass;

    grabbed_vertex_ = -1;
    std::fill(grab_weights_.begin(), grab_weights_.end(), 0.0f);
    std::fill(stress_.begin(), stress_.end(), 0.0f);

    const float table_top_y = bench_half_extents_.y + cloth_thickness_ * 0.5f;

    for (int j = 0; j < H; ++j) {
        const float v = static_cast<float>(j) / static_cast<float>(H - 1) - 0.5f;
        for (int i = 0; i < W; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(W - 1) - 0.5f;
            const size_t idx = static_cast<size_t>(j * W + i);

            float x = u * cloth_width_;
            float z = v * cloth_depth_;
            float y = table_top_y + 0.004f;

            if (preset_id == 1) {
                // Drop from height with organic wave perturbation so natural folds form on landing
                float ripple = 0.045f * std::sin(u * 11.0f) * std::cos(v * 9.0f)
                             + 0.025f * std::sin((u + v) * 16.0f);
                y = table_top_y + 0.38f + ripple;
                x *= 0.96f;
                z *= 0.96f;
            } else if (preset_id == 2) {
                // Bunched / crumpled pile on the oak workbench
                float r = std::sqrt(u * u + v * v);
                float angle = std::atan2(v, u);
                float compress = 0.58f + 0.14f * std::sin(angle * 5.0f + r * 12.0f);
                x *= compress;
                z *= compress;
                y = table_top_y + 0.03f + 0.14f * (1.0f - r) * (0.5f + 0.5f * std::sin(u * 24.0f) * std::cos(v * 22.0f));
            } else if (preset_id == 3) {
                // Overhanging table edge drape test
                x += 0.34f;
                y = table_top_y + 0.015f;
            }

            pos_[idx] = {x, y, z};
            prev_pos_[idx] = {x, y, z};
            vel_[idx] = {0.0f, 0.0f, 0.0f};
            inv_mass_[idx] = inv_m;
        }
    }

    if (corners_pinned_) {
        inv_mass_[0] = 0.0f;
        inv_mass_[static_cast<size_t>(W - 1)] = 0.0f;
        inv_mass_[static_cast<size_t>((H - 1) * W)] = 0.0f;
        inv_mass_[static_cast<size_t>(H * W - 1)] = 0.0f;
    }

    compute_normals_and_sync_buffers();
}

void XPBDClothLab::set_param(int param_id, float value) {
    switch (param_id) {
        case PARAM_WARP_COMPLIANCE:
            warp_compliance_ = value;
            for (auto& c : stretch_constraints_) {
                if (c.axis == 0) c.compliance = value;
            }
            break;
        case PARAM_WEFT_COMPLIANCE:
            weft_compliance_ = value;
            for (auto& c : stretch_constraints_) {
                if (c.axis == 1) c.compliance = value;
            }
            break;
        case PARAM_BEND_COMPLIANCE:
            bend_compliance_ = value;
            for (auto& c : bend_constraints_) {
                c.compliance = value;
            }
            break;
        case PARAM_FRICTION:
            friction_coeff_ = clampf(value, 0.0f, 1.5f);
            break;
        case PARAM_GRAB_RADIUS:
            grab_radius_ = clampf(value, 0.06f, 0.65f);
            break;
        case PARAM_WIND_FORCE:
            wind_strength_ = value;
            break;
        case PARAM_GRAVITY:
            gravity_ = value;
            break;
        case PARAM_DAMPING:
            damping_ = clampf(value, 0.90f, 1.0f);
            break;
        default:
            break;
    }
}

void XPBDClothLab::trigger_action(int action_id) {
    if (action_id == ACTION_DROP_HEIGHT) {
        reset(1);
    } else if (action_id == ACTION_CRUMPLE_CENTER) {
        reset(2);
    } else if (action_id == ACTION_SMOOTH_RESET) {
        reset(0);
    } else if (action_id == ACTION_WIND_GUST) {
        gust_timer_ = 1.4f;
    } else if (action_id == ACTION_TOGGLE_PINS) {
        corners_pinned_ = !corners_pinned_;
        const int W = grid_w_;
        const int H = grid_h_;
        const float inv_m = static_cast<float>(W * H) / 1.85f;
        const float corner_val = corners_pinned_ ? 0.0f : inv_m;
        inv_mass_[0] = corner_val;
        inv_mass_[static_cast<size_t>(W - 1)] = corner_val;
        inv_mass_[static_cast<size_t>((H - 1) * W)] = corner_val;
        inv_mass_[static_cast<size_t>(H * W - 1)] = corner_val;
    }
}

int XPBDClothLab::pointer_down(const Vec3& ray_origin, const Vec3& ray_dir) {
    const size_t n = pos_.size();
    int best_idx = -1;
    float best_dist_sq = 0.08f * 0.08f; // 8 cm picking cylinder radius
    float best_t = 1e9f;

    for (size_t i = 0; i < n; ++i) {
        Vec3 to_p = pos_[i] - ray_origin;
        float t = dot(to_p, ray_dir);
        if (t <= 0.05f) continue;
        Vec3 closest = ray_origin + ray_dir * t;
        float d2 = length_sq(pos_[i] - closest);
        if (d2 < best_dist_sq && t < best_t) {
            best_dist_sq = d2;
            best_t = t;
            best_idx = static_cast<int>(i);
        }
    }

    if (best_idx < 0) {
        grabbed_vertex_ = -1;
        return 0;
    }

    grabbed_vertex_ = best_idx;
    grab_depth_ = best_t;
    grab_target_ = pos_[static_cast<size_t>(best_idx)];

    // Compute smooth geodesic/Euclidean Gaussian grab field around picked node
    const Vec3 center = grab_target_;
    const float inv_two_sigma2 = 1.0f / (2.0f * grab_radius_ * grab_radius_ * 0.35f);
    for (size_t i = 0; i < n; ++i) {
        float d2 = length_sq(pos_[i] - center);
        if (d2 < grab_radius_ * grab_radius_) {
            grab_weights_[i] = std::exp(-d2 * inv_two_sigma2);
        } else {
            grab_weights_[i] = 0.0f;
        }
    }
    return 1;
}

void XPBDClothLab::pointer_move(const Vec3& ray_origin, const Vec3& ray_dir) {
    if (grabbed_vertex_ < 0) return;
    grab_target_ = ray_origin + ray_dir * grab_depth_;
    // Prevent dragging deep inside the solid workbench slab
    const float min_y = bench_half_extents_.y + cloth_thickness_ * 0.55f;
    if (std::abs(grab_target_.x) < bench_half_extents_.x &&
        std::abs(grab_target_.z) < bench_half_extents_.z &&
        grab_target_.y < min_y) {
        grab_target_.y = min_y;
    }
}

void XPBDClothLab::pointer_up() {
    grabbed_vertex_ = -1;
    std::fill(grab_weights_.begin(), grab_weights_.end(), 0.0f);
}

void XPBDClothLab::step(float dt, int substeps) {
    const double t0 = emscripten_get_now();
    substeps = std::clamp(substeps, 1, 24);
    const float sub_dt = dt / static_cast<float>(substeps);
    const size_t n = pos_.size();

    std::fill(frame_stress_accum_.begin(), frame_stress_accum_.end(), 0.0f);

    if (gust_timer_ > 0.0f) {
        gust_timer_ = std::max(0.0f, gust_timer_ - dt);
    }

    const Vec3 grab_delta = (grabbed_vertex_ >= 0)
        ? (grab_target_ - pos_[static_cast<size_t>(grabbed_vertex_)])
        : Vec3{0.0f, 0.0f, 0.0f};

    for (int s = 0; s < substeps; ++s) {
        sim_time_ += sub_dt;

        // 1. Symplectic Euler / Verlet prediction + external aerodynamic forces
        const float active_wind = wind_strength_ + (gust_timer_ > 0.0f ? 6.5f * std::sin(gust_timer_ * 3.14159f) : 0.0f);

        for (size_t i = 0; i < n; ++i) {
            if (inv_mass_[i] <= 0.0f) continue;

            prev_pos_[i] = pos_[i];

            Vec3 accel{0.0f, gravity_, 0.0f};
            if (active_wind > 1e-4f) {
                float turb_x = std::sin(pos_[i].z * 7.0f + sim_time_ * 9.0f) * 0.5f + 0.8f;
                float turb_y = std::cos(pos_[i].x * 8.0f + sim_time_ * 11.0f) * 0.45f;
                accel.x += active_wind * turb_x;
                accel.y += active_wind * turb_y;
            }

            vel_[i] = (vel_[i] + accel * sub_dt) * damping_;
            pos_[i] += vel_[i] * sub_dt;

            // Apply interactive 3D Gaussian patch manipulation
            if (grabbed_vertex_ >= 0 && grab_weights_[i] > 1e-4f) {
                float w = grab_weights_[i];
                pos_[i] += grab_delta * (w * 0.35f);
                vel_[i] *= (1.0f - 0.5f * w);
            }
        }

        // Reset XPBD Lagrange multipliers for this substep
        for (auto& c : stretch_constraints_) c.lambda = 0.0f;
        for (auto& c : bend_constraints_) c.lambda = 0.0f;

        // 2. XPBD Constraint Projection (2 Gauss-Seidel iterations per substep)
        for (int iter = 0; iter < 2; ++iter) {
            solve_stretch_constraints(sub_dt);
            solve_bending_constraints(sub_dt);
        }

        // 3. Spatial-Hash Self-Collision (every 2nd substep for high throughput)
        if ((s & 1) == 0) {
            build_spatial_hash();
            solve_self_collisions();
        }

        // 4. Beveled Oak Workbench & Floor SDF Collision + Coulomb Friction
        solve_workbench_collisions();

        // 5. First-order velocity update from projected positions
        const float inv_sub_dt = 1.0f / sub_dt;
        for (size_t i = 0; i < n; ++i) {
            if (inv_mass_[i] <= 0.0f) {
                vel_[i] = {0.0f, 0.0f, 0.0f};
                continue;
            }
            vel_[i] = (pos_[i] - prev_pos_[i]) * inv_sub_dt;
        }
    }

    // Smooth stress heatmap telemetry
    float max_s = 0.0f;
    float ke = 0.0f;
    const float v_mass = 1.85f / static_cast<float>(n);
    for (size_t i = 0; i < n; ++i) {
        float target_s = clampf(frame_stress_accum_[i] / static_cast<float>(substeps * 2) * 18.0f, 0.0f, 1.0f);
        stress_[i] = stress_[i] * 0.75f + target_s * 0.25f;
        if (stress_[i] > max_s) max_s = stress_[i];
        ke += 0.5f * v_mass * length_sq(vel_[i]);
    }
    max_stress_ = max_s;
    kinetic_energy_j_ = ke;

    compute_normals_and_sync_buffers();

    const double t1 = emscripten_get_now();
    last_solve_ms_ = static_cast<float>(t1 - t0);
}

void XPBDClothLab::solve_stretch_constraints(float dt) {
    const float inv_dt2 = 1.0f / (dt * dt);
    float err_sum = 0.0f;

    for (auto& c : stretch_constraints_) {
        const float w0 = inv_mass_[c.i0];
        const float w1 = inv_mass_[c.i1];
        const float w_sum = w0 + w1;
        if (w_sum <= 0.0f) continue;

        Vec3 delta = pos_[c.i0] - pos_[c.i1];
        float len = length(delta);
        if (len < 1e-7f) continue;

        float C = len - c.rest_length;
        err_sum += std::abs(C);

        float alpha_tilde = c.compliance * inv_dt2;
        float d_lambda = (-C - alpha_tilde * c.lambda) / (w_sum + alpha_tilde);
        c.lambda += d_lambda;

        Vec3 grad = delta / len;
        Vec3 corr = grad * d_lambda;
        if (w0 > 0.0f) pos_[c.i0] += corr * w0;
        if (w1 > 0.0f) pos_[c.i1] -= corr * w1;

        float strain = std::abs(C) / c.rest_length;
        frame_stress_accum_[c.i0] += strain;
        frame_stress_accum_[c.i1] += strain;
    }

    avg_constraint_err_ = stretch_constraints_.empty()
        ? 0.0f
        : (err_sum / static_cast<float>(stretch_constraints_.size())) * 1000.0f; // mm
}

void XPBDClothLab::solve_bending_constraints(float dt) {
    const float inv_dt2 = 1.0f / (dt * dt);

    for (auto& c : bend_constraints_) {
        const float w1 = inv_mass_[c.p1];
        const float w2 = inv_mass_[c.p2];
        const float w3 = inv_mass_[c.p3];
        const float w4 = inv_mass_[c.p4];
        if (w1 + w2 + w3 + w4 <= 0.0f) continue;

        // Relative coordinates with p1 at origin (Müller et al. 2007)
        Vec3 p2 = pos_[c.p2] - pos_[c.p1];
        Vec3 p3 = pos_[c.p3] - pos_[c.p1];
        Vec3 p4 = pos_[c.p4] - pos_[c.p1];

        Vec3 c23 = cross(p2, p3);
        Vec3 c24 = cross(p2, p4);
        float len23 = length(c23);
        float len24 = length(c24);
        if (len23 < 1e-7f || len24 < 1e-7f) continue;

        Vec3 n1 = c23 / len23;
        Vec3 n2 = c24 / len24;
        float d = clampf(dot(n1, n2), -1.0f, 1.0f);

        Vec3 q3 = (cross(p2, n2) + cross(n1, p2) * d) / len23;
        Vec3 q4 = (cross(p2, n1) + cross(n2, p2) * d) / len24;
        Vec3 q2 = (cross(p3, n2) + cross(n1, p3) * d) * (-1.0f / len23)
                - (cross(p4, n1) + cross(n2, p4) * d) * (1.0f / len24);
        Vec3 q1 = (q2 + q3 + q4) * -1.0f;

        float denom = w1 * length_sq(q1) + w2 * length_sq(q2) +
                      w3 * length_sq(q3) + w4 * length_sq(q4);
        if (denom < 1e-9f) continue;

        float phi = std::acos(d);
        float sin_phi = std::max(std::sqrt(std::max(0.0f, 1.0f - d * d)), 1e-4f);
        float scale_factor = clampf(phi / sin_phi, 1.0f, 2.5f);

        float alpha_tilde = c.compliance * inv_dt2;
        float num = -scale_factor * (phi - c.rest_angle) - alpha_tilde * c.lambda;
        float d_lambda = num / (denom + alpha_tilde);
        c.lambda += d_lambda;

        if (w1 > 0.0f) pos_[c.p1] += q1 * (w1 * d_lambda);
        if (w2 > 0.0f) pos_[c.p2] += q2 * (w2 * d_lambda);
        if (w3 > 0.0f) pos_[c.p3] += q3 * (w3 * d_lambda);
        if (w4 > 0.0f) pos_[c.p4] += q4 * (w4 * d_lambda);

        // Add subtle crease stress visualization on sharp folds
        float bend_strain = phi * 0.04f;
        frame_stress_accum_[c.p1] += bend_strain;
        frame_stress_accum_[c.p2] += bend_strain;
    }
}

void XPBDClothLab::build_spatial_hash() {
    const float cell_size = cloth_thickness_ * 2.2f;
    const float inv_cell = 1.0f / cell_size;
    const size_t n = pos_.size();

    std::fill(cell_counts_.begin(), cell_counts_.end(), 0);

    for (size_t i = 0; i < n; ++i) {
        int cx = static_cast<int>(std::floor(pos_[i].x * inv_cell));
        int cy = static_cast<int>(std::floor(pos_[i].y * inv_cell));
        int cz = static_cast<int>(std::floor(pos_[i].z * inv_cell));
        uint32_t h = spatial_hash(cx, cy, cz, HASH_TABLE_SIZE);
        cell_counts_[h]++;
    }

    int running = 0;
    for (int b = 0; b < HASH_TABLE_SIZE; ++b) {
        cell_offsets_[b] = running;
        cell_cursor_[b] = running;
        running += cell_counts_[b];
    }
    cell_offsets_[HASH_TABLE_SIZE] = running;

    for (size_t i = 0; i < n; ++i) {
        int cx = static_cast<int>(std::floor(pos_[i].x * inv_cell));
        int cy = static_cast<int>(std::floor(pos_[i].y * inv_cell));
        int cz = static_cast<int>(std::floor(pos_[i].z * inv_cell));
        uint32_t h = spatial_hash(cx, cy, cz, HASH_TABLE_SIZE);
        sorted_particles_[cell_cursor_[h]++] = static_cast<uint32_t>(i);
    }
}

void XPBDClothLab::solve_self_collisions() {
    const float min_dist = cloth_thickness_;
    const float min_dist_sq = min_dist * min_dist;
    const float cell_size = cloth_thickness_ * 2.2f;
    const float inv_cell = 1.0f / cell_size;
    const int W = grid_w_;
    const size_t n = pos_.size();

    int pairs = 0;

    for (size_t i = 0; i < n; ++i) {
        const float wi = inv_mass_[i];
        if (wi <= 0.0f) continue;

        const Vec3 pi = pos_[i];
        const int ix = static_cast<int>(i) % W;
        const int iy = static_cast<int>(i) / W;

        const int cx = static_cast<int>(std::floor(pi.x * inv_cell));
        const int cy = static_cast<int>(std::floor(pi.y * inv_cell));
        const int cz = static_cast<int>(std::floor(pi.z * inv_cell));

        for (int dz = -1; dz <= 1; ++dz) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    uint32_t h = spatial_hash(cx + dx, cy + dy, cz + dz, HASH_TABLE_SIZE);
                    int start = cell_offsets_[h];
                    int end = cell_offsets_[h + 1];

                    for (int k = start; k < end; ++k) {
                        uint32_t j = sorted_particles_[k];
                        if (j <= i) continue;

                        // Skip immediate topological neighbors in the woven grid
                        int jx = static_cast<int>(j) % W;
                        int jy = static_cast<int>(j) / W;
                        if (std::abs(ix - jx) <= 2 && std::abs(iy - jy) <= 2) continue;

                        Vec3 diff = pos_[i] - pos_[j];
                        float d2 = length_sq(diff);
                        if (d2 >= min_dist_sq || d2 < 1e-10f) continue;

                        float dist = std::sqrt(d2);
                        float penetration = min_dist - dist;
                        Vec3 normal = diff / dist;

                        float wj = inv_mass_[j];
                        float w_sum = wi + wj;
                        if (w_sum <= 0.0f) continue;

                        float corr_mag = (penetration / w_sum) * 0.65f;
                        pos_[i] += normal * (corr_mag * wi);
                        if (wj > 0.0f) pos_[j] -= normal * (corr_mag * wj);

                        // Subtle fabric-on-fabric friction damping
                        Vec3 rel_disp = (pos_[i] - prev_pos_[i]) - (pos_[j] - prev_pos_[j]);
                        Vec3 tang_disp = rel_disp - normal * dot(rel_disp, normal);
                        pos_[i] -= tang_disp * 0.08f;
                        if (wj > 0.0f) pos_[j] += tang_disp * 0.08f;

                        pairs++;
                    }
                }
            }
        }
    }
    self_collision_pairs_ = pairs;
}

float XPBDClothLab::sdf_beveled_workbench(const Vec3& p, Vec3& out_normal) const {
    // Signed distance to a rounded/beveled box centered at origin
    Vec3 q{
        std::abs(p.x) - (bench_half_extents_.x - bench_bevel_),
        std::abs(p.y) - (bench_half_extents_.y - bench_bevel_),
        std::abs(p.z) - (bench_half_extents_.z - bench_bevel_)
    };

    Vec3 q_pos{
        std::max(q.x, 0.0f),
        std::max(q.y, 0.0f),
        std::max(q.z, 0.0f)
    };

    float outside_dist = length(q_pos);
    float inside_dist = std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f);
    float sdf = outside_dist + inside_dist - bench_bevel_;

    if (outside_dist > 1e-6f) {
        out_normal = {
            (p.x >= 0.0f ? 1.0f : -1.0f) * q_pos.x / outside_dist,
            (p.y >= 0.0f ? 1.0f : -1.0f) * q_pos.y / outside_dist,
            (p.z >= 0.0f ? 1.0f : -1.0f) * q_pos.z / outside_dist
        };
    } else {
        // Interior axis-aligned normal
        if (q.y >= q.x && q.y >= q.z) {
            out_normal = {0.0f, p.y >= 0.0f ? 1.0f : -1.0f, 0.0f};
        } else if (q.x >= q.z) {
            out_normal = {p.x >= 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f};
        } else {
            out_normal = {0.0f, 0.0f, p.z >= 0.0f ? 1.0f : -1.0f};
        }
    }
    return sdf;
}

void XPBDClothLab::solve_workbench_collisions() {
    const float contact_radius = cloth_thickness_ * 0.5f;
    const size_t n = pos_.size();

    for (size_t i = 0; i < n; ++i) {
        if (inv_mass_[i] <= 0.0f) continue;

        // 1. Beveled Oak Workbench SDF Collision
        Vec3 normal{0.0f, 1.0f, 0.0f};
        float sdf = sdf_beveled_workbench(pos_[i], normal);
        if (sdf < contact_radius) {
            float pen = contact_radius - sdf;
            pos_[i] += normal * pen;

            // Coulomb static & kinetic friction against oak surface
            Vec3 disp = pos_[i] - prev_pos_[i];
            Vec3 tang = disp - normal * dot(disp, normal);
            float tang_len = length(tang);
            if (tang_len > 1e-7f) {
                float max_friction = friction_coeff_ * pen;
                float scale = std::min(1.0f, max_friction / tang_len);
                pos_[i] -= tang * scale;
            }
        }

        // 2. Studio Floor Collision
        if (pos_[i].y < floor_y_ + contact_radius) {
            float pen = (floor_y_ + contact_radius) - pos_[i].y;
            pos_[i].y = floor_y_ + contact_radius;
            Vec3 disp = pos_[i] - prev_pos_[i];
            disp.y = 0.0f;
            float tang_len = length(disp);
            if (tang_len > 1e-7f) {
                float scale = std::min(1.0f, (friction_coeff_ * 1.2f * pen) / tang_len);
                pos_[i].x -= disp.x * scale;
                pos_[i].z -= disp.z * scale;
            }
        }
    }
}

void XPBDClothLab::compute_normals_and_sync_buffers() {
    const size_t n = pos_.size();
    std::fill(norm_flat_.begin(), norm_flat_.end(), 0.0f);

    // Accumulate area-weighted face normals
    const size_t idx_count = indices_.size();
    for (size_t k = 0; k < idx_count; k += 3) {
        uint32_t i0 = indices_[k + 0];
        uint32_t i1 = indices_[k + 1];
        uint32_t i2 = indices_[k + 2];

        Vec3 e1 = pos_[i1] - pos_[i0];
        Vec3 e2 = pos_[i2] - pos_[i0];
        Vec3 fn = cross(e1, e2);

        norm_flat_[i0 * 3 + 0] += fn.x;
        norm_flat_[i0 * 3 + 1] += fn.y;
        norm_flat_[i0 * 3 + 2] += fn.z;

        norm_flat_[i1 * 3 + 0] += fn.x;
        norm_flat_[i1 * 3 + 1] += fn.y;
        norm_flat_[i1 * 3 + 2] += fn.z;

        norm_flat_[i2 * 3 + 0] += fn.x;
        norm_flat_[i2 * 3 + 1] += fn.y;
        norm_flat_[i2 * 3 + 2] += fn.z;
    }

    // Copy positions and normalize vertex normals into contiguous WebGL2 VBOs
    for (size_t i = 0; i < n; ++i) {
        pos_flat_[i * 3 + 0] = pos_[i].x;
        pos_flat_[i * 3 + 1] = pos_[i].y;
        pos_flat_[i * 3 + 2] = pos_[i].z;

        float nx = norm_flat_[i * 3 + 0];
        float ny = norm_flat_[i * 3 + 1];
        float nz = norm_flat_[i * 3 + 2];
        float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-8f) {
            float inv = 1.0f / len;
            norm_flat_[i * 3 + 0] = nx * inv;
            norm_flat_[i * 3 + 1] = ny * inv;
            norm_flat_[i * 3 + 2] = nz * inv;
        } else {
            norm_flat_[i * 3 + 0] = 0.0f;
            norm_flat_[i * 3 + 1] = 1.0f;
            norm_flat_[i * 3 + 2] = 0.0f;
        }
    }
}

float XPBDClothLab::get_telemetry(int metric_id) const {
    switch (metric_id) {
        case TELEM_SOLVE_MS:        return last_solve_ms_;
        case TELEM_CONSTRAINT_ERR:  return avg_constraint_err_;
        case TELEM_KINETIC_ENERGY:  return kinetic_energy_j_;
        case TELEM_COLLISION_PAIRS: return static_cast<float>(self_collision_pairs_);
        case TELEM_ACTIVE_NODES:    return static_cast<float>(pos_.size());
        case TELEM_MAX_STRESS:      return max_stress_;
        default:                    return 0.0f;
    }
}

} // namespace synapse

// Global Engine State & C ABI Exports
namespace {
    synapse::XPBDClothLab g_lab1_cloth;
    int g_active_lab = 1;
}

extern "C" {

void engine_init(int grid_w, int grid_h) {
    g_lab1_cloth.init(grid_w, grid_h);
}

void engine_set_lab(int lab_id) {
    g_active_lab = lab_id;
    // Labs 02-06 solver dispatch will be wired in Parts 2 & 3
}

void engine_step(float dt, int substeps) {
    if (g_active_lab == 1) {
        g_lab1_cloth.step(dt, substeps);
    }
}

void engine_reset(int preset_id) {
    if (g_active_lab == 1) {
        g_lab1_cloth.reset(preset_id);
    }
}

void engine_set_param(int param_id, float value) {
    if (g_active_lab == 1) {
        g_lab1_cloth.set_param(param_id, value);
    }
}

const float* engine_get_vertex_ptr() {
    return g_lab1_cloth.vertex_ptr();
}

const float* engine_get_normal_ptr() {
    return g_lab1_cloth.normal_ptr();
}

const float* engine_get_uv_ptr() {
    return g_lab1_cloth.uv_ptr();
}

const float* engine_get_stress_ptr() {
    return g_lab1_cloth.stress_ptr();
}

const uint32_t* engine_get_index_ptr() {
    return g_lab1_cloth.index_ptr();
}

int engine_get_vertex_count() {
    return g_lab1_cloth.vertex_count();
}

int engine_get_index_count() {
    return g_lab1_cloth.index_count();
}

float engine_get_telemetry(int metric_id) {
    return g_lab1_cloth.get_telemetry(metric_id);
}

int engine_pointer_down(float ox, float oy, float oz, float dx, float dy, float dz) {
    if (g_active_lab == 1) {
        return g_lab1_cloth.pointer_down({ox, oy, oz}, {dx, dy, dz});
    }
    return 0;
}

void engine_pointer_move(float ox, float oy, float oz, float dx, float dy, float dz) {
    if (g_active_lab == 1) {
        g_lab1_cloth.pointer_move({ox, oy, oz}, {dx, dy, dz});
    }
}

void engine_pointer_up() {
    if (g_active_lab == 1) {
        g_lab1_cloth.pointer_up();
    }
}

void engine_trigger_action(int action_id) {
    if (g_active_lab == 1) {
        g_lab1_cloth.trigger_action(action_id);
    }
}

} // extern "C"
