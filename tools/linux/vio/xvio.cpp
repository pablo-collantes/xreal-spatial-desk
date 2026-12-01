// xvio: the head's pose in 6DoF from the XREAL Eye's colour camera and the glasses' IMU, by OpenVINS
// (a monocular MSCKF), on the host. The glasses track themselves in 6DoF but never send the pose out
// (docs/research/notes-eye-camera-and-pose.md); XREAL's own SDK does what this does, on the phone.
//
//     tools/linux/vio/build/xvio /tmp/vio/desk.xvio                     # replay a recording
//     tools/linux/vio/record.py 0 - | tools/linux/vio/build/xvio -      # live
//
// Input is record.py's stream: IMU reports (1000 Hz) and HEVC access units, each stamped on the
// glasses' clock. Frames are decoded (libavcodec), undistorted with the factory's five-term model
// (OpenVINS's radtan has four), and handed to OpenVINS once the IMU has passed them, as OpenVINS's
// ROS node does. Options:
//     --config DIR   make_config.py's output (default: build/config next to this binary)
//     --poses FILE   each tracked frame's pose, TUM format: t x y z qx qy qz qw (the IMU in the world)
//     --udp H:P      the pose at the IMU's rate, carried on from the last frame by the IMU (Fast, PoseOut)
//     --smooth S     each update's step in the pose sent fades over S seconds (default 0.2; 0 for steps)
//     --viz DIR      every 30th tracked frame with its features drawn, as JPEG
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <opencv2/opencv.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
}

#include "core/VioManager.h"
#include "core/VioManagerOptions.h"
#include "state/Propagator.h"
#include "utils/quat_ops.h"
#include "state/State.h"
#include "types/IMU.h"
#include "types/Vec.h"
#include "utils/opencv_yaml_parse.h"
#include "utils/print.h"
#include "utils/sensor_data.h"

namespace {

constexpr char MAGIC[] = "XVIO1\n";
constexpr int KIND_IMU = 1, KIND_FRAME = 2;

double secs(uint64_t ns, uint64_t base) { return (double)(int64_t)(ns - base) * 1e-9; }

int64_t host_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- HEVC access units to grey frames ----

struct Decoder {
    AVCodecContext *ctx = nullptr;
    AVPacket *pkt = nullptr;
    AVFrame *frame = nullptr;
    std::vector<uint8_t> buf;
    int64_t index = 0;
    std::map<int64_t, uint64_t> stamps; // pts -> capture time, until the frame comes out

    Decoder() {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
        if (!codec) throw std::runtime_error("no HEVC decoder in libavcodec");
        ctx = avcodec_alloc_context3(codec);
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->thread_count = 4; // slices only (below): frame threads would hold frames back
        ctx->thread_type = FF_THREAD_SLICE;
        if (avcodec_open2(ctx, codec, nullptr) < 0) throw std::runtime_error("can't open the HEVC decoder");
        pkt = av_packet_alloc();
        frame = av_frame_alloc();
    }
    ~Decoder() {
        av_frame_free(&frame);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
    }

    /** Feeds one access unit; out gets the grey frames (with their capture times) it completes. */
    void decode(const uint8_t *data, size_t n, uint64_t t, std::vector<std::pair<uint64_t, cv::Mat>> &out) {
        buf.assign(data, data + n);
        buf.resize(n + AV_INPUT_BUFFER_PADDING_SIZE, 0);
        pkt->data = buf.data();
        pkt->size = (int)n;
        pkt->pts = index;
        stamps[index++] = t;
        if (avcodec_send_packet(ctx, pkt) < 0) return; // before the first key frame
        while (avcodec_receive_frame(ctx, frame) == 0) {
            auto it = stamps.find(frame->pts);
            if (it == stamps.end()) continue;
            uint64_t stamp = it->second;
            stamps.erase(stamps.begin(), std::next(it));
            cv::Mat grey(frame->height, frame->width, CV_8UC1);
            if (frame->format == AV_PIX_FMT_YUV420P10LE) {
                for (int y = 0; y < frame->height; y++) {
                    auto *src = (const uint16_t *)(frame->data[0] + (size_t)y * frame->linesize[0]);
                    auto *dst = grey.ptr<uint8_t>(y);
                    for (int x = 0; x < frame->width; x++) dst[x] = (uint8_t)(src[x] >> 2);
                }
            } else { // 8-bit YUV: the luma plane is the grey picture
                for (int y = 0; y < frame->height; y++)
                    memcpy(grey.ptr<uint8_t>(y), frame->data[0] + (size_t)y * frame->linesize[0], frame->width);
            }
            out.emplace_back(stamp, grey);
        }
        if (stamps.size() > 64) stamps.erase(stamps.begin()); // a unit that never made a frame
    }
};

// ---- the stream ----

struct Record {
    int kind;
    uint64_t t;
    std::vector<uint8_t> payload;
};

bool read_record(FILE *in, Record &r) {
    uint8_t h[13];
    if (fread(h, 1, sizeof h, in) != sizeof h) return false;
    r.kind = h[0];
    memcpy(&r.t, h + 1, 8);
    uint32_t n;
    memcpy(&n, h + 9, 4);
    if (n > (64u << 20)) return false;
    r.payload.resize(n);
    return fread(r.payload.data(), 1, n, in) == n;
}

// ---- the pose out, for xdesk ----

/** One UDP datagram per IMU report once tracking, 52 bytes, little-endian:
 *  "XVP1" | glasses time ns u64 | orientation x, y, z, w f32 (Hamilton: the IMU's axes in the world's)
 *  | position x, y, z f32 (m, the IMU in the world) | velocity x, y, z f32 (m/s, the IMU's axes)
 *  The world is OpenVINS's: z up (against gravity), x and y wherever tracking started. */
struct PoseOut {
    int fd = -1;
    sockaddr_in to{};
    explicit PoseOut(const std::string &where) {
        auto colon = where.rfind(':');
        if (colon == std::string::npos) throw std::runtime_error("--udp wants host:port");
        fd = socket(AF_INET, SOCK_DGRAM, 0);
        to.sin_family = AF_INET;
        to.sin_port = htons((uint16_t)std::stoi(where.substr(colon + 1)));
        if (inet_pton(AF_INET, where.substr(0, colon).c_str(), &to.sin_addr) != 1)
            throw std::runtime_error("--udp wants an IPv4 address");
    }
    void send(uint64_t t, const Eigen::Matrix3d &R, const Eigen::Vector3d &p, const Eigen::Vector3d &v_world) {
        uint8_t b[52];
        memcpy(b, "XVP1", 4);
        memcpy(b + 4, &t, 8);
        Eigen::Quaterniond q(R);
        Eigen::Vector3d v = R.transpose() * v_world;
        float f[10] = {(float)q.x(), (float)q.y(), (float)q.z(), (float)q.w(), (float)p(0), (float)p(1), (float)p(2),
                       (float)v(0), (float)v(1), (float)v(2)};
        memcpy(b + 12, f, sizeof f);
        sendto(fd, b, sizeof b, 0, (sockaddr *)&to, sizeof to);
    }
};

/** The pose at the IMU's rate between camera updates: OpenVINS's state at its last update, carried on
 * by every IMU report since (the biases held). Propagator::fast_state_propagate does this too, but
 * after its first call it keeps its time on the IMU's clock while taking the camera's, so every call
 * after fails (OpenVINS 2025-11; its ROS node gets by asking a little ahead). */
struct Fast {
    std::deque<ov_core::ImuData> recent; // the last ~0.5 s
    Eigen::Matrix3d R;                   // IMU -> world
    Eigen::Vector3d p, v, bg, ba, w;     // world position and velocity; gyro, accel biases; last turn rate
    double t = -1;                       // on the IMU's clock
    double gravity = 9.81;
    // Each update moves the estimate a little (median 0.5 mm, 1.3 mm in 10, 30 times a second; on a
    // 90 s take 2026-11-30): sent as steps, a window 1 m away shook by pixels and its text couldn't be
    // read. The step is kept as an offset on what's sent instead, and fades over [smooth] seconds;
    // the IMU carries the motion meanwhile.
    Eigen::Vector3d dp = Eigen::Vector3d::Zero(), dv = Eigen::Vector3d::Zero();
    double smooth = 0.2;
    static constexpr double JUMP_M = 0.1; // more is OpenVINS starting over: sent as it is

    void step(const ov_core::ImuData &m, bool fade = true) {
        double dt = m.timestamp - t;
        if (dt <= 0) return;
        if (dt > 0.05) dt = 0.05;
        w = m.wm - bg;
        Eigen::Vector3d a = R * (m.am - ba) - Eigen::Vector3d(0, 0, gravity);
        p += v * dt + 0.5 * a * dt * dt;
        v += a * dt;
        double angle = w.norm() * dt;
        if (angle > 1e-12) R = R * Eigen::AngleAxisd(angle, w.normalized()).toRotationMatrix();
        t = m.timestamp;
        if (fade && smooth > 0) {
            double k = std::exp(-dt / smooth);
            dp *= k, dv *= k;
        }
    }
    void imu(const ov_core::ImuData &m) {
        recent.push_back(m);
        while (!recent.empty() && recent.front().timestamp < m.timestamp - 0.5) recent.pop_front();
        if (t >= 0) step(m);
    }
    /** From OpenVINS's state just updated, on to the newest IMU report. */
    void reset(const std::shared_ptr<ov_msckf::State> &st) {
        double was_t = t;
        Eigen::Vector3d was_p = p + dp, was_v = v + dv; // as last sent
        R = ov_core::quat_2_Rot(st->_imu->quat()).transpose(); // JPL q_GtoI gives R_GtoI
        p = st->_imu->pos(), v = st->_imu->vel(), bg = st->_imu->bias_g(), ba = st->_imu->bias_a();
        t = st->_timestamp + st->_calib_dt_CAMtoIMU->value()(0);
        w.setZero();
        for (const auto &m : recent)
            if (m.timestamp > t) step(m, false);
        if (was_t >= 0 && std::abs(t - was_t) < 1e-6 && (was_p - p).norm() < JUMP_M) dp = was_p - p, dv = was_v - v;
        else dp.setZero(), dv.setZero();
    }
    Eigen::Vector3d sent_p() const { return p + dp; }
    Eigen::Vector3d sent_v() const { return v + dv; }
};

struct Undistort {
    cv::Mat map1, map2, mask;
};

Undistort make_undistort(const std::string &imucam) {
    cv::FileStorage fs(imucam, cv::FileStorage::READ);
    if (!fs.isOpened()) throw std::runtime_error("can't read " + imucam);
    cv::FileNode cam = fs["cam0"];
    std::vector<double> k, d, res;
    cam["intrinsics"] >> k;
    cam["xvio_undistort"] >> d;
    cam["resolution"] >> res;
    if (k.size() != 4 || d.size() != 5 || res.size() != 2)
        throw std::runtime_error(imucam + " has no intrinsics, xvio_undistort or resolution; run make_config.py");
    cv::Mat K = (cv::Mat_<double>(3, 3) << k[0], 0, k[2], 0, k[1], k[3], 0, 0, 1);
    cv::Size size((int)res[0], (int)res[1]);
    Undistort u;
    cv::initUndistortRectifyMap(K, cv::Mat(d), cv::Mat(), K, size, CV_16SC2, u.map1, u.map2);
    // Pixels the undistorted picture has no source for, grown a little: features are kept off them.
    cv::Mat valid;
    cv::remap(cv::Mat(size, CV_8UC1, cv::Scalar(255)), valid, u.map1, u.map2, cv::INTER_NEAREST, cv::BORDER_CONSTANT, 0);
    cv::erode(valid, valid, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(17, 17)));
    u.mask = 255 - valid; // OpenVINS: 255 is masked out
    return u;
}

} // namespace

int main(int argc, char **argv) {
    std::string config, poses_path, udp, viz, input;
    double smooth = 0.2;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error(a + " needs a value");
            return argv[++i];
        };
        if (a == "--config") config = next();
        else if (a == "--poses") poses_path = next();
        else if (a == "--udp") udp = next();
        else if (a == "--viz") viz = next();
        else if (a == "--smooth") smooth = std::stod(next());
        else if (a == "-h" || a == "--help") {
            fprintf(stderr, "xvio [--config DIR] [--poses FILE] [--udp HOST:PORT] [--smooth S] [--viz DIR] SESSION|-\n");
            return 2;
        } else input = a;
    }
    if (input.empty()) {
        fprintf(stderr, "xvio [--config DIR] [--poses FILE] [--udp HOST:PORT] [--smooth S] [--viz DIR] SESSION|-\n");
        return 2;
    }
    if (config.empty()) {
        std::string self = argv[0];
        auto slash = self.rfind('/');
        config = (slash == std::string::npos ? std::string(".") : self.substr(0, slash)) + "/config";
    }

    FILE *in = input == "-" ? stdin : fopen(input.c_str(), "rb");
    if (!in) {
        fprintf(stderr, "can't open %s\n", input.c_str());
        return 1;
    }
    char magic[6];
    if (fread(magic, 1, 6, in) != 6 || memcmp(magic, MAGIC, 6) != 0) {
        fprintf(stderr, "%s isn't a record.py stream\n", input.c_str());
        return 1;
    }

    auto parser = std::make_shared<ov_core::YamlParser>(config + "/estimator_config.yaml");
    std::string verbosity = "INFO";
    parser->parse_config("verbosity", verbosity);
    ov_core::Printer::setPrintLevel(verbosity);
    ov_msckf::VioManagerOptions params;
    params.print_and_load(parser);
    params.use_multi_threading_subs = false;
    if (!parser->successful()) {
        fprintf(stderr, "OpenVINS couldn't read all of %s\n", config.c_str());
        return 1;
    }
    auto app = std::make_shared<ov_msckf::VioManager>(params);
    Undistort und = make_undistort(config + "/kalibr_imucam_chain.yaml");

    FILE *poses = poses_path.empty() ? nullptr : fopen(poses_path.c_str(), "w");
    std::unique_ptr<PoseOut> out = udp.empty() ? nullptr : std::make_unique<PoseOut>(udp);
    if (!viz.empty()) std::filesystem::create_directories(viz);

    Decoder dec;
    std::deque<ov_core::CameraData> queue;
    std::vector<std::pair<uint64_t, cv::Mat>> decoded;
    Record r;
    uint64_t base = 0;
    bool have_base = false;
    double last_imu = -1, last_kept = -1e9, report_at = 0, accel_sum[3] = {0, 0, 0};
    int accel_n = 0;
    long imu_n = 0, frames_in = 0, frames_decoded = 0, tracked = 0, viz_n = 0;
    double track_ms = 0, track_max = 0, decode_ms = 0;
    bool was_init = false;
    long sent = 0; // --udp: poses sent
    Fast fast;
    fast.gravity = params.gravity_mag;
    fast.smooth = smooth;
    // Live: how far behind the glasses this is, as each IMU report's arrival here less the quickest
    // seen (its transport); a backlog grows if tracking can't keep up.
    const bool live = input == "-";
    int64_t fastest = INT64_MAX, behind_max = 0;
    Eigen::Vector3d start_p = Eigen::Vector3d::Zero(), prev_p = Eigen::Vector3d::Zero();
    double path_len = 0;

    while (read_record(in, r)) {
        if (!have_base) base = r.t, have_base = true;
        if (r.kind == KIND_IMU && r.payload.size() >= 24) {
            float v[6];
            memcpy(v, r.payload.data(), 24);
            ov_core::ImuData m;
            m.timestamp = secs(r.t, base);
            if (m.timestamp <= last_imu) continue; // OpenVINS wants them in order
            last_imu = m.timestamp;
            m.wm << v[0], v[1], v[2];
            m.am << v[3], v[4], v[5];
            if (live) {
                int64_t d = host_ns() - (int64_t)r.t;
                fastest = std::min(fastest, d);
                behind_max = std::max(behind_max, d - fastest);
            }
            if (accel_n < 1000) accel_sum[0] += v[3], accel_sum[1] += v[4], accel_sum[2] += v[5], accel_n++;
            app->feed_measurement_imu(m);
            fast.imu(m);
            imu_n++;

            // Frames the IMU has now passed, in time order (as ov_msckf's ROS1 node).
            double dt = app->get_state()->_calib_dt_CAMtoIMU->value()(0);
            while (!queue.empty() && queue.front().timestamp + dt < m.timestamp) {
                double t0 = now_ms();
                app->feed_measurement_camera(queue.front());
                double took = now_ms() - t0;
                track_ms += took, track_max = std::max(track_max, took), tracked++;
                queue.pop_front();
                if (app->initialized()) fast.reset(app->get_state());
                if (app->initialized()) {
                    auto st = app->get_state();
                    Eigen::Vector4d q = st->_imu->quat();
                    Eigen::Vector3d p = st->_imu->pos();
                    if (!was_init) {
                        start_p = prev_p = p;
                        fprintf(stderr, "tracking from %.2f s\n", st->_timestamp);
                        was_init = true;
                    }
                    path_len += (p - prev_p).norm();
                    prev_p = p;
                    if (poses)
                        fprintf(poses, "%.6f %.6f %.6f %.6f %.7f %.7f %.7f %.7f\n", st->_timestamp, p(0), p(1), p(2),
                                q(0), q(1), q(2), q(3));
                    if (!viz.empty() && tracked % 30 == 0) {
                        char name[64];
                        snprintf(name, sizeof name, "/%05ld.jpg", viz_n++);
                        cv::imwrite(viz + name, app->get_historical_viz_image());
                    }
                }
            }
            if (out && app->initialized() && fast.t >= 0) out->send(r.t, fast.R, fast.sent_p(), fast.sent_v()), sent++;

            if (m.timestamp >= report_at) {
                report_at = m.timestamp + 1.0;
                if (accel_n == 1000) {
                    fprintf(stderr, "accel at rest? mean %.3f %.3f %.3f m/s^2 (|a| %.3f) over the first second\n",
                            accel_sum[0] / 1000, accel_sum[1] / 1000, accel_sum[2] / 1000,
                            std::sqrt(accel_sum[0] * accel_sum[0] + accel_sum[1] * accel_sum[1] + accel_sum[2] * accel_sum[2]) / 1000);
                    accel_n++;
                }
                auto st = app->get_state();
                if (app->initialized()) {
                    Eigen::Vector3d p = st->_imu->pos();
                    auto k = st->_cam_intrinsics.at(0)->value();
                    fprintf(stderr, "%6.1f s  pos %+.3f %+.3f %+.3f m (%.2f m from start, %.2f m path)  "
                                    "track %.1f ms (max %.1f)  decode %.1f ms  dt %+.1f ms  f %.1f %.1f c %.1f %.1f\n",
                            m.timestamp, p(0), p(1), p(2), (p - start_p).norm(), path_len,
                            tracked ? track_ms / tracked : 0, track_max, frames_decoded ? decode_ms / frames_decoded : 0,
                            dt * 1000, k(0), k(1), k(2), k(3));
                } else {
                    fprintf(stderr, "%6.1f s  initialising: %ld IMU, %ld frames in, %ld decoded, %ld tracked\n",
                            m.timestamp, imu_n, frames_in, frames_decoded, tracked);
                }
                if (live) fprintf(stderr, "         behind the glasses by up to %.1f ms\n", behind_max / 1e6);
                if (out && sent) fprintf(stderr, "         udp: %ld poses sent\n", sent);
                sent = 0;
                track_ms = track_max = 0, tracked = 0, decode_ms = 0, frames_decoded = 0, behind_max = 0;
            }
        } else if (r.kind == KIND_FRAME && r.payload.size() > 12) {
            frames_in++;
            double t0 = now_ms();
            decoded.clear();
            dec.decode(r.payload.data() + 12, r.payload.size() - 12, r.t, decoded);
            for (auto &[stamp, grey] : decoded) {
                if (grey.size() != und.map1.size()) {
                    fprintf(stderr, "a %dx%d frame, but the config is for %dx%d; run make_config.py --frame\n", grey.cols,
                            grey.rows, und.map1.cols, und.map1.rows);
                    return 1;
                }
                frames_decoded++;
                double t = secs(stamp, base);
                // track_frequency is applied by OpenVINS's ROS node, not its library: every frame of the
                // Eye's 60 would make the window of clones 0.18 s, too short a baseline to triangulate
                // from, and MSCKF would update with no features at all (seen 2026-11-30).
                if (t - last_kept < 0.95 / params.track_frequency) continue;
                // In time order: decoding keeps it, but a frame can't go behind the IMU already fed.
                if (t <= 0 || (!queue.empty() && t <= queue.back().timestamp)) continue;
                ov_core::CameraData c;
                c.timestamp = t;
                c.sensor_ids.push_back(0);
                cv::Mat flat;
                cv::remap(grey, flat, und.map1, und.map2, cv::INTER_LINEAR);
                c.images.push_back(flat);
                c.masks.push_back(und.mask);
                queue.push_back(c);
                last_kept = t;
            }
            decode_ms += now_ms() - t0;
        }
    }
    if (poses) fclose(poses);
    if (in != stdin) fclose(in);
    if (was_init) {
        Eigen::Vector3d p = app->get_state()->_imu->pos();
        fprintf(stderr, "end: %.2f m from start, %.2f m of path\n", (p - start_p).norm(), path_len);
    } else {
        fprintf(stderr, "end: never initialised\n");
    }
    return 0;
}
