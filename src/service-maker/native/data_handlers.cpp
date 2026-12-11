// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// DataFeeder (includes/data_feeder.hpp) and DataReceiver
// (includes/data_receiver.hpp): signal handlers for an appsrc's
// need-data / enough-data and an appsink's new-sample.
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include "data_feeder.hpp"
#include "data_receiver.hpp"

namespace deepstream {
namespace {
// appsrc "need-data" (GstAppSrc *, guint length, gpointer) and "enough-data"
// (GstAppSrc *, gpointer). The handler is the signal's user data.
void need_data(GstElement *appsrc, guint length, gpointer handler)
{
    static_cast<DataFeeder *>(static_cast<SignalHandler *>(handler))->startFeed(appsrc, length);
}
void enough_data(GstElement *, gpointer handler)
{
    static_cast<DataFeeder *>(static_cast<SignalHandler *>(handler))->stopFeed();
}
const SignalHandler::Callback kFeederCallbacks[] = {
    {"need-data", reinterpret_cast<void *>(need_data)},
    {"enough-data", reinterpret_cast<void *>(enough_data)},
    {"", nullptr}};

// appsink "new-sample" (GstAppSink *, gpointer) returns a GstFlowReturn.
GstFlowReturn new_sample(GstElement *appsink, gpointer handler)
{
    GstSample *sample = gst_app_sink_pull_sample(GST_APP_SINK(appsink));
    if (!sample)
        return GST_FLOW_FLUSHING;
    const int result = static_cast<DataReceiver *>(static_cast<SignalHandler *>(handler))
                           ->consume(Buffer(gst_sample_get_buffer(sample)));
    gst_sample_unref(sample);
    // data_receiver.hpp: "negative value indicates error".
    return result < 0 ? GST_FLOW_ERROR : GST_FLOW_OK;
}
const SignalHandler::Callback kReceiverCallbacks[] = {
    {"new-sample", reinterpret_cast<void *>(new_sample)}, {"", nullptr}};

class Callbacks final : public SignalHandler::IActionProvider {
  public:
    explicit Callbacks(const SignalHandler::Callback *callbacks) : callbacks_(callbacks)
    {
    }
    const SignalHandler::Callback *getCallbacks() override
    {
        return callbacks_;
    }

  private:
    const SignalHandler::Callback *callbacks_;
};
// The provider SignalHandler owns, made outside the constructors' initializer
// lists.
SignalHandler::IActionProvider *callbacks(const SignalHandler::Callback *table)
{
    return new Callbacks(table);
}
}  // namespace

DataFeeder::DataFeeder(const std::string &name, IDataProvider *provider)
    : DataFeeder(name, nullptr, provider)
{
}
DataFeeder::DataFeeder(const std::string &name, const char *factory, IDataProvider *provider)
    : SignalHandler(name, factory, callbacks(kFeederCallbacks)), data_provider_(provider),
      data_size_(0), data_ready_(false), appsrc_(nullptr), eos_(false)
{
}
DataFeeder::~DataFeeder()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        eos_ = true;
    }
    cv_data_.notify_all();
    if (worker_.joinable())
        worker_.join();
}
// need-data: the feeding thread reads and pushes until enough-data or the end
// of the stream, so the appsrc's streaming thread never waits on the provider.
void DataFeeder::startFeed(void *appsrc, unsigned int size)
{
    std::lock_guard<std::mutex> lock(mutex_);
    appsrc_ = appsrc;
    data_size_ = size;
    data_ready_ = true;
    if (!worker_.joinable() && !eos_)
        worker_ = std::thread([this] {
            std::unique_lock<std::mutex> lock(mutex_);
            for (;;) {
                cv_data_.wait(lock, [this] { return data_ready_ || eos_; });
                if (eos_)
                    break;
                void *target = appsrc_;
                const unsigned int size = data_size_;
                lock.unlock();
                const bool more = doFeed(target, size);
                lock.lock();
                if (!more)
                    eos_ = true;
            }
        });
    cv_data_.notify_one();
}
void DataFeeder::stopFeed()
{
    std::lock_guard<std::mutex> lock(mutex_);
    data_ready_ = false;
}
bool DataFeeder::doFeed(void *appsrc, unsigned int size)
{
    bool eos = !data_provider_;
    Buffer buffer = data_provider_ ? data_provider_->read(*this, size, eos) : Buffer();
    auto *source = GST_APP_SRC(appsrc);
    if (buffer && gst_app_src_push_buffer(source, buffer.give()) != GST_FLOW_OK)
        return false;
    if (eos) {
        gst_app_src_end_of_stream(source);
        return false;
    }
    return true;
}

DataReceiver::DataReceiver(const std::string &name, IDataConsumer *consumer, unsigned int retries)
    : DataReceiver(name, nullptr, consumer, retries)
{
}
DataReceiver::DataReceiver(const std::string &name, const char *factory, IDataConsumer *consumer,
                           unsigned int retries)
    : SignalHandler(name, factory, callbacks(kReceiverCallbacks)), data_consumer_(consumer),
      retries_(retries)
{
}
DataReceiver::~DataReceiver() = default;
// A consumer that reports an error is given the buffer again, up to
// `retries` more times.
int DataReceiver::consume(Buffer buffer)
{
    if (!data_consumer_)
        return -1;
    int result = data_consumer_->consume(*this, buffer);
    for (unsigned int attempt = 0; result < 0 && attempt < retries_; ++attempt)
        result = data_consumer_->consume(*this, buffer);
    return result;
}
}  // namespace deepstream
