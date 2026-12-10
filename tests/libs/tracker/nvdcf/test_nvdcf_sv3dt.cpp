// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Single-view 3D tracking (SV3DT) contract tests for libnvds_nvdcf.
//
// Contract sources (not the implementation):
//  - includes/nvdstracker.h: NvMOT_Init/Process/DeInit, ptImgFeet/ptWorldFeet.
//  - Gst-nvtracker low-level config: StateEstimator.stateEstimatorType 3 needs
//    ObjectModelProjection; cameraModelFilepath is a list with one camera model
//    per stream, ordered by stream index; camera model = projectionMatrix_3x4
//    (row-major) + modelInfo height/radius of a cylinder.
//  - deepstream-tracker-3d README: TargetManagement.outputTerminatedTracks
//    writes "<terminatedTrackFilename><stream>.txt" with rows
//    frame(from 1),id,left,top,width,height,conf,footWorldX,footWorldY,blank,
//    class,state,visibility,footImageX,footImageY,hull points relative to the
//    bbox center ("x|y|x|y...").
//  - Multi-view fusion (maxPeerToPredDistance4Fusion): confirmed people of two
//    cameras whose ground-plane feet lie within that distance share one id.
//  - src/libs/tracker/nvdcf/sv3dt.h: /opt/nvidia/deepstream/deepstream and
//    /workspace camera paths follow MAINSTREAM_SAMPLE_ROOT / MAINSTREAM_WORKSPACE.
//
// The cameras below are affine: u = X + cu, v = Y - Z + 200. A box whose foot
// (bottom center) is (u, v) therefore stands on world (u - cu, v - 200), and
// its cylinder of radius r and height H spans [-r, r] horizontally around the
// foot and [v - H - r, v + r] vertically in the image.
#include "nvdstracker.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static std::string g_dir;

static std::string path_of(const std::string &name)
{
    return g_dir + "/" + name;
}

static void write_file(const std::string &path, const std::string &text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
}

static bool exists(const std::string &path)
{
    return access(path.c_str(), F_OK) == 0;
}

static std::string read_file(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

/* projectionMatrix_3x4 for u = X + cu, v = Y - Z + 200, w = 1. */
static std::string camera_yaml(double cu, double height, double radius, int entries = 12,
                               const char *first = nullptr)
{
    const double p[12] = {1, 0, 0, cu, 0, 1, -1, 200, 0, 0, 0, 1};
    std::ostringstream s;
    s << "%YAML:1.0\n# test camera\nprojectionMatrix_3x4:\n";
    for (int i = 0; i < entries; i++) {
        if (i == 0 && first)
            s << "  - " << first << "\n";
        else
            s << "  - " << p[i] << "\n";
    }
    s << "\n# cylinder\nmodelInfo:\n  height: " << height << "\n  radius: " << radius << "\n";
    return s.str();
}

struct Tracker {
    NvMOTContextHandle ctx = nullptr;
    NvMOTStatus status = NvMOTStatus_Error;
    explicit Tracker(const std::string &cfg_path)
    {
        NvMOTConfig cfg{};
        cfg.computeConfig = NVMOTCOMP_CPU;
        cfg.maxStreams = 4;
        cfg.customConfigFilePath = const_cast<char *>(cfg_path.c_str());
        cfg.customConfigFilePathSize = (uint16_t)(cfg_path.size() + 1);
        NvMOTConfigResponse resp{};
        status = NvMOT_Init(&cfg, &ctx, &resp);
    }
    ~Tracker()
    {
        if (ctx)
            NvMOT_DeInit(ctx);
    }
    void close()
    {
        if (ctx)
            NvMOT_DeInit(ctx);
        ctx = nullptr;
    }
};

static NvMOTStatus init_status(const std::string &cfg_text)
{
    const std::string cfg = path_of("probe.yml");
    write_file(cfg, cfg_text);
    Tracker t(cfg);
    return t.status;
}

struct Det {
    NvMOTClassId cls;
    NvMOTRect r;
};

/* One batch: frames[i] belongs to stream sid[i]. */
struct Step {
    std::vector<std::vector<NvMOTObjToTrack>> dets;
    std::vector<NvMOTFrame> frames;
    std::vector<NvMOTTrackedObjList> lists;
    std::vector<std::vector<NvMOTTrackedObj>> objs;
    NvMOTTrackedObjBatch batch{};
    /* Optional RGBA frame shared by every stream of the batch. */
    std::vector<uint8_t> px;
    NvBufSurfaceParams surface{};
    NvBufSurfaceParams *slot = nullptr;

    void attach_rgba(uint32_t w, uint32_t h)
    {
        px.assign((size_t)w * h * 4u, 90);
        surface = {};
        surface.width = w;
        surface.height = h;
        surface.pitch = w * 4u;
        surface.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        surface.dataPtr = px.data();
        surface.dataSize = (uint32_t)px.size();
        slot = &surface;
    }

    NvMOTStatus run(NvMOTContextHandle ctx, NvMOTFrameNum fn,
                    const std::vector<std::pair<NvMOTStreamId, std::vector<Det>>> &in)
    {
        dets.assign(in.size(), {});
        frames.assign(in.size(), {});
        lists.assign(in.size(), {});
        objs.assign(in.size(), std::vector<NvMOTTrackedObj>(16));
        for (size_t i = 0; i < in.size(); i++) {
            for (const Det &d : in[i].second) {
                NvMOTObjToTrack o{};
                o.classId = d.cls;
                o.bbox = d.r;
                o.confidence = 0.9f;
                o.doTracking = true;
                dets[i].push_back(o);
            }
            NvMOTFrame &f = frames[i];
            f.streamID = in[i].first;
            f.frameNum = fn;
            f.doTracking = true;
            f.srcFrameWidth = 640;
            f.srcFrameHeight = 480;
            f.objectsIn.list = dets[i].empty() ? nullptr : dets[i].data();
            f.objectsIn.numFilled = (uint32_t)dets[i].size();
            f.objectsIn.numAllocated = (uint32_t)dets[i].size();
            f.objectsIn.detectionDone = true;
            if (slot) {
                f.numBuffers = 1;
                f.bufferList = &slot;
            }
            lists[i].list = objs[i].data();
            lists[i].numAllocated = (uint32_t)objs[i].size();
        }
        batch.list = lists.data();
        batch.numAllocated = (uint32_t)lists.size();
        batch.numFilled = (uint32_t)lists.size();
        NvMOTProcessParams pp{(uint32_t)frames.size(), frames.data()};
        return NvMOT_Process(ctx, &pp, &batch);
    }

    /* Tracked object associated with detection d of frame i, or nullptr. */
    const NvMOTTrackedObj *of(size_t i, size_t d) const
    {
        for (uint32_t k = 0; k < lists[i].numFilled; k++)
            if (lists[i].list[k].associatedObjectIn == &dets[i][d])
                return &lists[i].list[k];
        return nullptr;
    }
};

struct DumpRow {
    unsigned frame = 0;
    unsigned long long id = 0;
    double x = 0, y = 0, w = 0, h = 0, conf = 0, wx = 0, wy = 0;
    int blank = 0, cls = 0, state = 0;
    double vis = 0, fx = 0, fy = 0;
    std::vector<int> hull;
};

static std::vector<DumpRow> read_dump(const std::string &path)
{
    std::vector<DumpRow> rows;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty())
            continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ','))
            f.push_back(cell);
        if (f.size() < 16)
            continue;
        DumpRow r;
        r.frame = (unsigned)std::stoul(f[0]);
        r.id = std::stoull(f[1]);
        r.x = std::stod(f[2]);
        r.y = std::stod(f[3]);
        r.w = std::stod(f[4]);
        r.h = std::stod(f[5]);
        r.conf = std::stod(f[6]);
        r.wx = std::stod(f[7]);
        r.wy = std::stod(f[8]);
        r.blank = std::stoi(f[9]);
        r.cls = std::stoi(f[10]);
        r.state = std::stoi(f[11]);
        r.vis = std::stod(f[12]);
        r.fx = std::stod(f[13]);
        r.fy = std::stod(f[14]);
        std::stringstream hs(f[15]);
        while (std::getline(hs, cell, '|'))
            r.hull.push_back(std::stoi(cell));
        rows.push_back(r);
    }
    return rows;
}

static bool near(double a, double b, double tol = 0.01)
{
    return std::fabs(a - b) <= tol;
}

/* Hull points of a radius-r, height-H cylinder whose foot is dy below the box
 * center: x spans [-r, r], y spans [dy - H - r, dy + r]. */
static bool hull_is_cylinder(const std::vector<int> &hull, int r, int H, int dy)
{
    if (hull.size() < 6 || hull.size() % 2)
        return false;
    int minx = 1 << 20, maxx = -(1 << 20), miny = 1 << 20, maxy = -(1 << 20);
    for (size_t i = 0; i < hull.size(); i += 2) {
        minx = std::min(minx, hull[i]);
        maxx = std::max(maxx, hull[i]);
        miny = std::min(miny, hull[i + 1]);
        maxy = std::max(maxy, hull[i + 1]);
    }
    return minx == -r && maxx == r && miny == dy - H - r && maxy == dy + r;
}

static std::string base_3d_config(const std::string &extra_target, const std::string &extra_proj,
                                  const std::vector<std::string> &cams)
{
    std::string s = "%YAML:1.0\n"
                    "BaseConfig:\n"
                    "  minDetectorConfidence: 0\n"
                    "TargetManagement:\n"
                    "  probationAge: 1\n"
                    "  maxShadowTrackingAge: 30\n" +
                    extra_target +
                    "StateEstimator:\n"
                    "  stateEstimatorType: 3    # the type of state estimator, 3D=3\n"
                    "ObjectModelProjection:\n"
                    "  cameraModelFilepath: # camera calibration file for each stream\n";
    for (const std::string &c : cams)
        s += "  - " + c + "\n";
    s += extra_proj;
    return s;
}

/* A single person per camera, three frames. Stream 1 has its own camera:
 * the dump of stream 1 must place the foot with camera 1, not camera 0. */
static void dump_rows_follow_each_stream_camera()
{
    write_file(path_of("camA.yml"), camera_yaml(100, 100, 10));
    write_file(path_of("camB.yml"), camera_yaml(300, 100, 10));
    const std::string prefix = path_of("dump_");
    const std::string cfg = path_of("single.yml");
    /* The pinned sample keys (VPI/CUDA selections, output flags, ReID/pose
     * tuning) must be accepted alongside the open camera model. */
    write_file(cfg, base_3d_config("  outputTerminatedTracks: 1 # save terminated tracklets\n"
                                   "  terminatedTrackFilename: \"" +
                                       prefix + "\"\n",
                                   "  outputVisibility: 1\n"
                                   "  outputFootLocation: 1\n"
                                   "  outputConvexHull: 0\n"
                                   "  minPoseConfidence: 0.925\n"
                                   "VisualTracker:\n"
                                   "  visualTrackerType: 2\n"
                                   "  vpiBackend4DcfTracker: 1\n"
                                   "ReID:\n"
                                   "  reidType: 0\n"
                                   "  reidExtractionInterval: 0\n"
                                   "PoseEstimator:\n"
                                   "  poseEstimatorType: 0\n"
                                   "  useVPICropScaler: 1\n",
                                   {path_of("camA.yml"), "\"" + path_of("camB.yml") + "\""}));
    Tracker t(cfg);
    CHECK(t.status == NvMOTStatus_OK && t.ctx, "3D config with two camera models initializes");
    if (!t.ctx)
        return;
    /* Foot (160, 220) on camera A and (360, 220) on camera B: world (60, 20). */
    const NvMOTRect a{140.f, 100.f, 40.f, 120.f};
    const NvMOTRect b{340.f, 100.f, 40.f, 120.f};
    Step s;
    for (NvMOTFrameNum fn = 0; fn < 3; fn++)
        CHECK(s.run(t.ctx, fn, {{0, {{0, a}}}, {1, {{0, b}}}}) == NvMOTStatus_OK, "process");
    const NvMOTTrackedObj *o = s.of(0, 0);
    CHECK(o != nullptr, "person tracked on stream 0");
    t.close();

    std::vector<DumpRow> r0 = read_dump(prefix + "0.txt");
    std::vector<DumpRow> r1 = read_dump(prefix + "1.txt");
    CHECK(r0.size() == 3, "stream 0 dump has one row per frame");
    CHECK(r1.size() == 3, "stream 1 dump has one row per frame");
    for (size_t i = 0; i < r0.size(); i++) {
        const DumpRow &r = r0[i];
        CHECK(r.frame == i + 1, "frame number starts from 1");
        CHECK(r.id == r0[0].id, "one id across frames");
        CHECK(near(r.x, 140) && near(r.y, 100) && near(r.w, 40) && near(r.h, 120), "bbox");
        CHECK(near(r.conf, 0.9, 1e-3), "confidence of the detection");
        CHECK(near(r.wx, 60) && near(r.wy, 20), "camera 0 foot world position");
        CHECK(r.blank == -1, "blank column");
        CHECK(r.cls == 0, "class id column");
        CHECK(near(r.vis, 1.0, 1e-3), "a lone person is fully visible");
        CHECK(near(r.fx, 160) && near(r.fy, 220), "foot image position is the bottom center");
        CHECK(hull_is_cylinder(r.hull, 10, 100, 60), "convex hull of the projected cylinder");
    }
    for (size_t i = 0; i < r1.size(); i++) {
        const DumpRow &r = r1[i];
        CHECK(r.frame == i + 1, "stream 1 frame number");
        CHECK(near(r.fx, 360) && near(r.fy, 220), "stream 1 foot image position");
        CHECK(near(r.wx, 60) && near(r.wy, 20), "stream 1 foot uses camera 1 (one per stream)");
        CHECK(hull_is_cylinder(r.hull, 10, 100, 60), "stream 1 convex hull");
    }
}

/* Two overlapping people occlude each other; a lone person does not. */
static void visibility_follows_occlusion()
{
    write_file(path_of("camA.yml"), camera_yaml(100, 100, 10));
    const std::string prefix = path_of("vis_");
    const std::string cfg = path_of("vis.yml");
    /* Written with CRLF line endings and a YAML document marker. */
    std::string text = "---\n" + base_3d_config("  outputTerminatedTracks: 1\n"
                                                "  terminatedTrackFilename: " +
                                                    prefix + "   \n",
                                                "", {path_of("camA.yml")});
    std::string crlf;
    for (char ch : text)
        crlf += ch == '\n' ? std::string("\r\n") : std::string(1, ch);
    write_file(cfg, crlf);
    Tracker t(cfg);
    CHECK(t.ctx != nullptr, "CRLF visibility config");
    if (!t.ctx)
        return;
    Step s;
    s.attach_rgba(640, 480);
    CHECK(s.run(t.ctx, 0, {{0, {}}}) == NvMOTStatus_OK, "empty first frame");
    /* IoU 1/3 between the two people; the car (class 2) does not occlude. */
    CHECK(s.run(t.ctx, 1,
                {{0,
                  {{0, {140.f, 100.f, 40.f, 120.f}},
                   {0, {160.f, 100.f, 40.f, 120.f}},
                   {2, {150.f, 100.f, 40.f, 120.f}}}}}) == NvMOTStatus_OK,
          "process overlap");
    t.close();
    std::vector<DumpRow> rows = read_dump(prefix + "0.txt");
    CHECK(rows.size() == 2, "only the two people are in the 3D dump");
    for (const DumpRow &r : rows) {
        CHECK(r.frame == 2, "second frame is frame 2");
        CHECK(r.vis < 0.99 && r.vis > 0.0, "occluded person has visibility below 1");
        CHECK(near(r.vis, 2.0 / 3.0, 1e-3), "visibility is the unoccluded share");
    }
}

/* Feet of confirmed people within maxPeerToPredDistance4Fusion share one id. */
static void multi_view_fusion()
{
    write_file(path_of("camA.yml"), camera_yaml(100, 100, 10));
    write_file(path_of("camB.yml"), camera_yaml(300, 100, 10));
    const std::string cfg = path_of("fusion.yml");
    write_file(cfg, base_3d_config("", "  maxPeerToPredDistance4Fusion: 15\n",
                                   {path_of("camA.yml"), path_of("camB.yml")}));
    Tracker t(cfg);
    CHECK(t.ctx != nullptr, "fusion config");
    if (!t.ctx)
        return;
    /* P stands on world (60, 20) in both views, Q on (200, 20) in view 0 only.
     * View 1 has a car (class 2) on Q's spot: other classes never fuse. */
    const NvMOTRect p0{140.f, 100.f, 40.f, 120.f};
    const NvMOTRect q0{280.f, 100.f, 40.f, 120.f};
    const NvMOTRect p1{340.f, 100.f, 40.f, 120.f};
    const NvMOTRect car1{480.f, 100.f, 40.f, 120.f};
    uint64_t pid = 0, qid = 0;
    for (NvMOTFrameNum fn = 0; fn < 3; fn++) {
        Step s;
        CHECK(s.run(t.ctx, fn, {{0, {{0, p0}, {0, q0}}}, {1, {{0, p1}, {2, car1}}}}) ==
                  NvMOTStatus_OK,
              "process fusion");
        const NvMOTTrackedObj *a = s.of(0, 0);
        const NvMOTTrackedObj *q = s.of(0, 1);
        const NvMOTTrackedObj *b = s.of(1, 0);
        const NvMOTTrackedObj *car = s.of(1, 1);
        CHECK(a && q && b && car, "all four targets tracked");
        if (!a || !q || !b || !car)
            return;
        CHECK(a->trackingId == b->trackingId, "same person in two views shares one id");
        CHECK(q->trackingId != a->trackingId, "a person 140 units away keeps a separate id");
        CHECK(car->trackingId != q->trackingId, "a car on the person's spot is not fused");
        CHECK(near(a->ptWorldFeet[0], 60) && near(a->ptWorldFeet[1], 20), "view 0 world foot");
        CHECK(near(b->ptWorldFeet[0], 60) && near(b->ptWorldFeet[1], 20), "view 1 world foot");
        CHECK(near(a->ptImgFeet[0], 160) && near(a->ptImgFeet[1], 220), "view 0 image foot");
        CHECK(near(b->ptImgFeet[0], 360) && near(b->ptImgFeet[1], 220), "view 1 image foot");
        if (fn == 0) {
            pid = a->trackingId;
            qid = q->trackingId;
        }
        CHECK(a->trackingId == pid && q->trackingId == qid, "fused ids stay stable");
    }

    /* A second person R enters view 1 100 units from P (own id), then walks
     * onto P's spot. Once fused, P and R report one id, and it is an id
     * already reported: fusion does not mint a third id. */
    uint64_t rid = 0;
    float ry = 200.f; /* foot v = ry + 120, world Y = ry - 80; P is at Y 20 */
    bool merged = false;
    for (NvMOTFrameNum fn = 3; fn < 40 && !merged; fn++, ry -= 4.f) {
        Step s;
        const NvMOTRect r1{340.f, ry, 40.f, 120.f};
        CHECK(s.run(t.ctx, fn, {{0, {{0, p0}, {0, q0}}}, {1, {{0, p1}, {0, r1}}}}) ==
                  NvMOTStatus_OK,
              "process merge");
        const NvMOTTrackedObj *a = s.of(0, 0);
        const NvMOTTrackedObj *r = s.of(1, 1);
        CHECK(a && r, "P and R tracked");
        if (!a || !r)
            return;
        if (fn == 3) {
            rid = r->trackingId;
            CHECK(rid != pid && rid != qid, "new far person gets its own id");
        }
        if (ry <= 112.f) {
            CHECK(r->trackingId == a->trackingId, "people on one spot share one id");
            CHECK(r->trackingId == pid || r->trackingId == rid, "merged id is a reported id");
            merged = true;
        }
    }
    CHECK(merged, "R reached P's spot");
}

/* With probationAge 2 a new target is tentative: it is not fused yet, so two
 * views report different ids for it on the first frame. */
static void tentative_targets_are_not_fused()
{
    write_file(path_of("camA.yml"), camera_yaml(100, 100, 10));
    write_file(path_of("camB.yml"), camera_yaml(300, 100, 10));
    const std::string cfg = path_of("tentative.yml");
    std::string text = base_3d_config("", "  maxPeerToPredDistance4Fusion: 15\n",
                                      {path_of("camA.yml"), path_of("camB.yml")});
    text.replace(text.find("probationAge: 1"), 15, "probationAge: 2");
    write_file(cfg, text);
    Tracker t(cfg);
    CHECK(t.ctx != nullptr, "tentative config");
    if (!t.ctx)
        return;
    Step s;
    CHECK(s.run(t.ctx, 0,
                {{0, {{0, {140.f, 100.f, 40.f, 120.f}}}},
                 {1, {{0, {340.f, 100.f, 40.f, 120.f}}}}}) == NvMOTStatus_OK,
          "process tentative");
    const NvMOTTrackedObj *a = s.of(0, 0);
    const NvMOTTrackedObj *b = s.of(1, 0);
    CHECK(a && b, "tentative targets are reported");
    if (a && b)
        CHECK(a->trackingId != b->trackingId && a->trackingId && b->trackingId,
              "tentative targets keep per-view ids");
}

/* A camera whose ground-plane mapping is singular cannot place feet: no 3D
 * rows and no world feet, but tracking continues. */
static void singular_camera_places_no_feet()
{
    std::string cam = "projectionMatrix_3x4:\n";
    const double p[12] = {0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (double v : p)
        cam += "  - " + std::to_string(v) + "\n";
    cam += "modelInfo:\n  height: 100\n  radius: 10\n";
    write_file(path_of("flat.yml"), cam);
    const std::string prefix = path_of("flat_");
    const std::string cfg = path_of("flat_cfg.yml");
    write_file(cfg, base_3d_config("  outputTerminatedTracks: 1\n"
                                   "  terminatedTrackFilename: " +
                                       prefix + "\n",
                                   "  maxPeerToPredDistance4Fusion: 15\n", {path_of("flat.yml")}));
    Tracker t(cfg);
    CHECK(t.ctx != nullptr, "singular camera still loads");
    if (!t.ctx)
        return;
    Step s;
    CHECK(s.run(t.ctx, 0, {{0, {{0, {140.f, 100.f, 40.f, 120.f}}}}}) == NvMOTStatus_OK,
          "process singular");
    const NvMOTTrackedObj *a = s.of(0, 0);
    CHECK(a != nullptr, "target still tracked");
    t.close();
    CHECK(read_dump(prefix + "0.txt").empty(), "no 3D rows without a ground mapping");
}

/* outputTerminatedTracks 0 writes nothing; an unwritable prefix is not fatal;
 * TRACKER_3D_SV3DT_STATUS reports the open backend and model run counts. */
static void dump_switch_and_status()
{
    write_file(path_of("camA.yml"), camera_yaml(100, 100, 10));
    const std::string prefix = path_of("off_");
    const std::string cfg = path_of("off.yml");
    write_file(cfg, base_3d_config("  outputTerminatedTracks: 0\n"
                                   "  terminatedTrackFilename: " +
                                       prefix + "\n",
                                   "", {path_of("camA.yml")}));
    {
        Tracker t(cfg);
        CHECK(t.ctx != nullptr, "dump-off config");
        Step s;
        if (t.ctx)
            s.run(t.ctx, 0, {{0, {{0, {140.f, 100.f, 40.f, 120.f}}}}});
        const std::string status = path_of("status.json");
        setenv("TRACKER_3D_SV3DT_STATUS", status.c_str(), 1);
        t.close();
        unsetenv("TRACKER_3D_SV3DT_STATUS");
        CHECK(!exists(prefix + "0.txt"), "outputTerminatedTracks 0 writes no dump");
        const std::string js = read_file(status);
        CHECK(js.find("\"pose_runs\":0") != std::string::npos &&
                  js.find("\"reid_runs\":0") != std::string::npos,
              "status reports zero pose and ReID runs without models");
    }
    const std::string bad = path_of("bad.yml");
    write_file(bad, base_3d_config("  outputTerminatedTracks: 1\n"
                                   "  terminatedTrackFilename: " +
                                       path_of("no/such/dir/x_") + "\n",
                                   "", {path_of("camA.yml")}));
    Tracker t(bad);
    CHECK(t.ctx != nullptr, "unwritable dump prefix still initializes");
    Step s;
    if (t.ctx)
        CHECK(s.run(t.ctx, 0, {{0, {{0, {140.f, 100.f, 40.f, 120.f}}}}}) == NvMOTStatus_OK,
              "process with unwritable dump");
    t.close();
    CHECK(!exists(path_of("no/such/dir/x_0.txt")), "nothing written to a missing directory");
}

/* Closed sample paths follow MAINSTREAM_SAMPLE_ROOT and MAINSTREAM_WORKSPACE. */
static void sample_paths_follow_env()
{
    const std::string root = path_of("root");
    mkdir(root.c_str(), 0700);
    mkdir((root + "/cfg").c_str(), 0700);
    write_file(root + "/cfg/cam.yml", camera_yaml(100, 100, 10));
    setenv("MAINSTREAM_SAMPLE_ROOT", (root + "//").c_str(), 1);
    CHECK(init_status(base_3d_config("", "", {"/opt/nvidia/deepstream/deepstream/cfg/cam.yml"})) ==
              NvMOTStatus_OK,
          "sample-root camera path loads");
    CHECK(init_status(base_3d_config(
              "", "", {"/opt/nvidia/deepstream/deepstream-x/cfg/cam.yml"})) == NvMOTStatus_Error,
          "only the exact sample directory is rewritten");
    unsetenv("MAINSTREAM_SAMPLE_ROOT");
    CHECK(init_status(base_3d_config("", "", {"/opt/nvidia/deepstream/deepstream/cfg/cam.yml"})) ==
              NvMOTStatus_Error,
          "without MAINSTREAM_SAMPLE_ROOT the closed path is not invented");
    setenv("MAINSTREAM_WORKSPACE", root.c_str(), 1);
    CHECK(init_status(base_3d_config("", "", {"/workspace/cfg/cam.yml"})) == NvMOTStatus_OK,
          "workspace camera path loads");
    unsetenv("MAINSTREAM_WORKSPACE");
}

/* stateEstimatorType 3 needs a loadable camera model per stream and a model
 * that matches its engine; other estimators ignore the projection section. */
static void open_failures()
{
    write_file(path_of("camA.yml"), camera_yaml(100, 100, 10));
    write_file(path_of("cam11.yml"), camera_yaml(100, 100, 10, 11));
    write_file(path_of("camnan.yml"), camera_yaml(100, 100, 10, 12, "nan"));
    write_file(path_of("camr0.yml"), camera_yaml(100, 100, 0));
    CHECK(init_status(base_3d_config("", "", {})) == NvMOTStatus_Error,
          "3D estimator without a camera model fails");
    CHECK(init_status(base_3d_config("", "", {path_of("missing.yml")})) == NvMOTStatus_Error,
          "missing camera model fails");
    CHECK(init_status(base_3d_config("", "", {path_of("cam11.yml")})) == NvMOTStatus_Error,
          "a 3x4 matrix needs 12 entries");
    CHECK(init_status(base_3d_config("", "", {path_of("camnan.yml")})) == NvMOTStatus_Error,
          "non-finite projection entry fails");
    CHECK(init_status(base_3d_config("", "", {path_of("camr0.yml")})) == NvMOTStatus_Error,
          "cylinder radius must be positive");
    CHECK(init_status(base_3d_config("", "", {path_of("camA.yml"), path_of("missing.yml")})) ==
              NvMOTStatus_Error,
          "every listed camera model must load");
    CHECK(init_status("StateEstimator:\n  stateEstimatorType: 2\n"
                      "ObjectModelProjection:\n  cameraModelFilepath:\n  - " +
                      path_of("missing.yml") + "\n") == NvMOTStatus_OK,
          "2D estimator ignores the projection section");

    /* Pose / ReID models: the engine must be the open model, and it must build. */
    write_file(path_of("pose.onnx"), "not an onnx graph");
    write_file(path_of("other.engine"), "different bytes");
    const std::string cams = path_of("camA.yml");
    CHECK(init_status(
              base_3d_config("", "", {cams}) +
              "PoseEstimator:\n  poseEstimatorType: 1\n  onnxFile: " + path_of("absent.onnx") +
              "\n  modelEngineFile: " + path_of("absent.onnx") + "\n") == NvMOTStatus_Error,
          "missing pose ONNX fails");
    CHECK(
        init_status(base_3d_config("", "", {cams}) +
                    "PoseEstimator:\n  poseEstimatorType: 1\n  onnxFile: " + path_of("pose.onnx") +
                    "\n  modelEngineFile: " + path_of("other.engine") + "\n") == NvMOTStatus_Error,
        "pose engine that is not the open ONNX fails");
    CHECK(
        init_status(base_3d_config("", "", {cams}) +
                    "PoseEstimator:\n  poseEstimatorType: 1\n  onnxFile: " + path_of("pose.onnx") +
                    "\n  modelEngineFile: " + path_of("pose.onnx") + "\n") == NvMOTStatus_Error,
        "pose ONNX that does not build fails");
    CHECK(init_status(base_3d_config("", "", {cams}) + "ReID:\n  reidType: 2\n  tltEncodedModel: " +
                      path_of("pose.onnx") + "\n  modelEngineFile: " + path_of("other.engine") +
                      "\n") == NvMOTStatus_Error,
          "ReID engine that is not the open model fails");
    CHECK(init_status(base_3d_config("", "", {cams}) +
                      "ReID:\n  reidType: 2\n  tltEncodedModel: " + path_of("pose.onnx") +
                      "\n  modelEngineFile: " + path_of("pose.onnx") + "\n") == NvMOTStatus_Error,
          "ReID model that does not build fails");
}

int main()
{
    char tmpl[] = "/tmp/nvdcf_sv3dt_XXXXXX";
    const char *dir = mkdtemp(tmpl);
    if (!dir) {
        fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    g_dir = dir;
    unsetenv("MAINSTREAM_SAMPLE_ROOT");
    unsetenv("MAINSTREAM_WORKSPACE");
    unsetenv("TRACKER_3D_SV3DT_STATUS");

    dump_rows_follow_each_stream_camera();
    visibility_follows_occlusion();
    multi_view_fusion();
    tentative_targets_are_not_fused();
    singular_camera_places_no_feet();
    dump_switch_and_status();
    sample_paths_follow_env();
    open_failures();

    std::string rm = "rm -rf '" + g_dir + "'";
    if (std::system(rm.c_str()) != 0)
        fprintf(stderr, "warning: could not remove %s\n", g_dir.c_str());
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_nvdcf_sv3dt: all checks passed\n");
    return 0;
}
