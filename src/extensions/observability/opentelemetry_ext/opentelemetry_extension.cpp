/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "opentelemetry_ext/opentelemetry_extension.h"

#include "engine/engine.h"
#include "engine/transport/transport_driver_tools.h"
#include "engine/service/service_driver_tools.h"
#include "opentelemetry_ext/context_carrier.h"
#include "opentelemetry_ext/global.h"
#include "opentelemetry_ext/util.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::opentelemetry_extension::OpenTelemetryExtension::Options> {
    using Options = ibmw::extensions::opentelemetry_extension::OpenTelemetryExtension::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["node_name"] = rhs.node_name;

        node["trace_otlp_http_exporter_url"] = rhs.trace_otlp_http_exporter_url;
        node["force_trace"] = rhs.force_trace;

        node["metrics_otlp_http_exporter_url"] = rhs.metrics_otlp_http_exporter_url;
        node["metrics_export_interval_ms"] = rhs.metrics_export_interval_ms;
        node["metrics_export_timeout_ms"] = rhs.metrics_export_timeout_ms;
        node["rpc_time_cost_histogram_boundaries"] = rhs.rpc_time_cost_histogram_boundaries;

        node["attributes"] = YAML::Node();
        for (const auto& attribute : rhs.attributes) {
            Node attributeNode;
            attributeNode["key"] = attribute.key;
            attributeNode["val"] = attribute.val;
            node["attributes"].push_back(attributeNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        rhs.node_name = node["node_name"].as<std::string>();

        if (node["trace_otlp_http_exporter_url"]) {
            rhs.trace_otlp_http_exporter_url = node["trace_otlp_http_exporter_url"].as<std::string>();
        }

        if (node["force_trace"]) {
            rhs.force_trace = node["force_trace"].as<bool>();
        }

        if (node["metrics_otlp_http_exporter_url"]) {
            rhs.metrics_otlp_http_exporter_url = node["metrics_otlp_http_exporter_url"].as<std::string>();
        }

        if (node["metrics_export_interval_ms"]) {
            rhs.metrics_export_interval_ms = node["metrics_export_interval_ms"].as<uint32_t>();
        }

        if (node["metrics_export_timeout_ms"]) {
            rhs.metrics_export_timeout_ms = node["metrics_export_timeout_ms"].as<uint32_t>();
        }

        if (node["rpc_time_cost_histogram_boundaries"]) {
            rhs.rpc_time_cost_histogram_boundaries =
                node["rpc_time_cost_histogram_boundaries"].as<std::vector<double>>();
        }

        for (const auto& attributeNode : node["attributes"]) {
            auto attribute = Options::Attribute{
                .key = attributeNode["key"].as<std::string>(),
                .val = attributeNode["val"].as<std::string>(),
            };
            rhs.attributes.emplace_back(std::move(attribute));
        }

        return true;
    }
};
} // namespace YAML

namespace trace_api = opentelemetry::trace;
namespace trace_sdk = opentelemetry::sdk::trace;
namespace metrics_api = opentelemetry::metrics;
namespace metric_sdk = opentelemetry::sdk::metrics;
namespace resource = opentelemetry::sdk::resource;
namespace otlp = opentelemetry::exporter::otlp;

namespace ibmw::extensions::opentelemetry_extension {

namespace {
// Metadata is a flat array of key, value, key, value, ...
constexpr size_t META_KEY_VALUE_STRIDE = 2;
constexpr size_t DEFAULT_HISTOGRAM_BUCKET_COUNT = 32;
constexpr double DEFAULT_HISTOGRAM_BUCKET_GROWTH = 2.0;
} // namespace

OpenTelemetryExtension::OpenTelemetryExtension()
{
    SetExtensionLogger(&g_logger);
}

bool OpenTelemetryExtension::OnInit(runtime::core::Engine* corePtr)
{
    YAML::Node extensionOptionsNode = core_ptr_->GetExtensionBus().GetExtensionOptionsNode(Name());

    if (extensionOptionsNode && !extensionOptionsNode.IsNull()) {
        options_ = extensionOptionsNode.as<Options>();
    }

    MW_REQUIRE(!options_.node_name.empty(), "node name is empty!");

    // init opentelemetry
    auto resourceAttributes = resource::ResourceAttributes{{"service.name", options_.node_name}};
    for (auto& itr : options_.attributes) {
        resourceAttributes.SetAttribute(itr.key, itr.val);
    }
    auto resource = resource::Resource::Create(resourceAttributes);

    propagator_ = std::make_shared<trace_api::propagation::HttpTraceContext>();

    // trace
    if (!options_.trace_otlp_http_exporter_url.empty()) {
        enable_trace_ = true;

        otlp::OtlpHttpExporterOptions opts;
        opts.url = options_.trace_otlp_http_exporter_url;
        auto exporter = otlp::OtlpHttpExporterFactory::Create(opts);

        trace_sdk::BatchSpanProcessorOptions bspOpts{};
        auto processor = trace_sdk::BatchSpanProcessorFactory::Create(std::move(exporter), bspOpts);

        trace_provider_ = trace_sdk::TracerProviderFactory::Create(std::move(processor), resource);

        tracer_ = trace_provider_->GetTracer(options_.node_name);
    }

    // metrics
    if (!options_.metrics_otlp_http_exporter_url.empty()) {
        enable_metrics_ = true;

        otlp::OtlpHttpMetricExporterOptions opts;
        opts.url = options_.metrics_otlp_http_exporter_url;
        auto exporter = otlp::OtlpHttpMetricExporterFactory::Create(opts);

        metric_sdk::PeriodicExportingMetricReaderOptions readerOpts{};
        readerOpts.export_interval_millis = std::chrono::milliseconds(options_.metrics_export_interval_ms);
        readerOpts.export_timeout_millis = std::chrono::milliseconds(options_.metrics_export_timeout_ms);

        auto reader = metric_sdk::PeriodicExportingMetricReaderFactory::Create(std::move(exporter), readerOpts);

        std::vector<double> bucketBoundaries;
        if (!options_.rpc_time_cost_histogram_boundaries.empty()) {
            bucketBoundaries = options_.rpc_time_cost_histogram_boundaries;
        } else {
            bucketBoundaries.resize(DEFAULT_HISTOGRAM_BUCKET_COUNT);
            double val = 1.0;
            std::generate(bucketBoundaries.begin(), bucketBoundaries.end(), [&val]() {
                double current = val;
                val *= DEFAULT_HISTOGRAM_BUCKET_GROWTH;
                return current;
            });
        }

        auto views = metric_sdk::ViewRegistryFactory::Create();
        // configure Service client time cost histogram
        std::unique_ptr<metric_sdk::InstrumentSelector> clientInstrumentSelector =
            std::make_unique<metric_sdk::InstrumentSelector>(metric_sdk::InstrumentType::kHistogram,
                                                             "rpc.client.time_cost", "us");
        std::unique_ptr<metric_sdk::MeterSelector> clientMeterSelector =
            std::make_unique<metric_sdk::MeterSelector>(options_.node_name, "", "");

        std::shared_ptr<metric_sdk::HistogramAggregationConfig> clientConfig =
            std::make_shared<metric_sdk::HistogramAggregationConfig>();
        clientConfig->boundaries_ = bucketBoundaries;

        std::unique_ptr<metric_sdk::View> clientView =
            std::make_unique<metric_sdk::View>("rpc_client_time_cost", "Service client time cost histogram view", "us",
                                               metric_sdk::AggregationType::kHistogram, clientConfig);

        views->AddView(std::move(clientInstrumentSelector), std::move(clientMeterSelector), std::move(clientView));

        // configure Service server time cost histogram
        std::unique_ptr<metric_sdk::InstrumentSelector> serverInstrumentSelector =
            std::make_unique<metric_sdk::InstrumentSelector>(metric_sdk::InstrumentType::kHistogram,
                                                             "rpc.server.time_cost", "us");
        std::unique_ptr<metric_sdk::MeterSelector> serverMeterSelector =
            std::make_unique<metric_sdk::MeterSelector>(options_.node_name, "", "");

        std::shared_ptr<metric_sdk::HistogramAggregationConfig> serverConfig =
            std::make_shared<metric_sdk::HistogramAggregationConfig>();
        serverConfig->boundaries_ = bucketBoundaries;

        std::unique_ptr<metric_sdk::View> serverView =
            std::make_unique<metric_sdk::View>("rpc_server_time_cost", "Service server time cost histogram view", "us",
                                               metric_sdk::AggregationType::kHistogram, serverConfig);

        views->AddView(std::move(serverInstrumentSelector), std::move(serverMeterSelector), std::move(serverView));

        auto context = metric_sdk::MeterContextFactory::Create(std::move(views), resource);
        context->AddMetricReader(std::move(reader));

        meter_provider_ = metric_sdk::MeterProviderFactory::Create(std::move(context));

        meter_ = meter_provider_->GetMeter(options_.node_name);
        // transport
        chn_pub_msg_num_counter_ = meter_->CreateUInt64Counter("chn.pub.msg_num", "Total num of transport send msg");
        chn_sub_msg_num_counter_ =
            meter_->CreateUInt64Counter("chn.sub.msg_num", "Total num of transport message handler msg");

        chn_pub_msg_size_counter_ =
            meter_->CreateUInt64Counter("chn.pub.msg_size", "Total size of transport send msg", "bytes");
        chn_sub_msg_size_counter_ =
            meter_->CreateUInt64Counter("chn.sub.msg_size", "Total size of transport message handler msg", "bytes");

        // rpc
        rpc_client_invoke_num_counter_ =
            meter_->CreateUInt64Counter("rpc.client.invoke_num", "Total num of rpc client invoke");
        rpc_server_invoke_num_counter_ =
            meter_->CreateUInt64Counter("rpc.server.invoke_num", "Total num of rpc server invoke");

        rpc_client_req_size_counter_ =
            meter_->CreateUInt64Counter("rpc.client.req_size", "Total size of rpc client request", "bytes");
        rpc_client_rsp_size_counter_ =
            meter_->CreateUInt64Counter("rpc.client.rsp_size", "Total size of rpc client response", "bytes");
        rpc_server_req_size_counter_ =
            meter_->CreateUInt64Counter("rpc.server.req_size", "Total size of rpc server request", "bytes");
        rpc_server_rsp_size_counter_ =
            meter_->CreateUInt64Counter("rpc.server.rsp_size", "Total size of rpc server response", "bytes");

        rpc_client_time_cost_histogram_ =
            meter_->CreateDoubleHistogram("rpc.client.time_cost", "Time cost of rpc client", "us");
        rpc_server_time_cost_histogram_ =
            meter_->CreateDoubleHistogram("rpc.server.time_cost", "Time cost of rpc server", "us");
    }

    // register hook
    core_ptr_->RegisterHook(
        runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kTransport),
        [this] { RegisterTransportFilter(); });

    core_ptr_->RegisterHook(
        runtime::core::Before(runtime::core::Phase::kInitialize, runtime::core::Subsystem::kService),
        [this] { RegisterRpcFilter(); });

    extensionOptionsNode = options_;
    core_ptr_->GetExtensionBus().UpdateExtensionOptionsNode(Name(), extensionOptionsNode);

    return true;
}

void OpenTelemetryExtension::OnShutdown()
{
    meter_.reset();
    meter_provider_.reset();

    tracer_.reset();
    trace_provider_.reset();

    propagator_.reset();
}

void OpenTelemetryExtension::RegisterTransportFilter()
{
    auto& transportBus = core_ptr_->GetTransportBus();

    if (enable_trace_) {
        transportBus.AddPassedContextMetaKeys(
            {std::string(kCtxKeyStartNewTrace), std::string(kCtxKeyTraceParent), std::string(kCtxKeyTraceState)});

        transportBus.RegisterPublishFilter(
            "otp_trace", [this](ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h) {
                TransportTraceFilter(TransportFilterType::kPublisher, true, msgWrapper, std::move(h));
            });

        transportBus.RegisterPublishFilter(
            "otp_simple_trace", [this](ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                       ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h) {
                TransportTraceFilter(TransportFilterType::kPublisher, false, msgWrapper, std::move(h));
            });

        transportBus.RegisterSubscribeFilter(
            "otp_trace", [this](ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h) {
                TransportTraceFilter(TransportFilterType::kSubscriber, true, msgWrapper, std::move(h));
            });

        transportBus.RegisterSubscribeFilter(
            "otp_simple_trace", [this](ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                       ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h) {
                TransportTraceFilter(TransportFilterType::kSubscriber, false, msgWrapper, std::move(h));
            });
    }

    if (enable_metrics_) {
        transportBus.RegisterPublishFilter(
            "otp_metrics", [this](ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                  ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h) {
                TransportMetricsFilter(TransportFilterType::kPublisher, msgWrapper, std::move(h));
            });

        transportBus.RegisterSubscribeFilter(
            "otp_metrics", [this](ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                  ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h) {
                TransportMetricsFilter(TransportFilterType::kSubscriber, msgWrapper, std::move(h));
            });
    }
}

void OpenTelemetryExtension::RegisterRpcFilter()
{
    auto& rpcBus = core_ptr_->GetServiceDispatcher();

    if (enable_trace_) {
        rpcBus.AddPassedContextMetaKeys(
            {std::string(kCtxKeyStartNewTrace), std::string(kCtxKeyTraceParent), std::string(kCtxKeyTraceState)});

        rpcBus.RegisterClientFilter(
            "otp_trace", [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
                                ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
                RpcTraceFilter(RpcFilterType::kClient, true, wrapperPtr, std::move(h));
            });

        rpcBus.RegisterClientFilter(
            "otp_simple_trace",
            [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
                   ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
                RpcTraceFilter(RpcFilterType::kClient, false, wrapperPtr, std::move(h));
            });

        rpcBus.RegisterServerFilter(
            "otp_trace", [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
                                ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
                RpcTraceFilter(RpcFilterType::kServer, true, wrapperPtr, std::move(h));
            });

        rpcBus.RegisterServerFilter(
            "otp_simple_trace",
            [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
                   ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
                RpcTraceFilter(RpcFilterType::kServer, false, wrapperPtr, std::move(h));
            });
    }

    if (enable_metrics_) {
        rpcBus.RegisterClientFilter(
            "otp_metrics", [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
                                  ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
                RpcMetricsFilter(RpcFilterType::kClient, wrapperPtr, std::move(h));
            });

        rpcBus.RegisterServerFilter(
            "otp_metrics", [this](const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
                                  ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h) {
                RpcMetricsFilter(RpcFilterType::kServer, wrapperPtr, std::move(h));
            });
    }
}

void OpenTelemetryExtension::TransportTraceFilter(TransportFilterType type, bool uploadMsg,
                                                  ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                                  ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h)
{
    auto ctxRef = msgWrapper.ctx_ref;
    const auto& info = msgWrapper.info;

    // if global force trace is set, or context force sets start_new_trace, or an upper layer passes a span,
    // then start a new span
    bool startNewTrace = options_.force_trace;

    if (!startNewTrace) {
        startNewTrace = common::util::CheckIEqual(ctxRef.GetMetaValue(kCtxKeyStartNewTrace), "true");
    } else {
        ctxRef.SetMetaValue(kCtxKeyStartNewTrace, "true");
    }

    ContextCarrier carrier(ctxRef);

    // unpack the incoming context to get the parent span
    trace_api::StartSpanOptions op;
    op.kind =
        (type == TransportFilterType::kPublisher) ? trace_api::SpanKind::kProducer : trace_api::SpanKind::kConsumer;

    opentelemetry::context::Context inputOtCtx;
    auto extractCtx = propagator_->Extract(carrier, inputOtCtx);

    auto extractCtxVal = extractCtx.GetValue(trace_api::kSpanKey);
    if (!std::holds_alternative<std::monostate>(extractCtxVal)) {
        auto parentSpan = std::get<std::shared_ptr<::opentelemetry::trace::Span>>(extractCtxVal);
        op.parent = parentSpan->GetContext();
        startNewTrace = true;
    }

    // no need to start a new trace
    if (!startNewTrace) {
        h(msgWrapper);
        return;
    }

    // need to start a new trace
    std::string spanName = msgWrapper.info.topic_name + "/" + msgWrapper.info.msg_type;
    auto span = tracer_->StartSpan(spanName, op);

    // publish msg first
    h(msgWrapper);

    // pack current span's context
    opentelemetry::context::Context outputOtCtx(trace_api::kSpanKey, span);
    propagator_->Inject(carrier, outputOtCtx);

    // add base info
    span->SetAttribute("module_name", info.module_name);

    // add context attributes
    auto [metaKeyValsArray, metaKeyValsArrayLen] = ctxRef.GetMetaKeyValsArray();
    for (size_t ii = 0; ii + 1 < metaKeyValsArrayLen; ii += META_KEY_VALUE_STRIDE) {
        auto key = ibmw::util::ToStdStringView(metaKeyValsArray[ii]);
        auto val = ibmw::util::ToStdStringView(metaKeyValsArray[ii + 1]);
        span->SetAttribute(key, val);
    }

    if (uploadMsg) {
        // serialize msg to json
        auto bufPtr = ibmw::runtime::core::transport::TrySerializeMsgWithCache(msgWrapper, "json");
        if (bufPtr) {
            auto msgStr = bufPtr->JoinToString();
            if (!msgStr.empty()) {
                span->SetAttribute("msg_data", msgStr);
            }
        }
    }

    span->End();
}

void OpenTelemetryExtension::RpcTraceFilter(
    RpcFilterType type, bool uploadMsg,
    const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
    ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h)
{
    auto ctxRef = wrapperPtr->ctx_ref;

    // if global force trace is set, or context force sets start_new_trace, or an upper layer passes a span,
    // then start a new span
    bool startNewTrace = options_.force_trace;

    if (!startNewTrace) {
        startNewTrace = common::util::CheckIEqual(ctxRef.GetMetaValue(kCtxKeyStartNewTrace), "true");
    } else {
        ctxRef.SetMetaValue(kCtxKeyStartNewTrace, "true");
    }

    ContextCarrier carrier(ctxRef);

    // unpack the incoming context to get the parent span
    trace_api::StartSpanOptions op;
    op.kind = (type == RpcFilterType::kClient) ? trace_api::SpanKind::kClient : trace_api::SpanKind::kServer;

    opentelemetry::context::Context inputOtCtx;
    auto extractCtx = propagator_->Extract(carrier, inputOtCtx);

    auto extractCtxVal = extractCtx.GetValue(trace_api::kSpanKey);
    if (!std::holds_alternative<std::monostate>(extractCtxVal)) {
        auto parentSpan = std::get<std::shared_ptr<::opentelemetry::trace::Span>>(extractCtxVal);
        op.parent = parentSpan->GetContext();
        startNewTrace = true;
    }

    // no need to start a new trace
    if (!startNewTrace) {
        h(wrapperPtr);
        return;
    }

    // need to start a new trace
    auto span = tracer_->StartSpan(ctxRef.GetFunctionName(), op);

    // pack current span's context
    opentelemetry::context::Context outputOtCtx(trace_api::kSpanKey, span);
    propagator_->Inject(carrier, outputOtCtx);

    wrapperPtr->callback = [uploadMsg, wrapperPtr, span{std::move(span)},
                            callback{std::move(wrapperPtr->callback)}](ibmw::rpc::Status status) {
        if (status.OK()) {
            span->SetStatus(trace_api::StatusCode::kOk);
        } else {
            span->SetStatus(trace_api::StatusCode::kError, status.ToString());
        }

        auto ctxRef = wrapperPtr->ctx_ref;
        const auto& info = wrapperPtr->info;

        // add base info
        span->SetAttribute("module_name", info.module_name);

        // add context attributes
        auto [metaKeyValsArray, metaKeyValsArrayLen] = ctxRef.GetMetaKeyValsArray();
        for (size_t ii = 0; ii + 1 < metaKeyValsArrayLen; ii += META_KEY_VALUE_STRIDE) {
            auto key = ibmw::util::ToStdStringView(metaKeyValsArray[ii]);
            auto val = ibmw::util::ToStdStringView(metaKeyValsArray[ii + 1]);
            span->SetAttribute(key, val);
        }

        if (uploadMsg) {
            // serialize req/rsp to json
            auto reqBufPtr = ibmw::runtime::core::service::TrySerializeReqWithCache(*wrapperPtr, "json");
            if (reqBufPtr) {
                auto reqJson = reqBufPtr->JoinToString();
                if (!reqJson.empty()) {
                    span->SetAttribute("req_data", reqJson);
                }
            }

            auto rspBufPtr = ibmw::runtime::core::service::TrySerializeRspWithCache(*wrapperPtr, "json");
            if (rspBufPtr) {
                auto rspJson = rspBufPtr->JoinToString();
                if (!rspJson.empty()) {
                    span->SetAttribute("rsp_data", rspJson);
                }
            }
        }

        span->End();

        callback(status);
    };
    h(wrapperPtr);
}

void OpenTelemetryExtension::TransportMetricsFilter(TransportFilterType type,
                                                    ibmw::runtime::core::transport::MessageFrame& msgWrapper,
                                                    ibmw::runtime::core::transport::FrameworkAsyncTransportHandle&& h)
{
    // publish msg first
    h(msgWrapper);
    // get counter
    auto& msgNumCounterPtr =
        (type == TransportFilterType::kPublisher) ? chn_pub_msg_num_counter_ : chn_sub_msg_num_counter_;
    auto& msgSizeCounterPtr =
        (type == TransportFilterType::kPublisher) ? chn_pub_msg_size_counter_ : chn_sub_msg_size_counter_;

    // make labels
    auto ctxRef = msgWrapper.ctx_ref;
    const auto& info = msgWrapper.info;

    std::map<std::string, std::string> labels{
        {"topic", info.topic_name},
        {"msg_type", info.msg_type},
        {"module_name", info.module_name},
    };

    auto [metaKeyValsArray, metaKeyValsArrayLen] = ctxRef.GetMetaKeyValsArray();
    for (size_t ii = 0; ii + 1 < metaKeyValsArrayLen; ii += META_KEY_VALUE_STRIDE) {
        auto key = ibmw::util::ToStdStringView(metaKeyValsArray[ii]);
        auto val = ibmw::util::ToStdStringView(metaKeyValsArray[ii + 1]);
        labels.emplace(key, val);
    }

    // msg num
    msgNumCounterPtr->Add(1, labels);

    // msg size
    std::string_view serializationType;
    size_t msgSize = 0;

    const auto& serializationCache = msgWrapper.serialization_cache;

    if (serializationCache.size() == 1) {
        serializationType = serializationCache.begin()->first;
        msgSize = serializationCache.begin()->second->BufferSize();
    } else {
        auto serializationTypeSpan = info.msg_type_support_ref.SerializationTypesSupportedListSpan();

        for (auto item : serializationTypeSpan) {
            auto curSerializationType = ibmw::util::ToStdStringView(item);

            auto finditr = serializationCache.find(curSerializationType);
            if (finditr == serializationCache.end()) [[unlikely]] {
                continue;
            }

            serializationType = curSerializationType;
            msgSize = finditr->second->BufferSize();
            break;
        }
    }

    msgSizeCounterPtr->Add(msgSize, labels);
}

void OpenTelemetryExtension::RpcMetricsFilter(
    RpcFilterType type, const std::shared_ptr<ibmw::runtime::core::service::ServiceMessageFrame>& wrapperPtr,
    ibmw::runtime::core::service::FrameworkAsyncRpcHandle&& h)
{
    auto beginTime = std::chrono::steady_clock::now();
    wrapperPtr->callback = [this, type, wrapperPtr, beginTime,
                            callback{std::move(wrapperPtr->callback)}](ibmw::rpc::Status status) {
        auto endTime = std::chrono::steady_clock::now();

        auto timeCost = std::chrono::duration_cast<std::chrono::microseconds>(endTime - beginTime).count();

        const auto& info = wrapperPtr->info;
        std::map<std::string, std::string> labels{
            {"module_name", info.module_name},
            {"func_name", info.func_name},
            {"status", std::string(status.GetCodeMsg(status.Code()))},
        };

        // choose ptr depends on type
        auto& rpcMsgNumCounterPtr =
            (type == RpcFilterType::kClient) ? rpc_client_invoke_num_counter_ : rpc_server_invoke_num_counter_;

        auto& rpcMsgReqSizeCounterPtr =
            (type == RpcFilterType::kClient) ? rpc_client_req_size_counter_ : rpc_server_req_size_counter_;

        auto& rpcMsgRspSizeCounterPtr =
            (type == RpcFilterType::kClient) ? rpc_client_rsp_size_counter_ : rpc_server_rsp_size_counter_;

        auto& timeCostHistogramPtr =
            (type == RpcFilterType::kClient) ? rpc_client_time_cost_histogram_ : rpc_server_time_cost_histogram_;

        timeCostHistogramPtr->Record(timeCost, labels, opentelemetry::context::Context());

        // msg num
        rpcMsgNumCounterPtr->Add(1, labels);

        size_t reqMsgSize = 0;
        size_t rspMsgSize = 0;

        // req msg size
        const auto& reqSerializationCache = wrapperPtr->req_serialization_cache;
        const auto& reqSerializationTypeSpan = info.req_type_support_ref.SerializationTypesSupportedListSpan();
        std::string_view reqSerializationType;

        if (reqSerializationCache.size() == 1) {
            reqSerializationType = reqSerializationCache.begin()->first;
            reqMsgSize = reqSerializationCache.begin()->second->BufferSize();
        } else {
            for (auto item : reqSerializationTypeSpan) {
                auto curSerializationType = ibmw::util::ToStdStringView(item);

                auto finditr = reqSerializationCache.find(curSerializationType);
                if (finditr == reqSerializationCache.end()) [[unlikely]] {
                    continue;
                }

                reqSerializationType = curSerializationType;
                reqMsgSize = finditr->second->BufferSize();
                break;
            }
        }

        rpcMsgReqSizeCounterPtr->Add(reqMsgSize, labels);

        // rsp msg size
        const auto& rspSerializationCache = wrapperPtr->rsp_serialization_cache;
        const auto& rspSerializationTypeSpan = info.rsp_type_support_ref.SerializationTypesSupportedListSpan();
        std::string_view rspSerializationType;

        if (rspSerializationCache.size() == 1) {
            rspSerializationType = rspSerializationCache.begin()->first;
            rspMsgSize = rspSerializationCache.begin()->second->BufferSize();
        } else {
            for (auto item : rspSerializationTypeSpan) {
                auto curSerializationType = ibmw::util::ToStdStringView(item);

                auto finditr = rspSerializationCache.find(curSerializationType);
                if (finditr == rspSerializationCache.end()) [[unlikely]] {
                    continue;
                }

                rspSerializationType = curSerializationType;
                rspMsgSize = finditr->second->BufferSize();
                break;
            }
        }
        rpcMsgRspSizeCounterPtr->Add(rspMsgSize, labels);

        callback(status);
    };

    h(wrapperPtr);
}
} // namespace ibmw::extensions::opentelemetry_extension

IBMW_EXT_ENTRY(ibmw::extensions::opentelemetry_extension::OpenTelemetryExtension)
