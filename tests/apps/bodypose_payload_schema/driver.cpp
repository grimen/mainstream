// SPDX-License-Identifier: Apache-2.0
// Drives the linked bodypose payload object. Pose bytes use the open
// NvDsJoint layout for the public path, and the payload file's private
// confidence-first layout for the extMsg path. This file does not define
// NvDsJoint.

#include "deepstream_schema.h"

#include <json-glib/json-glib.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include <time.h>
#include <unistd.h>

namespace {

struct PayloadJointBytes {
  double confidence;
  double x;
  double y;
  double z;
};

struct PayloadJointsBytes {
  int pose_type;
  int num_joints;
  PayloadJointBytes *joints;
};

struct PayloadPersonPoseBytes {
  int num_poses;
  PayloadJointsBytes *poses;
};

static_assert(sizeof(PayloadJointBytes) == 4 * sizeof(double),
    "private pose joint layout");
static_assert(sizeof(NvDsJoint) == 4 * sizeof(float), "public pose joint layout");

std::string need(int &i, int argc, char **argv, const char *flag) {
  if (i + 1 >= argc) {
    std::cerr << "USAGE missing value for " << flag << "\n";
    std::exit(1);
  }
  return argv[++i];
}

void fill_priv(NvDsPayloadPriv &priv, const std::string &source) {
  NvDsPlaceObject place;
  place.id = "place0";
  place.name = "lab";
  place.type = "room";
  place.location[0] = place.location[1] = place.location[2] = 0;
  place.coordinate[0] = place.coordinate[1] = place.coordinate[2] = 0;
  priv.placeObj[0] = place;

  NvDsSensorObject sensor;
  sensor.id = source;
  sensor.type = "camera";
  sensor.desc = "bodypose";
  sensor.location[0] = sensor.location[1] = sensor.location[2] = 0;
  sensor.coordinate[0] = sensor.coordinate[1] = sensor.coordinate[2] = 0;
  priv.sensorObj[0] = sensor;

  NvDsAnalyticsObject analytics;
  analytics.id = "pose";
  analytics.desc = "bodypose";
  analytics.source = "mainstream";
  analytics.version = "1";
  priv.analyticsObj[0] = analytics;
}

}  // namespace

int main(int argc, char **argv) {
  std::string mode = "public";
  int frame = 7;
  std::string source = "cam0";
  unsigned long long tracking = 7;
  std::string object_id = "person";
  int pose_type = 2;
  int count = -1;
  int nan_at = -1;
  int zero_at = -1;
  std::string nonce;
  bool eos = true;
  std::string bus = "eos";
  std::string backend = "payload-schema";
  std::string device;
  std::string out_dir;
  std::vector<std::string> artifacts;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--mode") mode = need(i, argc, argv, arg.c_str());
    else if (arg == "--frame") frame = std::stoi(need(i, argc, argv, arg.c_str()));
    else if (arg == "--source") source = need(i, argc, argv, arg.c_str());
    else if (arg == "--tracking") tracking = std::stoull(need(i, argc, argv, arg.c_str()));
    else if (arg == "--object-id") object_id = need(i, argc, argv, arg.c_str());
    else if (arg == "--pose-type") pose_type = std::stoi(need(i, argc, argv, arg.c_str()));
    else if (arg == "--count") count = std::stoi(need(i, argc, argv, arg.c_str()));
    else if (arg == "--nan-at") nan_at = std::stoi(need(i, argc, argv, arg.c_str()));
    else if (arg == "--zero-at") zero_at = std::stoi(need(i, argc, argv, arg.c_str()));
    else if (arg == "--nonce") nonce = need(i, argc, argv, arg.c_str());
    else if (arg == "--eos") eos = std::stoi(need(i, argc, argv, arg.c_str())) != 0;
    else if (arg == "--bus") bus = need(i, argc, argv, arg.c_str());
    else if (arg == "--backend") backend = need(i, argc, argv, arg.c_str());
    else if (arg == "--device") device = need(i, argc, argv, arg.c_str());
    else if (arg == "--out-dir") out_dir = need(i, argc, argv, arg.c_str());
    else if (arg == "--artifact") artifacts.push_back(need(i, argc, argv, arg.c_str()));
    else {
      std::cerr << "USAGE unknown " << arg << "\n";
      return 1;
    }
  }
  if (nonce.empty() || out_dir.empty() || (mode != "public" && mode != "private")) {
    std::cerr << "USAGE --mode public|private --nonce ID --out-dir DIR\n";
    return 1;
  }
  if (count < 0)
    count = pose_type == 0 ? 18 : 34;

  NvDsPayloadPriv priv;
  fill_priv(priv, source);

  NvDsEventMsgMeta meta{};
  meta.type = NVDS_EVENT_ENTRY;
  meta.bbox.left = 10;
  meta.bbox.top = 20;
  meta.bbox.width = 30;
  meta.bbox.height = 40;
  meta.sensorId = 0;
  meta.moduleId = 0;
  meta.placeId = 0;
  meta.frameId = frame;
  meta.confidence = 0.9;
  meta.trackingId = tracking;
  meta.ts = g_strdup("2026-01-01T00:00:00.000Z");
  meta.objectId = g_strdup(object_id.c_str());
  meta.sensorStr = g_strdup(source.c_str());

  std::vector<NvDsJoint> public_joints;
  std::vector<PayloadJointBytes> private_joints;
  PayloadJointsBytes private_pose{};
  PayloadPersonPoseBytes private_ext{};
  if (mode == "public") {
    meta.objType = NVDS_OBJECT_TYPE_PERSON;
    public_joints.resize(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
      public_joints[static_cast<size_t>(i)].x = static_cast<float>(1 + i);
      public_joints[static_cast<size_t>(i)].y = static_cast<float>(2 + 2 * i);
      public_joints[static_cast<size_t>(i)].z = static_cast<float>(3 + 3 * i);
      public_joints[static_cast<size_t>(i)].confidence = 0.75f;
      if (i == nan_at)
        public_joints[static_cast<size_t>(i)].x = nanf("");
      if (i == zero_at)
        public_joints[static_cast<size_t>(i)].confidence = 0.f;
    }
    meta.pose.pose_type = pose_type;
    meta.pose.num_joints = count;
    meta.pose.joints = public_joints.empty() ? nullptr : public_joints.data();
  } else {
    meta.objType = static_cast<NvDsObjectType>(0x103);
    private_joints.resize(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
      private_joints[static_cast<size_t>(i)].confidence = 0.75;
      private_joints[static_cast<size_t>(i)].x = static_cast<double>(1 + i);
      private_joints[static_cast<size_t>(i)].y = static_cast<double>(2 + 2 * i);
      private_joints[static_cast<size_t>(i)].z = static_cast<double>(3 + 3 * i);
      if (i == nan_at)
        private_joints[static_cast<size_t>(i)].x = nan("");
      if (i == zero_at)
        private_joints[static_cast<size_t>(i)].confidence = 0;
    }
    private_pose.pose_type = pose_type;
    private_pose.num_joints = count;
    private_pose.joints = private_joints.empty() ? nullptr : private_joints.data();
    private_ext.num_poses = 1;
    private_ext.poses = &private_pose;
    meta.extMsg = &private_ext;
    meta.extMsgSize = sizeof(private_ext);
  }

  timespec started{};
  clock_gettime(CLOCK_REALTIME, &started);
  const uint64_t started_ns =
      static_cast<uint64_t>(started.tv_sec) * 1000000000ull +
      static_cast<uint64_t>(started.tv_nsec);
  setenv("MAINSTREAM_PAYLOAD_CAPTURE_DIR", out_dir.c_str(), 1);
  setenv("MAINSTREAM_PAYLOAD_RUN_ID", nonce.c_str(), 1);

  NvDsEvent event{};
  event.metadata = &meta;
  gchar *minimal = generate_event_message_minimal(&priv, &event, 1);
  gchar *full = minimal ? generate_event_message(&priv, &meta) : nullptr;
  if (!minimal || !full) {
    std::cerr << "GENERATOR_FAILED\n";
    g_free(minimal);
    g_free(full);
    g_free(meta.ts);
    g_free(meta.objectId);
    g_free(meta.sensorStr);
    return 2;
  }

  const std::string pid = std::to_string(static_cast<long>(getpid()));
  const std::string file_minimal = out_dir + "/" + nonce + "-" + pid + "-0.json";
  const std::string file_full = out_dir + "/" + nonce + "-" + pid + "-1.json";

  JsonObject *root = json_object_new();
  json_object_set_string_member(root, "kind", "bodypose-payload");
  json_object_set_string_member(root, "schema", mode.c_str());
  json_object_set_int_member(root, "pid", static_cast<int64_t>(getpid()));
  json_object_set_string_member(root, "nonce", nonce.c_str());
  json_object_set_string_member(root, "source_id", source.c_str());
  json_object_set_int_member(root, "frame_id", frame);
  json_object_set_int_member(root, "tracking_id", static_cast<int64_t>(tracking));
  json_object_set_string_member(root, "object_id", object_id.c_str());
  json_object_set_int_member(root, "pose_type", pose_type);
  json_object_set_int_member(root, "count", count);
  json_object_set_int_member(root, "started_ns", static_cast<int64_t>(started_ns));
  json_object_set_boolean_member(root, "eos", eos);
  json_object_set_string_member(root, "bus", bus.c_str());
  json_object_set_int_member(root, "process_exit", 0);
  json_object_set_string_member(root, "backend", backend.c_str());
  json_object_set_string_member(root, "device", device.c_str());
  json_object_set_string_member(root, "memory_minimal", minimal);
  json_object_set_string_member(root, "memory_full", full);
  json_object_set_string_member(root, "file_minimal", file_minimal.c_str());
  json_object_set_string_member(root, "file_full", file_full.c_str());

  JsonArray *command = json_array_new();
  for (int i = 0; i < argc; ++i)
    json_array_add_string_element(command, argv[i]);
  json_object_set_array_member(root, "command", command);

  JsonArray *artifact_arr = json_array_new();
  for (const std::string &path : artifacts)
    json_array_add_string_element(artifact_arr, path.c_str());
  json_object_set_array_member(root, "artifacts", artifact_arr);

  JsonNode *node = json_node_new(JSON_NODE_OBJECT);
  json_node_set_object(node, root);
  gchar *text = json_to_string(node, TRUE);
  std::cout << text << "\n";

  g_free(text);
  json_node_free(node);
  json_object_unref(root);
  g_free(minimal);
  g_free(full);
  g_free(meta.ts);
  g_free(meta.objectId);
  g_free(meta.sensorStr);
  return 0;
}
