// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// DS3D datamap, GstBuffer datamap and appsrc dataloader contract.
// Sources: includes/ds3d/common/abi_obj.h (abiDataMap), hpp/datamap.hpp
// (GuardDataMap), common/func_utils.h (NvDs3d_CreateDataHashMap),
// gst/nvds3d_meta.h (NvDs3DBuffer, NvDs3D_*), gst/nvds3d_gst_plugin.h
// (NvDs3D_GstAppSrcSetDataloader), impl/impl_dataloader.h, and the lidar
// inference sample config (points input [1, 204800, 4]).
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <ds3d/common/common.h>
#include <ds3d/common/func_utils.h>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/frame.hpp>
#include <ds3d/common/impl/impl_dataloader.h>
#include <ds3d/common/impl/impl_frames.h>
#include <ds3d/gst/nvds3d_gst_plugin.h>
#include <ds3d/gst/nvds3d_meta.h>

#include "gstnvds3dfilter.h"

#ifndef DS3D_FIXTURE_DIR
#define DS3D_FIXTURE_DIR "."
#endif

namespace {

int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

// A user type with its own DS3D type id, as datamap.hpp allows for any T
// that has a static __typeid(). Counts live instances so tests can see when
// the map releases a value.
int g_live;
struct Tracked {
    static constexpr ds3d::TIdType __typeid()
    {
        return 0x6d73746d00000001ULL;
    }
    explicit Tracked(int v) : value(v)
    {
        ++g_live;
    }
    Tracked(const Tracked &o) : value(o.value)
    {
        ++g_live;
    }
    ~Tracked()
    {
        --g_live;
    }
    int value;
};

ds3d::GuardDataMap new_map()
{
    return ds3d::GuardDataMap(NvDs3d_CreateDataHashMap(), true);
}

void test_set_get_types()
{
    ds3d::GuardDataMap map = new_map();
    CHECK(map, "NvDs3d_CreateDataHashMap returns a map");
    CHECK(map.getSize() == 0, "new map is empty");
    CHECK(!map.hasData("a"), "new map has no key");

    CHECK(ds3d::isGood(map.setData("a", uint32_t(7))), "set uint32");
    CHECK(map.hasData("a"), "has key after set");
    uint32_t u = 0;
    CHECK(ds3d::isGood(map.getData("a", u)) && u == 7, "get returns the stored value");

    float f = 1.5f;
    CHECK(!ds3d::isGood(map.getData("a", f)), "get with another type is rejected");
    CHECK(f == 1.5f, "rejected get leaves the output untouched");

    uint32_t missing = 3;
    CHECK(map.getData("nokey", missing) == ds3d::ErrCode::kNotFound, "missing key is kNotFound");

    CHECK(ds3d::isGood(map.setData("a", float(2.5f))), "overwrite with another type");
    CHECK(map.getSize() == 1, "overwrite keeps one entry");
    CHECK(ds3d::isGood(map.getData("a", f)) && f == 2.5f, "overwritten value and type");
    CHECK(!ds3d::isGood(map.getData("a", u)), "old type no longer matches");

    CHECK(ds3d::isGood(map.setData("b", int32_t(-4))), "set second key");
    CHECK(map.getSize() == 2, "two entries");
    CHECK(ds3d::isGood(map.removeData("a")), "remove existing key");
    CHECK(!map.hasData("a"), "removed key is gone");
    CHECK(map.getSize() == 1, "one entry after remove");
    CHECK(!ds3d::isGood(map.removeData("a")), "removing a missing key fails");
    CHECK(ds3d::isGood(map.clear()), "clear");
    CHECK(map.getSize() == 0 && !map.hasData("b"), "clear empties the map");
}

void test_value_lifetime()
{
    g_live = 0;
    {
        ds3d::GuardDataMap map = new_map();
        CHECK(ds3d::isGood(map.setPtrData("t", std::make_shared<Tracked>(1))), "set ptr");
        CHECK(g_live == 1, "map holds one value");
        std::shared_ptr<Tracked> got;
        CHECK(ds3d::isGood(map.getPtrData("t", got)) && got && got->value == 1, "get ptr");
        got.reset();
        CHECK(ds3d::isGood(map.setPtrData("t", std::make_shared<Tracked>(2))), "overwrite ptr");
        CHECK(g_live == 1, "overwrite releases the old value");
        CHECK(ds3d::isGood(map.removeData("t")), "remove ptr");
        CHECK(g_live == 0, "remove releases the value");
        CHECK(ds3d::isGood(map.setPtrData("t1", std::make_shared<Tracked>(3))), "set t1");
        CHECK(ds3d::isGood(map.setPtrData("t2", std::make_shared<Tracked>(4))), "set t2");
        CHECK(ds3d::isGood(map.clear()) && g_live == 0, "clear releases values");
        CHECK(ds3d::isGood(map.setPtrData("t3", std::make_shared<Tracked>(5))), "set t3");
    }
    CHECK(g_live == 0, "destroying the map releases its values");
}

void test_abi_null_args()
{
    ds3d::GuardDataMap map = new_map();
    ds3d::abiDataMap *abi = map.ptr();
    const ds3d::abiRefAny *out = nullptr;
    CHECK(abi->getBuf_i(nullptr, 0, out) == ds3d::ErrCode::kNullPtr && !out, "getBuf null key");
    CHECK(abi->removeBuf_i(nullptr) == ds3d::ErrCode::kNullPtr, "removeBuf null key");
    CHECK(!abi->has_i(nullptr), "has null key");
    CHECK(abi->setBuf_i("k", 0, nullptr) == ds3d::ErrCode::kNullPtr, "setBuf null data");
    CHECK(!abi->has_i("k"), "failed set stores nothing");
    CHECK(!ds3d::isGood(abi->copy_i(nullptr, ds3d::DataMapPolicy::kCopyPolicyNone, nullptr)),
          "copy from null map");
}

// A different abiDataMap implementation: nothing in the ABI lets a map list
// another implementation's keys.
class ForeignMap : public ds3d::abiDataMap {
  public:
    ds3d::ErrCode setBuf_i(const char *, ds3d::TIdType, ds3d::abiRefAny *) override
    {
        return ds3d::ErrCode::kUnsupported;
    }
    ds3d::ErrCode getBuf_i(const char *, ds3d::TIdType, const ds3d::abiRefAny *&) const override
    {
        return ds3d::ErrCode::kNotFound;
    }
    ds3d::ErrCode removeBuf_i(const char *) override
    {
        return ds3d::ErrCode::kNotFound;
    }
    bool has_i(const char *) const override
    {
        return false;
    }
    ds3d::ErrCode clear_i() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode copy_i(ds3d::abiDataMap *, ds3d::DataMapPolicy, char *) override
    {
        return ds3d::ErrCode::kUnsupported;
    }
    ds3d::ErrCode copy_i(ds3d::abiDataMap *, const char *, ds3d::DataMapPolicy, char *) override
    {
        return ds3d::ErrCode::kUnsupported;
    }
    int32_t getSize_i() override
    {
        return 0;
    }
    void printDebug_i() const override
    {
    }
};

void test_copy()
{
    ds3d::GuardDataMap src = new_map();
    ds3d::GuardDataMap dst = new_map();
    CHECK(ds3d::isGood(src.setData("x", uint32_t(1))), "src x");
    CHECK(ds3d::isGood(src.setData("y", uint32_t(2))), "src y");
    CHECK(ds3d::isGood(dst.setData("x", uint32_t(9))), "dst x");
    CHECK(ds3d::isGood(dst.setData("z", uint32_t(3))), "dst z");

    // abi_obj.h: existing keys are updated with the input's values.
    CHECK(ds3d::isGood(dst.copy(src)), "copy all");
    uint32_t v = 0;
    CHECK(ds3d::isGood(dst.getData("x", v)) && v == 1, "existing key updated from input");
    CHECK(ds3d::isGood(dst.getData("y", v)) && v == 2, "new key copied from input");
    CHECK(ds3d::isGood(dst.getData("z", v)) && v == 3, "key only in destination kept");
    CHECK(dst.getSize() == 3, "three keys after copy");
    CHECK(src.getSize() == 2, "copy leaves the input unchanged");

    // The copy shares values: removing from the input keeps the copy readable.
    CHECK(ds3d::isGood(src.clear()), "clear input");
    CHECK(ds3d::isGood(dst.getData("y", v)) && v == 2, "copied value outlives the input entry");

    // Selective copy by key.
    ds3d::GuardDataMap one = new_map();
    CHECK(ds3d::isGood(src.setData("p", uint32_t(5))), "src p");
    CHECK(ds3d::isGood(src.setData("q", uint32_t(6))), "src q");
    CHECK(ds3d::isGood(one.copy(src, std::string("q"))), "copy one key");
    CHECK(one.hasData("q") && !one.hasData("p"), "only the named key is copied");
    CHECK(ds3d::isGood(one.getData("q", v)) && v == 6, "named key value");

    ForeignMap foreign;
    CHECK(!ds3d::isGood(dst.ptr()->copy_i(&foreign, ds3d::DataMapPolicy::kCopyPolicyNone, nullptr)),
          "copy from a map that cannot be listed fails");
    CHECK(dst.getSize() == 3, "failed copy leaves the destination unchanged");
}

void test_print_debug()
{
    ds3d::GuardDataMap map = new_map();
    CHECK(ds3d::isGood(map.setData("debug_key_alpha", uint32_t(1))), "set");
    char path[] = "/tmp/ds3d_printdebug_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    if (fd < 0)
        return;
    std::fflush(stderr);
    int saved = dup(STDERR_FILENO);
    dup2(fd, STDERR_FILENO);
    map.printDebug();
    std::fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    close(fd);
    std::ifstream in(path);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    unlink(path);
    // abi_obj.h: printDebug_i prints the list of keys in the map.
    CHECK(text.find("debug_key_alpha") != std::string::npos, "printDebug lists the key");
}

const ds3d::abiRefDataMap *find_map(GstBuffer *buf)
{
    const ds3d::abiRefDataMap *ref = nullptr;
    if (!ds3d::isGood(NvDs3D_Find1stDataMap(buf, ref)))
        return nullptr;
    return ref;
}

uint32_t read_u32(const ds3d::abiRefDataMap *ref, const char *key)
{
    if (!ref)
        return 0;
    ds3d::GuardDataMap view(*ref);
    uint32_t v = 0;
    if (!ds3d::isGood(view.getData(key, v)))
        return 0;
    return v;
}

void test_gst_buffer_borrow_and_own()
{
    GstBuffer *buf = reinterpret_cast<GstBuffer *>(0x1);
    CHECK(NvDs3D_CreateGstBuf(buf, nullptr, false) == ds3d::ErrCode::kNullPtr, "null datamap");
    CHECK(buf == nullptr, "null datamap leaves no buffer");

    g_live = 0;
    ds3d::GuardDataMap map = new_map();
    CHECK(ds3d::isGood(map.setData("frame", uint32_t(42))), "set frame");
    CHECK(ds3d::isGood(map.setPtrData("obj", std::make_shared<Tracked>(8))), "set obj");

    // takeOwner=false: the buffer keeps its own reference.
    CHECK(ds3d::isGood(NvDs3D_CreateGstBuf(buf, map.abiRef(), false)) && buf, "create borrow");
    map.reset();
    CHECK(NvDs3D_IsDs3DBuf(buf), "IsDs3DBuf on created buffer");
    const ds3d::abiRefDataMap *ref = find_map(buf);
    CHECK(ref != nullptr, "Find1stDataMap");
    CHECK(read_u32(ref, "frame") == 42, "buffer datamap still valid after caller released map");
    CHECK(g_live == 1, "value alive while buffer lives");

    // A copied buffer still carries the datamap.
    GstBuffer *copy = gst_buffer_copy(buf);
    gst_buffer_unref(buf);
    CHECK(NvDs3D_IsDs3DBuf(copy), "copy is a DS3D buffer");
    CHECK(read_u32(find_map(copy), "frame") == 42, "copy finds the datamap");
    gst_buffer_unref(copy);
    CHECK(g_live == 0, "last buffer releases the datamap");

    // takeOwner=true: the buffer adopts the caller's reference.
    ds3d::abiRefDataMap *raw = NvDs3d_CreateDataHashMap();
    {
        ds3d::GuardDataMap view(*raw);
        CHECK(ds3d::isGood(view.setPtrData("obj", std::make_shared<Tracked>(9))), "set owned");
    }
    CHECK(ds3d::isGood(NvDs3D_CreateGstBuf(buf, raw, true)) && buf, "create owner");
    CHECK(g_live == 1, "owned value alive");
    gst_buffer_unref(buf);
    CHECK(g_live == 0, "buffer released the owned datamap");
}

void test_update_datamap()
{
    ds3d::GuardDataMap a = new_map();
    ds3d::GuardDataMap b = new_map();
    CHECK(ds3d::isGood(a.setData("frame", uint32_t(1))), "a");
    CHECK(ds3d::isGood(b.setData("frame", uint32_t(2))), "b");
    GstBuffer *buf = nullptr;
    CHECK(ds3d::isGood(NvDs3D_CreateGstBuf(buf, a.abiRef(), false)), "create");
    CHECK(ds3d::isGood(NvDs3D_UpdateDataMap(buf, b.abiRef())), "update");
    CHECK(read_u32(find_map(buf), "frame") == 2, "buffer now carries the new datamap");
    b.reset();
    CHECK(read_u32(find_map(buf), "frame") == 2, "updated datamap owned by the buffer");
    CHECK(NvDs3D_UpdateDataMap(buf, nullptr) == ds3d::ErrCode::kNullPtr, "update null map");
    CHECK(NvDs3D_UpdateDataMap(nullptr, a.abiRef()) == ds3d::ErrCode::kNullPtr, "update null buf");
    gst_buffer_unref(buf);

    GstBuffer *plain = gst_buffer_new_allocate(nullptr, 64, nullptr);
    gst_buffer_memset(plain, 0, 0, 64);
    CHECK(!ds3d::isGood(NvDs3D_UpdateDataMap(plain, a.abiRef())), "update a non-DS3D buffer");
    gst_buffer_unref(plain);
}

void test_non_ds3d_and_raw_layout()
{
    const ds3d::abiRefDataMap *ref = reinterpret_cast<const ds3d::abiRefDataMap *>(0x1);
    CHECK(NvDs3D_Find1stDataMap(nullptr, ref) == ds3d::ErrCode::kNullPtr && !ref, "null buffer");
    CHECK(!NvDs3D_IsDs3DBuf(nullptr), "null buffer is not DS3D");

    GstBuffer *small = gst_buffer_new_allocate(nullptr, 2, nullptr);
    CHECK(!NvDs3D_IsDs3DBuf(small), "tiny buffer is not DS3D");
    CHECK(!ds3d::isGood(NvDs3D_Find1stDataMap(small, ref)), "tiny buffer has no datamap");
    gst_buffer_unref(small);

    GstBuffer *zero = gst_buffer_new_allocate(nullptr, sizeof(NvDs3DBuffer), nullptr);
    gst_buffer_memset(zero, 0, 0, sizeof(NvDs3DBuffer));
    CHECK(!NvDs3D_IsDs3DBuf(zero), "buffer without the DS3D magic is not DS3D");
    CHECK(!ds3d::isGood(NvDs3D_Find1stDataMap(zero, ref)), "no magic, no datamap");
    gst_buffer_unref(zero);

    // nvds3d_meta.h: an NvDs3DBuffer body with magicID 'DS3D' carries a datamap.
    ds3d::GuardDataMap map = new_map();
    CHECK(ds3d::isGood(map.setData("frame", uint32_t(77))), "set");
    NvDs3DBuffer body{};
    body.magicID = NVDS3D_BUF_MAGIC_ID;
    body.datamap = map.abiRef();
    GstBuffer *raw = gst_buffer_new_allocate(nullptr, sizeof body, nullptr);
    gst_buffer_fill(raw, 0, &body, sizeof body);
    CHECK(NvDs3D_IsDs3DBuf(raw), "magic body is a DS3D buffer");
    ref = nullptr;
    CHECK(ds3d::isGood(NvDs3D_Find1stDataMap(raw, ref)) && ref == map.abiRef(),
          "magic body yields its datamap");
    CHECK(read_u32(ref, "frame") == 77, "magic body datamap content");
    gst_buffer_unref(raw);
}

// impl_dataloader.h sync loader: readDataImpl returns kEndOfStream at the end.
class CountLoader : public ds3d::impl::SyncImplDataLoader {
  public:
    explicit CountLoader(int frames, int fail_at = -1) : frames_(frames), fail_at_(fail_at)
    {
    }

  protected:
    ds3d::ErrCode startImpl(const std::string &, const std::string &) override
    {
        setOutputCaps("ds3d/datamap");
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode stopImpl() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode readDataImpl(ds3d::GuardDataMap &datamap) override
    {
        if (next_ >= frames_)
            return ds3d::ErrCode::KEndOfStream;
        datamap = ds3d::GuardDataMap(NvDs3d_CreateDataHashMap(), true);
        ds3d::ErrCode code = datamap.setData("frame", uint32_t(100 + next_));
        // A loader may hand back a partial map together with an error code.
        if (next_++ == fail_at_)
            return ds3d::ErrCode::kConfig;
        return code;
    }

  private:
    int frames_;
    int fail_at_;
    int next_ = 0;
};

ds3d::abiRefDataLoader *make_loader(int frames, bool start, int fail_at = -1)
{
    auto *ref = ds3d::NewAbiRef<ds3d::abiDataLoader>(new CountLoader(frames, fail_at));
    if (start)
        ref->data()->start_i("", 0, "");
    return ref;
}

struct AppPipe {
    GstElement *pipe = nullptr;
    GstElement *src = nullptr;
    GstElement *sink = nullptr;
};

AppPipe make_app_pipe()
{
    AppPipe p;
    p.pipe = gst_parse_launch("appsrc name=src caps=ds3d/datamap ! appsink name=sink sync=false",
                              nullptr);
    if (!p.pipe)
        return p;
    p.src = gst_bin_get_by_name(GST_BIN(p.pipe), "src");
    p.sink = gst_bin_get_by_name(GST_BIN(p.pipe), "sink");
    return p;
}

void free_app_pipe(AppPipe &p)
{
    if (p.pipe)
        gst_element_set_state(p.pipe, GST_STATE_NULL);
    if (p.src)
        gst_object_unref(p.src);
    if (p.sink)
        gst_object_unref(p.sink);
    if (p.pipe)
        gst_object_unref(p.pipe);
}

void test_appsrc_dataloader_frames_then_eos()
{
    CHECK(NvDs3D_GstAppSrcSetDataloader(nullptr, nullptr) == ds3d::ErrCode::kNullPtr,
          "null appsrc and loader");
    AppPipe p = make_app_pipe();
    CHECK(p.pipe && p.src && p.sink, "appsrc ! appsink");
    if (!p.pipe || !p.src || !p.sink) {
        free_app_pipe(p);
        return;
    }
    CHECK(NvDs3D_GstAppSrcSetDataloader(GST_APP_SRC(p.src), nullptr) == ds3d::ErrCode::kNullPtr,
          "null loader");
    CHECK(ds3d::isGood(NvDs3D_GstAppSrcSetDataloader(GST_APP_SRC(p.src), make_loader(3, true))),
          "set loader");
    CHECK(gst_element_set_state(p.pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    for (uint32_t i = 0; i < 3; ++i) {
        GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 5 * GST_SECOND);
        CHECK(s != nullptr, "sample from dataloader");
        if (!s)
            break;
        GstBuffer *b = gst_sample_get_buffer(s);
        CHECK(NvDs3D_IsDs3DBuf(b), "appsrc pushes DS3D buffers");
        CHECK(read_u32(find_map(b), "frame") == 100 + i, "frames in loader order");
        gst_sample_unref(s);
    }
    GstSample *extra = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 5 * GST_SECOND);
    CHECK(extra == nullptr, "no frame after kEndOfStream");
    if (extra)
        gst_sample_unref(extra);
    CHECK(gst_app_sink_is_eos(GST_APP_SINK(p.sink)), "loader end of stream becomes EOS");
    free_app_pipe(p);
}

void test_appsrc_dataloader_error_after_frame()
{
    AppPipe p = make_app_pipe();
    if (!p.pipe || !p.src || !p.sink) {
        CHECK(false, "appsrc ! appsink");
        free_app_pipe(p);
        return;
    }
    CHECK(ds3d::isGood(NvDs3D_GstAppSrcSetDataloader(GST_APP_SRC(p.src), make_loader(3, true, 1))),
          "set loader");
    GstBus *bus = gst_element_get_bus(p.pipe);
    gst_element_set_state(p.pipe, GST_STATE_PLAYING);
    GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 5 * GST_SECOND);
    CHECK(s && read_u32(find_map(gst_sample_get_buffer(s)), "frame") == 100,
          "frame before the error is delivered");
    if (s)
        gst_sample_unref(s);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, 5 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR, "loader error posts a bus error");
    if (msg)
        gst_message_unref(msg);
    s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 100 * GST_MSECOND);
    CHECK(s == nullptr, "the map returned with the error is not pushed");
    if (s)
        gst_sample_unref(s);
    gst_object_unref(bus);
    free_app_pipe(p);
}

void test_appsrc_dataloader_read_error()
{
    AppPipe p = make_app_pipe();
    if (!p.pipe || !p.src || !p.sink) {
        CHECK(false, "appsrc ! appsink");
        free_app_pipe(p);
        return;
    }
    // A loader that was never started fails readData (impl_dataloader.h).
    CHECK(ds3d::isGood(NvDs3D_GstAppSrcSetDataloader(GST_APP_SRC(p.src), make_loader(3, false))),
          "set loader");
    GstBus *bus = gst_element_get_bus(p.pipe);
    gst_element_set_state(p.pipe, GST_STATE_PLAYING);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, 5 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR, "read failure posts a bus error");
    if (msg)
        gst_message_unref(msg);
    GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 100 * GST_MSECOND);
    CHECK(s == nullptr, "no frame from a failing loader");
    if (s)
        gst_sample_unref(s);
    gst_object_unref(bus);
    free_app_pipe(p);
}

// nvds3dfilter with a lidar model: the input is a DS3D datamap carrying a
// kLidarXYZI frame shaped like the sample's points input [204800, 4].
struct FilterRun {
    GstFlowReturn ret = GST_FLOW_ERROR;
    GstBuffer *out = nullptr;
};

GQueue g_out = G_QUEUE_INIT;

GstFlowReturn recv_chain(GstPad *, GstObject *, GstBuffer *buf)
{
    g_queue_push_tail(&g_out, buf);
    return GST_FLOW_OK;
}

gboolean recv_event(GstPad *, GstObject *, GstEvent *event)
{
    gst_event_unref(event);
    return TRUE;
}

FilterRun run_filter(const std::string &yml, GstBuffer *in)
{
    FilterRun r;
    GstElement *e = gst_element_factory_make("nvds3dfilter", nullptr);
    if (!e) {
        gst_buffer_unref(in);
        return r;
    }
    if (!yml.empty())
        g_object_set(e, "config-content", yml.c_str(), nullptr);
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstPad *src = gst_element_get_static_pad(e, "src");
    GstPad *push = gst_pad_new("src", GST_PAD_SRC);
    GstPad *recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(push, TRUE);
    gst_pad_set_active(recv, TRUE);
    gst_pad_link(push, sink);
    gst_pad_link(src, recv);
    gst_element_set_state(e, GST_STATE_PLAYING);
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start("ds3d-lidar"));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_new_empty_simple("ds3d/datamap")));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
    r.ret = gst_pad_push(push, in);
    r.out = static_cast<GstBuffer *>(g_queue_pop_head(&g_out));
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(e);
    while (GstBuffer *b = static_cast<GstBuffer *>(g_queue_pop_head(&g_out)))
        gst_buffer_unref(b);
    return r;
}

GstBuffer *lidar_buffer(int points, int channels, bool with_frame)
{
    ds3d::GuardDataMap map = new_map();
    map.setData("frame", uint32_t(5));
    if (with_frame) {
        size_t n = static_cast<size_t>(points) * static_cast<size_t>(channels);
        auto *data = new float[n]();
        ds3d::Shape shape{2, {points, channels}};
        ds3d::FrameGuard frame = ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
            data, n * sizeof(float), shape, ds3d::MemType::kCpu, 0,
            [data](void *) { delete[] data; });
        map.setGuardData(ds3d::kLidarXYZI, frame);
    }
    GstBuffer *buf = nullptr;
    NvDs3D_CreateGstBuf(buf, map.abiRef(), false);
    return buf;
}

std::string lidar_yaml(const std::string &onnx, const std::string &config_path)
{
    std::string y = "name: lidarinference\n"
                    "type: ds3d::datafilter\n"
                    "in_caps: ds3d/datamap\n"
                    "out_caps: ds3d/datamap\n"
                    "config_body:\n"
                    "  postprocess_score_thresh: 0.4\n";
    y += "  onnx_file: " + onnx + "\n";
    if (!config_path.empty())
        y += "  config_path: " + config_path + "\n";
    return y;
}

void test_filter_passes_datamap_without_model()
{
    FilterRun r = run_filter("", lidar_buffer(16, 4, true));
    CHECK(r.ret == GST_FLOW_OK, "default filter accepts a datamap buffer");
    CHECK(r.out && NvDs3D_IsDs3DBuf(r.out), "default filter output is a DS3D buffer");
    CHECK(read_u32(find_map(r.out), "frame") == 5, "datamap passes through");
    if (r.out)
        gst_buffer_unref(r.out);
}

void test_filter_lidar_rejects_bad_input()
{
    const std::string yml = lidar_yaml("/nonexistent/pointpillars.onnx", "");

    // Not a DS3D buffer.
    GstBuffer *plain = gst_buffer_new_allocate(nullptr, 64, nullptr);
    gst_buffer_memset(plain, 0, 0, 64);
    FilterRun r = run_filter(yml, plain);
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "lidar filter rejects a buffer without datamap");

    r = run_filter(yml, lidar_buffer(0, 0, false));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "lidar filter rejects a datamap without LidarXYZI");

    r = run_filter(yml, lidar_buffer(128, 4, true));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "lidar filter rejects points != 204800");

    r = run_filter(yml, lidar_buffer(204800, 3, true));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "lidar filter rejects a non-XYZI layout");
}

void test_filter_lidar_model_unavailable()
{
    FilterRun r =
        run_filter(lidar_yaml("/nonexistent/pointpillars.onnx", ""), lidar_buffer(204800, 4, true));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "missing model is a flow error");

    // A relative onnx_file resolves next to config_path; neither exists here.
    r = run_filter(lidar_yaml("missing_model.onnx", "/nonexistent/dir/config.yaml"),
                   lidar_buffer(204800, 4, true));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "missing relative model is a flow error");

    // A valid ONNX model without the PointPillars inputs ("points",
    // "num_points"), found next to config_path, is rejected on every host.
    r = run_filter(lidar_yaml("identity_x.onnx", std::string(DS3D_FIXTURE_DIR) + "/config.yaml"),
                   lidar_buffer(204800, 4, true));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "model without PointPillars inputs is a flow error");

    // A file that is not ONNX cannot be parsed.
    char path[] = "/tmp/ds3d_bad_model_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    if (fd < 0)
        return;
    const char junk[] = "this is not an onnx protobuf";
    CHECK(write(fd, junk, sizeof junk) == (ssize_t)sizeof junk, "write junk");
    close(fd);
    r = run_filter(lidar_yaml(path, ""), lidar_buffer(204800, 4, true));
    CHECK(r.ret == GST_FLOW_ERROR && !r.out, "unparseable model is a flow error");
    unlink(path);
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds3d_register(nullptr), "register nvds3d");
    test_set_get_types();
    test_value_lifetime();
    test_abi_null_args();
    test_copy();
    test_print_debug();
    test_gst_buffer_borrow_and_own();
    test_update_datamap();
    test_non_ds3d_and_raw_layout();
    test_appsrc_dataloader_frames_then_eos();
    test_appsrc_dataloader_read_error();
    test_appsrc_dataloader_error_after_frame();
    test_filter_passes_datamap_without_model();
    test_filter_lidar_rejects_bad_input();
    test_filter_lidar_model_unavailable();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("ds3d datamap: all checks passed\n");
    return 0;
}
