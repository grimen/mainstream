/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 */
#include "parse_host.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#include <glib.h>
#include <yaml-cpp/yaml.h>

#include "gstnvinfer.h"
#include "gstnvinfer_property_parser.h"
#include "gstnvinfer_yaml_parser.h"

GstNvInfer *nvinfer_host_new(void)
{
    auto *nvinfer = new GstNvInfer();
    nvinfer->is_prop_set = new std::vector<gboolean>(PROP_LAST, FALSE);
    nvinfer->operate_on_class_ids = new std::vector<gboolean>();
    nvinfer->filter_out_class_ids = new std::set<uint>();
    return nvinfer;
}

void nvinfer_host_free(GstNvInfer *nvinfer, NvDsInferContextInitParams *params)
{
    if (params) {
        delete[] params->perClassDetectionParams;
        params->perClassDetectionParams = nullptr;
        if (params->outputLayerNames)
            g_strfreev(params->outputLayerNames);
        if (params->outputIOFormats)
            g_strfreev(params->outputIOFormats);
        if (params->layerDevicePrecisions)
            g_strfreev(params->layerDevicePrecisions);
        NvDsInferContext_ClearDynamicProperties(params);
    }
    if (!nvinfer)
        return;
    delete nvinfer->perClassDetectionFilterParams;
    delete nvinfer->perClassColorParams;
    delete nvinfer->is_prop_set;
    delete nvinfer->operate_on_class_ids;
    delete nvinfer->filter_out_class_ids;
    g_free(nvinfer->classifier_type);
    delete nvinfer;
}

static std::string basename_or_empty(const char *path)
{
    if (!path || !path[0])
        return std::string();
    gchar *b = g_path_get_basename(path);
    std::string out = b ? b : "";
    g_free(b);
    return out;
}

static void dump_init(std::ostringstream &o, const NvDsInferContextInitParams &p)
{
    o << "uniqueID=" << p.uniqueID << "\n";
    o << "networkMode=" << (int)p.networkMode << "\n";
    o << "networkType=" << (int)p.networkType << "\n";
    o << "networkInputFormat=" << (unsigned)p.networkInputFormat << "\n";
    o << "maxBatchSize=" << p.maxBatchSize << "\n";
    o << "gpuID=" << p.gpuID << "\n";
    o << "useDLA=" << p.useDLA << "\n";
    o << "dlaCore=" << p.dlaCore << "\n";
    o << "networkScaleFactor=" << p.networkScaleFactor << "\n";
    o << "numOffsets=" << p.numOffsets << "\n";
    for (unsigned i = 0; i < p.numOffsets && i < _MAX_CHANNELS; i++)
        o << "offsets." << i << "=" << p.offsets[i] << "\n";
    o << "numDetectedClasses=" << p.numDetectedClasses << "\n";
    o << "clusterMode=" << (int)p.clusterMode << "\n";
    o << "classifierThreshold=" << p.classifierThreshold << "\n";
    o << "segmentationThreshold=" << p.segmentationThreshold << "\n";
    o << "workspaceSize=" << p.workspaceSize << "\n";
    o << "outputBufferPoolSize=" << p.outputBufferPoolSize << "\n";
    o << "forceImplicitBatchDimension=" << p.forceImplicitBatchDimension << "\n";
    o << "inputFromPreprocessedTensor=" << p.inputFromPreprocessedTensor << "\n";
    o << "disableOutputHostCopy=" << p.disableOutputHostCopy << "\n";
    o << "autoIncMem=" << p.autoIncMem << "\n";
    o << "maxGPUMemPer=" << p.maxGPUMemPer << "\n";
    o << "dumpIpTensor=" << p.dumpIpTensor << "\n";
    o << "dumpOpTensor=" << p.dumpOpTensor << "\n";
    o << "overwriteIpTensor=" << p.overwriteIpTensor << "\n";
    o << "overwriteOpTensor=" << p.overwriteOpTensor << "\n";
    o << "useStronglyTyped=" << p.useStronglyTyped << "\n";
    o << "warmupEngine=" << p.warmupEngine << "\n";
    o << "netInputOrder=" << (int)p.netInputOrder << "\n";
    o << "uffInputOrder=" << (int)p.uffInputOrder << "\n";
    o << "inferInputDims=" << p.inferInputDims.c << ";" << p.inferInputDims.h << ";"
      << p.inferInputDims.w << "\n";
    o << "protoFilePath=" << basename_or_empty(p.protoFilePath) << "\n";
    o << "modelFilePath=" << basename_or_empty(p.modelFilePath) << "\n";
    o << "uffFilePath=" << basename_or_empty(p.uffFilePath) << "\n";
    o << "onnxFilePath=" << basename_or_empty(p.onnxFilePath) << "\n";
    o << "tltEncodedModelFilePath=" << basename_or_empty(p.tltEncodedModelFilePath) << "\n";
    o << "int8CalibrationFilePath=" << basename_or_empty(p.int8CalibrationFilePath) << "\n";
    o << "modelEngineFilePath=" << basename_or_empty(p.modelEngineFilePath) << "\n";
    o << "labelsFilePath=" << basename_or_empty(p.labelsFilePath) << "\n";
    o << "meanImageFilePath=" << basename_or_empty(p.meanImageFilePath) << "\n";
    o << "customLibPath=" << basename_or_empty(p.customLibPath) << "\n";
    o << "customNetworkConfigFilePath=" << basename_or_empty(p.customNetworkConfigFilePath) << "\n";
    o << "ipTensorFilePath=" << basename_or_empty(p.ipTensorFilePath) << "\n";
    o << "customBBoxParseFuncName=" << p.customBBoxParseFuncName << "\n";
    o << "customClassifierParseFuncName=" << p.customClassifierParseFuncName << "\n";
    o << "customBBoxInstanceMaskParseFuncName=" << p.customBBoxInstanceMaskParseFuncName << "\n";
    o << "customSegmentationParseFuncName=" << p.customSegmentationParseFuncName << "\n";
    o << "customEngineCreateFuncName=" << p.customEngineCreateFuncName << "\n";
    o << "uffInputBlobName=" << p.uffInputBlobName << "\n";
    o << "tltModelKey=" << p.tltModelKey << "\n";
    o << "numOutputLayers=" << p.numOutputLayers << "\n";
    for (unsigned i = 0; i < p.numOutputLayers && p.outputLayerNames; i++)
        o << "outputLayerNames." << i << "=" << (p.outputLayerNames[i] ? p.outputLayerNames[i] : "")
          << "\n";
    o << "numOutputIOFormats=" << p.numOutputIOFormats << "\n";
    o << "numLayerDevicePrecisions=" << p.numLayerDevicePrecisions << "\n";
    o << "numDynamicProperties=" << p.numDynamicProperties << "\n";
    for (unsigned i = 0; i < p.numDynamicProperties; i++) {
        o << "dyn." << (p.dynamicPropertyKeys[i] ? p.dynamicPropertyKeys[i] : "") << "="
          << (p.dynamicPropertyValues[i] ? p.dynamicPropertyValues[i] : "") << "\n";
    }
    if (p.perClassDetectionParams) {
        for (unsigned i = 0; i < p.numDetectedClasses; i++) {
            const NvDsInferDetectionParams &d = p.perClassDetectionParams[i];
            o << "class." << i << ".preClusterThreshold=" << d.preClusterThreshold << "\n";
            o << "class." << i << ".postClusterThreshold=" << d.postClusterThreshold << "\n";
            o << "class." << i << ".eps=" << d.eps << "\n";
            o << "class." << i << ".groupThreshold=" << d.groupThreshold << "\n";
            o << "class." << i << ".minBoxes=" << d.minBoxes << "\n";
            o << "class." << i << ".minScore=" << d.minScore << "\n";
            o << "class." << i << ".nmsIOUThreshold=" << d.nmsIOUThreshold << "\n";
            o << "class." << i << ".topK=" << d.topK << "\n";
        }
    }
}

static void dump_element(std::ostringstream &o, const GstNvInfer *n)
{
    o << "elem.unique_id=" << n->unique_id << "\n";
    o << "elem.max_batch_size=" << n->max_batch_size << "\n";
    o << "elem.gpu_id=" << n->gpu_id << "\n";
    o << "elem.process_full_frame=" << (int)n->process_full_frame << "\n";
    o << "elem.interval=" << n->interval << "\n";
    o << "elem.secondary_reinfer_interval=" << n->secondary_reinfer_interval << "\n";
    o << "elem.maintain_aspect_ratio=" << (int)n->maintain_aspect_ratio << "\n";
    o << "elem.symmetric_padding=" << (int)n->symmetric_padding << "\n";
    o << "elem.input_tensor_from_meta=" << (int)n->input_tensor_from_meta << "\n";
    o << "elem.output_tensor_meta=" << (int)n->output_tensor_meta << "\n";
    o << "elem.output_instance_mask=" << (int)n->output_instance_mask << "\n";
    o << "elem.classifier_async_mode=" << (int)n->classifier_async_mode << "\n";
    o << "elem.crop_objects_to_roi_boundary=" << (int)n->crop_objects_to_roi_boundary << "\n";
    o << "elem.min_input_object_width=" << n->min_input_object_width << "\n";
    o << "elem.min_input_object_height=" << n->min_input_object_height << "\n";
    o << "elem.max_input_object_width=" << n->max_input_object_width << "\n";
    o << "elem.max_input_object_height=" << n->max_input_object_height << "\n";
    o << "elem.operate_on_gie_id=" << n->operate_on_gie_id << "\n";
    o << "elem.stabilize_buffer_count=" << n->stabilize_buffer_count << "\n";
    o << "elem.classifier_type=" << (n->classifier_type ? n->classifier_type : "") << "\n";
    if (n->operate_on_class_ids) {
        o << "elem.operate_on_class_ids.size=" << n->operate_on_class_ids->size() << "\n";
        for (size_t i = 0; i < n->operate_on_class_ids->size(); i++) {
            if ((*n->operate_on_class_ids)[i])
                o << "elem.operate_on_class_ids." << i << "=1\n";
        }
    }
    if (n->filter_out_class_ids) {
        o << "elem.filter_out_class_ids.size=" << n->filter_out_class_ids->size() << "\n";
        for (uint id : *n->filter_out_class_ids)
            o << "elem.filter_out_class_ids." << id << "=1\n";
    }
    if (n->perClassDetectionFilterParams) {
        const auto &v = *n->perClassDetectionFilterParams;
        for (size_t i = 0; i < v.size(); i++) {
            o << "elem.class." << i << ".detectionMinWidth=" << v[i].detectionMinWidth << "\n";
            o << "elem.class." << i << ".detectionMinHeight=" << v[i].detectionMinHeight << "\n";
            o << "elem.class." << i << ".detectionMaxWidth=" << v[i].detectionMaxWidth << "\n";
            o << "elem.class." << i << ".detectionMaxHeight=" << v[i].detectionMaxHeight << "\n";
            o << "elem.class." << i << ".roiTopOffset=" << v[i].roiTopOffset << "\n";
            o << "elem.class." << i << ".roiBottomOffset=" << v[i].roiBottomOffset << "\n";
        }
    }
    if (n->perClassColorParams) {
        const auto &v = *n->perClassColorParams;
        for (size_t i = 0; i < v.size(); i++) {
            o << "elem.class." << i << ".have_bg_color=" << (int)v[i].have_bg_color << "\n";
            o << "elem.class." << i << ".border_color=" << v[i].border_color.red << ";"
              << v[i].border_color.green << ";" << v[i].border_color.blue << ";"
              << v[i].border_color.alpha << "\n";
            o << "elem.class." << i << ".bg_color=" << v[i].bg_color.red << ";"
              << v[i].bg_color.green << ";" << v[i].bg_color.blue << ";" << v[i].bg_color.alpha
              << "\n";
        }
    }
}

ParseResult nvinfer_parse_file(const char *path, ConfigKind kind)
{
    ParseResult r;
    GstNvInfer *nvinfer = nvinfer_host_new();
    NvDsInferContextInitParams params;
    NvDsInferContext_ResetInitParams(&params);

    gboolean ok = FALSE;
    try {
        if (kind == ConfigKind::Yaml)
            ok = gst_nvinfer_parse_config_file_yaml(nvinfer, &params, path);
        else
            ok = gst_nvinfer_parse_config_file(nvinfer, &params, path);
    }
    catch (const YAML::Exception &ex) {
        r.ok = false;
        r.error = std::string("yaml-exception: ") + ex.what();
        nvinfer_host_free(nvinfer, &params);
        return r;
    }
    catch (const std::exception &ex) {
        r.ok = false;
        r.error = std::string("exception: ") + ex.what();
        nvinfer_host_free(nvinfer, &params);
        return r;
    }

    r.ok = ok ? true : false;
    std::ostringstream o;
    o << "parse=" << (r.ok ? "ok" : "fail") << "\n";
    dump_init(o, params);
    dump_element(o, nvinfer);
    r.dump = o.str();
    nvinfer_host_free(nvinfer, &params);
    return r;
}

static bool looks_numeric(const std::string &v)
{
    if (v.empty())
        return false;
    size_t i = 0;
    if (v[0] == '-' || v[0] == '+')
        i = 1;
    bool dot = false;
    bool any = false;
    for (; i < v.size(); i++) {
        if (v[i] == '.' && !dot) {
            dot = true;
            continue;
        }
        if (!std::isdigit(static_cast<unsigned char>(v[i])))
            return false;
        any = true;
    }
    return any;
}

std::string nvinfer_ini_to_yaml(const std::string &ini_text)
{
    std::istringstream in(ini_text);
    std::ostringstream out;
    std::string line;
    std::string section;
    bool any = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::string t = line;
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.front())))
            t.erase(t.begin());
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back())))
            t.pop_back();
        if (t.empty() || t[0] == '#' || t[0] == ';')
            continue;
        if (t.front() == '[' && t.back() == ']') {
            section = t.substr(1, t.size() - 2);
            out << section << ":\n";
            any = true;
            continue;
        }
        auto eq = t.find('=');
        if (eq == std::string::npos || section.empty())
            continue;
        std::string k = t.substr(0, eq);
        std::string v = t.substr(eq + 1);
        while (!k.empty() && std::isspace(static_cast<unsigned char>(k.back())))
            k.pop_back();
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front())))
            v.erase(v.begin());
        /* Quote anything that is not a plain YAML number so path/list values
         * survive yaml-cpp as<std::string>() (unquoted ints fail that). */
        if (looks_numeric(v) && v.find(';') == std::string::npos)
            out << "  " << k << ": " << v << "\n";
        else {
            std::string q = v;
            for (size_t i = 0; i < q.size(); i++) {
                if (q[i] == '\\' || q[i] == '"') {
                    q.insert(i, 1, '\\');
                    i++;
                }
            }
            out << "  " << k << ": \"" << q << "\"\n";
        }
        any = true;
    }
    if (!any)
        return "property: {}\n";
    return out.str();
}
